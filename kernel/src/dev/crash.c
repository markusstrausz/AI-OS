#include "dev/crash.h"
#include "drivers/ahci.h"
#include "drivers/serial.h"
#include "drivers/timer.h"
#include "fs/vfs.h"
#include "lib/kstring.h"
#include "mm/pmm.h"
#include "mm/vmm.h"
#include "proc/syscall.h"
#include "sched/sched.h"

static CrashRecord g_crashes[CRASH_MAX_RECORDS];
static int         g_crash_cnt = 0;
static uint32_t    g_next_crash_id = 1;

void crash_record_user_fault(const InterruptFrame *frame, const char *exc_name, uint64_t cr2)
{
    if (!frame) return;

    int idx;
    if (g_crash_cnt < CRASH_MAX_RECORDS) {
        idx = g_crash_cnt++;
    } else {
        for (int i = 1; i < CRASH_MAX_RECORDS; ++i)
            g_crashes[i - 1] = g_crashes[i];
        idx = CRASH_MAX_RECORDS - 1;
    }

    Task *cur = sched_current_task();
    CrashRecord *r = &g_crashes[idx];
    kmemset(r, 0, sizeof(*r));
    r->id        = g_next_crash_id++;
    r->pid       = cur ? cur->pid : 0;
    r->vector    = (uint8_t)frame->int_no;
    r->err_code  = frame->err_code;
    r->rip       = frame->rip;
    r->rsp       = frame->rsp;
    r->cr2       = cr2;
    r->uptime_ms = timer_uptime_ms();
    kstrncpy(r->task_name, cur ? cur->name : "user", sizeof(r->task_name));
    kstrncpy(r->exc_name, exc_name ? exc_name : "Exception", sizeof(r->exc_name));

    char msg[192];
    ksnprintf(msg, sizeof(msg),
              "[CRASH] Isolated Ring-3 %s (vec %u) in PID %u (%s) RIP=0x%llx CR2=0x%llx -> Killed\n",
              r->exc_name, (unsigned)r->vector, r->pid, r->task_name,
              (unsigned long long)r->rip, (unsigned long long)r->cr2);
    serial_puts(msg);
    term_out_push(msg);
}

int crash_count(void) { return g_crash_cnt; }

const CrashRecord *crash_get(int index)
{
    if (index < 0 || index >= g_crash_cnt)
        return 0;
    return &g_crashes[index];
}

void crash_clear(void)
{
    g_crash_cnt = 0;
}

int crash_save_report(const char *vfs_path)
{
    static char buf[2048];
    size_t pos = 0;
    pos += (size_t)0;
    ksnprintf(buf, sizeof(buf), "AI-OS Crash Report (%d event(s))\n==============================\n", g_crash_cnt);
    pos = kstrlen(buf);

    for (int i = 0; i < g_crash_cnt && pos + 160 < sizeof(buf); ++i) {
        const CrashRecord *r = &g_crashes[i];
        ksnprintf(buf + pos, sizeof(buf) - pos,
                  "#%u [%llu ms] PID=%u (%s) Vec=%u (%s) Err=0x%llx RIP=0x%llx CR2=0x%llx RSP=0x%llx\n",
                  r->id, (unsigned long long)r->uptime_ms, r->pid, r->task_name,
                  (unsigned)r->vector, r->exc_name,
                  (unsigned long long)r->err_code, (unsigned long long)r->rip,
                  (unsigned long long)r->cr2, (unsigned long long)r->rsp);
        pos = kstrlen(buf);
    }

    int rc = vfs_write_file(vfs_path ? vfs_path : "/home/crash_report.txt", buf, pos);
    if (rc == 0 && ahci_is_ready())
        (void)ahci_vfs_sync();
    return rc;
}

int crash_trigger_test(int kind)
{
    uint64_t upml4 = vmm_create_user_pml4();
    uint64_t code_pa = pmm_alloc_page();
    uint64_t stck_pa = pmm_alloc_page();
    if (!upml4 || !code_pa || !stck_pa) {
        if (code_pa) pmm_free_page(code_pa);
        if (stck_pa) pmm_free_page(stck_pa);
        if (upml4) vmm_free_user_pml4(upml4);
        serial_printf("[CRASH] crash_trigger_test: OOM allocating fault test pages\n");
        return -1;
    }

    uint64_t code_va = 0x400000ULL;
    uint64_t stck_va = 0x7FFFFFE00000ULL;
    if (vmm_map_page(upml4, code_va, code_pa, VMM_PRESENT | VMM_USER) != 0) {
        pmm_free_page(code_pa);
        pmm_free_page(stck_pa);
        vmm_free_user_pml4(upml4);
        serial_printf("[CRASH] crash_trigger_test: failed to map code page\n");
        return -2;
    }
    if (vmm_map_page(upml4, stck_va, stck_pa, VMM_PRESENT | VMM_USER | VMM_WRITE | VMM_NX) != 0) {
        pmm_free_page(stck_pa);
        vmm_free_user_pml4(upml4); /* frees code_pa which is already mapped */
        serial_printf("[CRASH] crash_trigger_test: failed to map stack page\n");
        return -2;
    }

    uint8_t *code = (uint8_t *)(uintptr_t)phys_to_virt(code_pa);
    const char *tname = "fault_test";
    if (kind == 0) {
        /* Page Fault (#PF): xor eax, eax; mov dword [rax], 0xdead */
        code[0] = 0x31; code[1] = 0xC0;
        code[2] = 0xC7; code[3] = 0x00; code[4] = 0xAD; code[5] = 0xDE; code[6] = 0x00; code[7] = 0x00;
        tname = "pf_test.elf";
    } else if (kind == 1) {
        /* Divide Error (#DE): xor edx, edx; xor ecx, ecx; idiv ecx */
        code[0] = 0x31; code[1] = 0xD2;
        code[2] = 0x31; code[3] = 0xC9;
        code[4] = 0xF7; code[5] = 0xF9;
        tname = "div0_test.elf";
    } else {
        /* Invalid Opcode (#UD): ud2 (0F 0B) */
        code[0] = 0x0F; code[1] = 0x0B;
        tname = "ud_test.elf";
    }

    int pid = sched_spawn_user(tname, code_va, stck_va + PAGE_SIZE, upml4);
    if (pid > 0) {
        sched_set_mem((uint32_t)pid, 16384ULL + 2 * PAGE_SIZE);
    } else {
        vmm_free_user_pml4(upml4);
        serial_printf("[CRASH] crash_trigger_test: sched_spawn_user failed for %s\n", tname);
    }
    return pid;
}
