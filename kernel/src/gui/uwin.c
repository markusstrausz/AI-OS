#include "gui/uwin.h"
#include "lib/kstring.h"
#include "lib/sync.h"
#include "mm/pmm.h"
#include "mm/vmm.h"
#include "sched/sched.h"

static UserWinSlot g_uwins[MAX_USER_WINS];
static Spinlock g_uwin_lock = {0};
static volatile int g_uwin_dirty = 0;

void uwin_init(void)
{
    kmemset(g_uwins, 0, sizeof(g_uwins));
    g_uwin_dirty = 0;
    sched_register_exit_hook(uwin_on_proc_exit);
}

int uwin_create(uint32_t pid, uint64_t cr3, const char *title, int32_t w, int32_t h, uint64_t *user_va_out)
{
    if (!cr3 || w < 64 || h < 64 || w > 800 || h > 600)
        return -1;

    size_t bytes = (size_t)w * (size_t)h * 4u;
    size_t pages = (bytes + PAGE_SIZE - 1) / PAGE_SIZE;

    uint64_t f = spinlock_acquire(&g_uwin_lock);
    int slot = -1;
    for (int i = 0; i < MAX_USER_WINS; ++i) {
        if (!g_uwins[i].active && !g_uwins[i].zombie_free) {
            slot = i;
            break;
        }
    }
    if (slot < 0) {
        spinlock_release(&g_uwin_lock, f);
        return -1;
    }

    uint64_t phys = pmm_alloc_pages(pages);
    if (!phys) {
        spinlock_release(&g_uwin_lock, f);
        return -1;
    }

    uint64_t uva = 0x40000000ULL + (uint64_t)slot * 0x00400000ULL;
    uint64_t flags = VMM_PRESENT | VMM_USER | VMM_WRITE | VMM_NX | VMM_SHARED;
    for (size_t p = 0; p < pages; ++p) {
        if (vmm_map_page(cr3, uva + p * PAGE_SIZE, phys + p * PAGE_SIZE, flags) != 0) {
            spinlock_release(&g_uwin_lock, f);
            pmm_free_pages(phys, pages);
            return -1;
        }
    }

    UserWinSlot *uw = &g_uwins[slot];
    kmemset(uw, 0, sizeof(*uw));
    uw->active    = 1;
    uw->owner_pid = pid;
    uw->w         = w;
    uw->h         = h;
    uw->x         = 220 + (slot % 4) * 36;
    uw->y         = 70 + (slot % 4) * 28;
    uw->phys_base = phys;
    uw->n_pages   = pages;
    uw->fb_kernel = (uint32_t *)(uintptr_t)phys_to_virt(phys);
    uw->user_va   = uva;
    uw->dirty     = 1;
    kstrncpy(uw->title, (title && title[0]) ? title : "AI-OS App", sizeof(uw->title));

    g_uwin_dirty = 1;
    if (user_va_out) *user_va_out = uva;
    spinlock_release(&g_uwin_lock, f);
    return slot;
}

int uwin_present(int handle, uint32_t pid)
{
    if (handle < 0 || handle >= MAX_USER_WINS)
        return -1;
    uint64_t f = spinlock_acquire(&g_uwin_lock);
    UserWinSlot *uw = &g_uwins[handle];
    if (!uw->active || uw->owner_pid != pid) {
        spinlock_release(&g_uwin_lock, f);
        return -1;
    }
    uw->dirty = 1;
    g_uwin_dirty = 1;
    spinlock_release(&g_uwin_lock, f);
    return 0;
}

int uwin_pop_event(int handle, uint32_t pid, UWinEvent *ev_out)
{
    if (handle < 0 || handle >= MAX_USER_WINS || !ev_out)
        return -1;
    uint64_t f = spinlock_acquire(&g_uwin_lock);
    UserWinSlot *uw = &g_uwins[handle];
    if (!uw->active || uw->owner_pid != pid) {
        spinlock_release(&g_uwin_lock, f);
        return -1;
    }
    if (uw->ev_head == uw->ev_tail) {
        spinlock_release(&g_uwin_lock, f);
        return 0;
    }
    *ev_out = uw->ev_q[uw->ev_tail];
    uw->ev_tail = (uw->ev_tail + 1u) % UWIN_EV_CAP;
    spinlock_release(&g_uwin_lock, f);
    return 1;
}

int uwin_close(int handle, uint32_t pid)
{
    if (handle < 0 || handle >= MAX_USER_WINS)
        return -1;
    uint64_t f = spinlock_acquire(&g_uwin_lock);
    UserWinSlot *uw = &g_uwins[handle];
    if (!uw->active || uw->owner_pid != pid) {
        spinlock_release(&g_uwin_lock, f);
        return -1;
    }
    uw->active = 0;
    uw->zombie_free = 1;
    g_uwin_dirty = 1;
    spinlock_release(&g_uwin_lock, f);
    return 0;
}

void uwin_on_proc_exit(uint32_t pid)
{
    uint64_t f = spinlock_acquire(&g_uwin_lock);
    for (int i = 0; i < MAX_USER_WINS; ++i) {
        if (g_uwins[i].active && g_uwins[i].owner_pid == pid) {
            g_uwins[i].active = 0;
            g_uwins[i].zombie_free = 1;
            g_uwin_dirty = 1;
        }
    }
    spinlock_release(&g_uwin_lock, f);
}

static void push_ev(int handle, const UWinEvent *ev)
{
    if (handle < 0 || handle >= MAX_USER_WINS)
        return;
    uint64_t f = spinlock_acquire(&g_uwin_lock);
    UserWinSlot *uw = &g_uwins[handle];
    if (uw->active) {
        uint32_t next = (uw->ev_head + 1u) % UWIN_EV_CAP;
        if (next != uw->ev_tail) {
            uw->ev_q[uw->ev_head] = *ev;
            uw->ev_head = next;
        }
    }
    spinlock_release(&g_uwin_lock, f);
}

void uwin_push_key(int handle, uint32_t key)
{
    UWinEvent ev = { UWIN_EV_KEY, 0, 0, key, 0 };
    push_ev(handle, &ev);
}

void uwin_push_mouse(int handle, int32_t rx, int32_t ry, uint32_t btn)
{
    UWinEvent ev = { UWIN_EV_MOUSE, rx, ry, 0, btn };
    push_ev(handle, &ev);
}

void uwin_push_wheel(int handle, int32_t dz)
{
    UWinEvent ev = { UWIN_EV_WHEEL, 0, dz, 0, 0 };
    push_ev(handle, &ev);
}

int uwin_consume_any_dirty(void)
{
    int d = __atomic_exchange_n(&g_uwin_dirty, 0, __ATOMIC_SEQ_CST);
    return d;
}

void uwin_reap_closed(void)
{
    uint64_t f = spinlock_acquire(&g_uwin_lock);
    for (int i = 0; i < MAX_USER_WINS; ++i) {
        if (!g_uwins[i].active && g_uwins[i].zombie_free) {
            uint64_t phys = g_uwins[i].phys_base;
            uint64_t pages = g_uwins[i].n_pages;
            kmemset(&g_uwins[i], 0, sizeof(g_uwins[i]));
            spinlock_release(&g_uwin_lock, f);
            if (phys && pages)
                pmm_free_pages(phys, pages);
            f = spinlock_acquire(&g_uwin_lock);
        }
    }
    spinlock_release(&g_uwin_lock, f);
}

UserWinSlot *uwin_get_slot(int handle)
{
    if (handle < 0 || handle >= MAX_USER_WINS)
        return 0;
    return &g_uwins[handle];
}
