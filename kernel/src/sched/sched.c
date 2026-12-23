#include "sched.h"
#include "../cpu/fpu.h"
#include "../cpu/gdt.h"
#include "../drivers/timer.h"
#include "../drivers/serial.h"
#include "../lib/kstring.h"
#include "../lib/sync.h"
#include "../mm/heap.h"
#include "../mm/pmm.h"
#include "../mm/vmm.h"
#include "../proc/syscall.h"

#define KSTACK_SIZE     16384ULL
#define MAX_EXIT_HOOKS  4

static Task g_tasks[MAX_TASKS];
static Task g_idle_task;
static uint8_t g_idle_stack[4096] __attribute__((aligned(16)));
static int g_current_idx = 0;
static int g_on_idle = 0;
static int g_sched_active = 0;
static uint32_t g_next_pid = 1;
static SchedExitHook g_exit_hooks[MAX_EXIT_HOOKS];
static int g_exit_hook_count = 0;
static uint64_t g_total_sched_ticks = 0;

static uint32_t alloc_pid(void)
{
    for (uint32_t n = 0; n < UINT32_MAX; ++n) {
        uint32_t candidate = g_next_pid++;
        if (candidate == 0)
            candidate = g_next_pid++;
        int in_use = 0;
        for (int i = 0; i < MAX_TASKS; ++i) {
            if (g_tasks[i].state != TASK_UNUSED && g_tasks[i].pid == candidate) {
                in_use = 1;
                break;
            }
        }
        if (!in_use)
            return candidate;
    }
    return 0;
}

static void notify_exit_hooks(uint32_t pid)
{
    for (int i = 0; i < g_exit_hook_count; ++i) {
        if (g_exit_hooks[i])
            g_exit_hooks[i](pid);
    }
}

static void cleanup_dead_slot(Task *t)
{
    if (!t || (t->state != TASK_TERMINATED && t->state != TASK_DEAD))
        return;
    if (t->kstack_base) {
        kfree((void *)(uintptr_t)t->kstack_base);
        t->kstack_base = 0;
    }
    if (t->is_user && t->cr3 && t->cr3 != vmm_get_kernel_pml4()) {
        vmm_free_user_pml4(t->cr3);
        t->cr3 = 0;
    }
    kmemset(t, 0, sizeof(*t));
}

static void idle_loop(void)
{
    for (;;) {
        __asm__ volatile("sti; hlt");
    }
}

static InterruptFrame *build_initial_frame(uint64_t stack_top, uint64_t rip,
                                           uint64_t cs, uint64_t ss, uint64_t user_rsp,
                                           uint64_t rdi_val, uint64_t rsi_val);

static void task_trampoline(TaskEntry entry, void *arg)
{
    if (entry)
        entry(arg);
    sched_exit();
}

void sched_init(void)
{
    uint64_t f = irq_save();
    kmemset(g_tasks, 0, sizeof(g_tasks));
    kmemset(&g_idle_task, 0, sizeof(g_idle_task));

    uint64_t cur_rsp = 0;
    __asm__ volatile("mov %%rsp, %0" : "=r"(cur_rsp));

    g_tasks[0].pid        = 0;
    g_tasks[0].uid        = 0;
    g_tasks[0].gid        = 0;
    kstrncpy(g_tasks[0].name, "desktop", sizeof(g_tasks[0].name));
    g_tasks[0].state      = TASK_RUNNING;
    g_tasks[0].rsp        = cur_rsp;
    g_tasks[0].kstack_base = 0;
    g_tasks[0].kstack_top = (cur_rsp + 0xFFFULL) & ~0xFFFULL;
    g_tasks[0].cr3        = vmm_get_kernel_pml4();
    g_tasks[0].ticks_run  = 0;
    g_tasks[0].mem_bytes  = 65536ULL; /* 64 KiB Limine boot stack */
    g_tasks[0].is_user    = 0;
    g_tasks[0].protected  = 1;
    g_tasks[0].priority   = 2; /* Keep desktop responsive */
    g_tasks[0].dyn_prio   = 2;
    fpu_init_state(g_tasks[0].fx_state);

    uint64_t idle_top = ((uint64_t)(uintptr_t)(g_idle_stack + sizeof(g_idle_stack))) & ~0xFULL;
    InterruptFrame *iframe = build_initial_frame(
        idle_top - 8,
        (uint64_t)(uintptr_t)idle_loop,
        GDT_KERNEL_CODE,
        GDT_KERNEL_DATA,
        idle_top - 8,
        0,
        0);
    g_idle_task.pid        = 999;
    g_idle_task.uid        = 0;
    g_idle_task.gid        = 0;
    kstrncpy(g_idle_task.name, "idle", sizeof(g_idle_task.name));
    g_idle_task.state      = TASK_READY;
    g_idle_task.rsp        = (uint64_t)(uintptr_t)iframe;
    g_idle_task.kstack_top = idle_top;
    g_idle_task.cr3        = vmm_get_kernel_pml4();
    g_idle_task.protected  = 1;
    fpu_init_state(g_idle_task.fx_state);

    g_current_idx = 0;
    g_on_idle = 0;
    g_next_pid = 1;
    g_sched_active = 1;
    irq_restore(f);
}

static InterruptFrame *build_initial_frame(uint64_t stack_top, uint64_t rip,
                                           uint64_t cs, uint64_t ss, uint64_t user_rsp,
                                           uint64_t rdi_val, uint64_t rsi_val)
{
    uint64_t sp = (stack_top - sizeof(InterruptFrame)) & ~0xFULL;
    InterruptFrame *f = (InterruptFrame *)(uintptr_t)sp;
    kmemset(f, 0, sizeof(*f));
    f->rdi    = rdi_val;
    f->rsi    = rsi_val;
    f->rip    = rip;
    f->cs     = cs;
    f->rflags = 0x202ULL; /* IF = 1 */
    f->rsp    = user_rsp;
    f->ss     = ss;
    return f;
}

int sched_spawn_kernel(const char *name, TaskEntry entry, void *arg)
{
    if (!entry)
        return -1;
    uint64_t flags = irq_save();

    int slot = -1;
    for (int i = 1; i < MAX_TASKS; ++i) {
        if (g_tasks[i].state == TASK_UNUSED || g_tasks[i].state == TASK_TERMINATED) {
            if (g_tasks[i].state == TASK_TERMINATED)
                cleanup_dead_slot(&g_tasks[i]);
            slot = i;
            break;
        }
    }
    if (slot < 0) {
        irq_restore(flags);
        serial_printf("[SCHED] WARN task table full spawning kernel task '%s'\n", name ? name : "kthread");
        return -1;
    }

    void *kstack = kmalloc(KSTACK_SIZE);
    if (!kstack) {
        irq_restore(flags);
        serial_printf("[SCHED] OOM allocating kstack for '%s'\n", name ? name : "task");
        return -1;
    }

    uint64_t ktop = ((uint64_t)(uintptr_t)kstack + KSTACK_SIZE) & ~0xFULL;
    *(uint64_t *)(uintptr_t)(ktop - 8) = 0;
    InterruptFrame *frame = build_initial_frame(
        ktop - 8,
        (uint64_t)(uintptr_t)task_trampoline,
        GDT_KERNEL_CODE,
        GDT_KERNEL_DATA,
        ktop - 8,
        (uint64_t)(uintptr_t)entry,
        (uint64_t)(uintptr_t)arg);

    Task *t = &g_tasks[slot];
    kmemset(t, 0, sizeof(*t));
    t->pid         = alloc_pid();
    if (t->pid == 0) {
        kfree(kstack);
        irq_restore(flags);
        return -1;
    }
    t->uid         = 0;
    t->gid         = 0;
    t->uid         = 0;
    t->gid         = 0;
    kstrncpy(t->name, name ? name : "kthread", sizeof(t->name));
    t->state       = TASK_CREATED;
    t->state       = TASK_CREATED;
    t->state       = TASK_READY;
    t->rsp         = (uint64_t)(uintptr_t)frame;
    t->kstack_base = (uint64_t)(uintptr_t)kstack;
    t->kstack_top  = ktop;
    t->cr3         = vmm_get_kernel_pml4();
    t->mem_bytes   = KSTACK_SIZE;
    t->is_user     = 0;
    t->protected   = 1;
    t->priority    = 1;
    t->dyn_prio    = 1;
    fpu_init_state(t->fx_state);

    int pid = (int)t->pid;
    irq_restore(flags);
    return pid;
}

int sched_spawn_user_args(const char *name, uint64_t entry_rip, uint64_t user_rsp, uint64_t cr3,
                          uint64_t rdi_arg, uint64_t rsi_arg)
{
    uint64_t flags = irq_save();

    int slot = -1;
    for (int i = 1; i < MAX_TASKS; ++i) {
        if (g_tasks[i].state == TASK_UNUSED || g_tasks[i].state == TASK_TERMINATED) {
            if (g_tasks[i].state == TASK_TERMINATED)
                cleanup_dead_slot(&g_tasks[i]);
            slot = i;
            break;
        }
    }
    if (slot < 0) {
        irq_restore(flags);
        serial_printf("[SCHED] WARN task table full spawning kernel task '%s'\n", name ? name : "kthread");
        return -1;
    }

    void *kstack = kmalloc(KSTACK_SIZE);
    if (!kstack) {
        irq_restore(flags);
        serial_printf("[SCHED] OOM allocating kstack for '%s'\n", name ? name : "task");
        return -1;
    }

    uint64_t ktop = ((uint64_t)(uintptr_t)kstack + KSTACK_SIZE) & ~0xFULL;
    /* User CS = 0x20 | 3 = 0x23, User SS = 0x18 | 3 = 0x1B */
    InterruptFrame *frame = build_initial_frame(
        ktop,
        entry_rip,
        GDT_USER_CODE | 3,
        GDT_USER_DATA | 3,
        user_rsp,
        rdi_arg,
        rsi_arg);

    Task *t = &g_tasks[slot];
    kmemset(t, 0, sizeof(*t));
    t->pid         = alloc_pid();
    if (t->pid == 0) {
        kfree(kstack);
        irq_restore(flags);
        return -1;
    }
    kstrncpy(t->name, name ? name : "userapp", sizeof(t->name));
    t->state       = TASK_READY;
    t->rsp         = (uint64_t)(uintptr_t)frame;
    t->kstack_base = (uint64_t)(uintptr_t)kstack;
    t->kstack_top  = ktop;
    t->cr3         = cr3 ? cr3 : vmm_get_kernel_pml4();
    t->mem_bytes   = KSTACK_SIZE + 16384ULL;
    t->heap_start  = 0x20000000ULL;
    t->heap_end    = 0x20000000ULL;
    t->is_user     = 1;
    t->protected   = 0;
    t->priority    = 1;
    t->dyn_prio    = 1;
    fpu_init_state(t->fx_state);

    int pid = (int)t->pid;
    irq_restore(flags);
    return pid;
}

int sched_spawn_user(const char *name, uint64_t entry_rip, uint64_t user_rsp, uint64_t cr3)
{
    return sched_spawn_user_args(name, entry_rip, user_rsp, cr3, 0, 0);
}

uint64_t sched_schedule(InterruptFrame *frame)
{
    if (!g_sched_active)
        return (uint64_t)(uintptr_t)frame;

    uint64_t now = timer_ticks();

    ++g_total_sched_ticks;

    for (int i = 0; i < MAX_TASKS; ++i) {
        if (g_tasks[i].state == TASK_TERMINATING) {
            g_tasks[i].state = TASK_TERMINATED;
            if (g_on_idle || i != g_current_idx)
                cleanup_dead_slot(&g_tasks[i]);
        }
    }

    /* Wake sleeping tasks */
    for (int i = 0; i < MAX_TASKS; ++i) {
        if (g_tasks[i].state == TASK_BLOCKED && now >= g_tasks[i].wake_tick)
            g_tasks[i].state = TASK_READY;
    }

    Task *prev_task = g_on_idle ? &g_idle_task : &g_tasks[g_current_idx];
    uint64_t prev_cr3 = prev_task->cr3;
    prev_task->rsp = (uint64_t)(uintptr_t)frame;
    if (!g_on_idle && prev_task->state == TASK_RUNNING)
        prev_task->state = TASK_READY;

    /* Priority round-robin with aging to prevent starvation */
    int next_idx = -1;
    uint8_t best_prio = 0;
    for (int step = 1; step <= MAX_TASKS; ++step) {
        int cand = (g_current_idx + step) % MAX_TASKS;
        if (g_tasks[cand].state == TASK_READY) {
            if (g_tasks[cand].wait_ticks < 250u)
                ++g_tasks[cand].wait_ticks;
            /* Boost effective priority by +1 per 16 ticks waiting (cap at 3) */
            uint8_t boost = g_tasks[cand].wait_ticks / 16u;
            uint8_t eff = (uint8_t)(g_tasks[cand].priority + boost);
            if (eff > 3u) eff = 3u;
            g_tasks[cand].dyn_prio = eff;
            if (next_idx < 0 || eff > best_prio) {
                next_idx = cand;
                best_prio = eff;
            }
        }
    }

    Task *next;
    if (next_idx < 0) {
        g_on_idle = 1;
        next = &g_idle_task;
    } else {
        g_current_idx = next_idx;
        g_on_idle = 0;
        next = &g_tasks[next_idx];
        next->state = TASK_RUNNING;
        next->wait_ticks = 0;
        next->dyn_prio = next->priority;
    }
    ++next->ticks_run;

    if (next != prev_task) {
        fpu_save(prev_task->fx_state);
    }

    if (next->kstack_top) {
        tss_set_rsp0(next->kstack_top);
        syscall_set_kstack(next->kstack_top);
    }

    if (next->cr3 && next->cr3 != prev_cr3)
        vmm_switch_pml4(next->cr3);

    if (next != prev_task) {
        fpu_restore(next->fx_state);
    }

    if (prev_task != next && prev_task != &g_idle_task &&
        prev_task->state == TASK_TERMINATED) {
        cleanup_dead_slot(prev_task);
    }

    return next->rsp;
}

void sched_yield(void)
{
    if (!g_sched_active)
        return;
    __asm__ volatile("int $48" : : : "memory");
}

void sched_sleep_ms(uint64_t ms)
{
    if (!g_sched_active || g_on_idle) {
        timer_sleep_ms(ms);
        return;
    }
    uint64_t ticks_wait = (ms + 9ULL) / 10ULL;
    if (ticks_wait == 0) ticks_wait = 1;
    uint64_t flags = irq_save();
    g_tasks[g_current_idx].wake_tick = timer_ticks() + ticks_wait;
    g_tasks[g_current_idx].state = TASK_BLOCKED;
    irq_restore(flags);
    sched_yield();
}

uint64_t sched_abort_current_from_irq(InterruptFrame *frame)
{
    if (!g_sched_active || g_on_idle)
        return (uint64_t)(uintptr_t)frame;
    g_tasks[g_current_idx].state = TASK_TERMINATING;
    notify_exit_hooks(g_tasks[g_current_idx].pid);
    return sched_schedule(frame);
}

void sched_mark_current_dead(void)
{
    if (!g_sched_active || g_on_idle)
        return;
    g_tasks[g_current_idx].state = TASK_TERMINATING;
    notify_exit_hooks(g_tasks[g_current_idx].pid);
}

void sched_exit(void)
{
    irq_save();
    sched_mark_current_dead();
    __asm__ volatile("sti; int $48");
    for (;;) {
        __asm__ volatile("hlt");
    }
}

int sched_request_exit(uint32_t pid)
{
    if (pid == 0)
        return -1;
    uint64_t flags = irq_save();
    int found = -1;
    for (int i = 1; i < MAX_TASKS; ++i) {
        Task *t = &g_tasks[i];
        if (t->state == TASK_UNUSED || t->pid != pid)
            continue;
        if (t->protected)
            break;
        if (t->state == TASK_TERMINATING || t->state == TASK_TERMINATED)
            break;
        t->state = TASK_TERMINATING;
        notify_exit_hooks(pid);
        found = 0;
        break;
    }
    irq_restore(flags);
    return found;
}

int sched_force_kill(uint32_t pid)
{
    if (pid == 0)
        return -1;
    uint64_t flags = irq_save();
    int found = -1;
    for (int i = 1; i < MAX_TASKS; ++i) {
        Task *t = &g_tasks[i];
        if (t->state == TASK_UNUSED || t->pid != pid)
            continue;
        if (t->protected)
            break;
        notify_exit_hooks(pid);
        if (!g_on_idle && i == g_current_idx) {
            t->state = TASK_TERMINATING;
            found = 0;
        } else {
            t->state = TASK_TERMINATED;
            cleanup_dead_slot(t);
            found = 0;
        }
        break;
    }
    irq_restore(flags);
    return found;
}

int sched_kill(uint32_t pid)
{
    return sched_force_kill(pid);
}

void sched_reap_dead(void)
{
    uint64_t flags = irq_save();
    for (int i = 1; i < MAX_TASKS; ++i) {
        if (!g_on_idle && i == g_current_idx)
            continue;
        if (g_tasks[i].state == TASK_TERMINATED) {
            cleanup_dead_slot(&g_tasks[i]);
        }
    }
    irq_restore(flags);
}

int sched_is_pid_alive(uint32_t pid)
{
    uint64_t flags = irq_save();
    int alive = 0;
    for (int i = 0; i < MAX_TASKS; ++i) {
        if (g_tasks[i].pid == pid &&
            g_tasks[i].state != TASK_UNUSED &&
            g_tasks[i].state != TASK_TERMINATED &&
            g_tasks[i].state != TASK_TERMINATING) {
            alive = 1;
            break;
        }
    }
    irq_restore(flags);
    return alive;
}

void sched_register_exit_hook(SchedExitHook hook)
{
    if (!hook || g_exit_hook_count >= MAX_EXIT_HOOKS)
        return;
    for (int i = 0; i < g_exit_hook_count; ++i) {
        if (g_exit_hooks[i] == hook)
            return;
    }
    g_exit_hooks[g_exit_hook_count++] = hook;
}

int sched_set_priority(uint32_t pid, uint8_t priority)
{
    if (priority > 3u) priority = 3u;
    uint64_t flags = irq_save();
    int found = -1;
    for (int i = 0; i < MAX_TASKS; ++i) {
        if (g_tasks[i].state != TASK_UNUSED && g_tasks[i].pid == pid) {
            g_tasks[i].priority = priority;
            g_tasks[i].dyn_prio = priority;
            found = 0;
            break;
        }
    }
    irq_restore(flags);
    return found;
}

void sched_set_mem(uint32_t pid, uint64_t mem_bytes)
{
    uint64_t flags = irq_save();
    for (int i = 0; i < MAX_TASKS; ++i) {
        if (g_tasks[i].state != TASK_UNUSED && g_tasks[i].pid == pid) {
            g_tasks[i].mem_bytes = mem_bytes;
            break;
        }
    }
    irq_restore(flags);
}

uint32_t sched_current_pid(void)
{
    return g_on_idle ? g_idle_task.pid : g_tasks[g_current_idx].pid;
}

uint16_t sched_current_uid(void)
{
    return g_on_idle ? g_idle_task.uid : g_tasks[g_current_idx].uid;
}

uint16_t sched_current_gid(void)
{
    return g_on_idle ? g_idle_task.gid : g_tasks[g_current_idx].gid;
}

Task *sched_current_task(void)
{
    return &g_tasks[g_current_idx];
}

int sched_snapshot(Task *out_tasks, int max_out)
{
    if (!out_tasks || max_out <= 0)
        return 0;
    uint64_t flags = irq_save();
    int count = 0;
    for (int i = 0; i < MAX_TASKS && count < max_out; ++i) {
        if (g_tasks[i].state != TASK_UNUSED &&
            g_tasks[i].state != TASK_TERMINATED) {
            out_tasks[count] = g_tasks[i];
            out_tasks[count].cpu_percent =
                g_total_sched_ticks ? (g_tasks[i].ticks_run * 100ULL) / g_total_sched_ticks : 0;
            ++count;
        }
    }
    irq_restore(flags);
    return count;
}

int sched_is_active(void)
{
    return g_sched_active;
}
