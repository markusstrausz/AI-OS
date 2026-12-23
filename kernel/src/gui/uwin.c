#include "gui/uwin.h"
#include "drivers/fb.h"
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
    if (!cr3 || w < 64 || h < 64 || w > UWIN_MAX_W || h > UWIN_MAX_H)
        return -1;

    uint64_t scr_w = 0, scr_h = 0;
    fb_get_info(&scr_w, &scr_h, 0, 0);
    if ((uint64_t)w + 4 > scr_w || (uint64_t)h + 60 > scr_h)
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

    uint64_t uva = 0x40000000ULL + (uint64_t)slot * 0x01000000ULL;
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
    uw->vw        = w;
    uw->vh        = h;
    uw->min_w     = w / 2 < 200 ? w / 2 : 200;
    uw->min_h     = h / 2 < 150 ? h / 2 : 150;
    if (uw->min_w < 160) uw->min_w = 160;
    if (uw->min_h < 100) uw->min_h = 100;
    uw->x         = 220 + (slot % 4) * 36;
    uw->y         = 70 + (slot % 4) * 28;
    if ((uint64_t)uw->x + (uint64_t)w + 8 > scr_w) uw->x = (int32_t)((scr_w - (uint64_t)w - 4) / 2);
    if (w > 800) uw->y = 32;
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

static void push_ev(int handle, const UWinEvent *ev);

void uwin_announce_resizable(int handle, uint32_t pid, int32_t min_w, int32_t min_h)
{
    if (handle < 0 || handle >= MAX_USER_WINS) return;
    uint64_t f = spinlock_acquire(&g_uwin_lock);
    UserWinSlot *uw = &g_uwins[handle];
    int other = 0;
    if (uw->active && uw->owner_pid == pid) {
        uw->resizable = 1;
        other = uw->vw != uw->w || uw->vh != uw->h;
        if (min_w >= 160 && min_w <= uw->w) uw->min_w = min_w;
        if (min_h >= 100 && min_h <= uw->h) uw->min_h = min_h;
    }
    spinlock_release(&g_uwin_lock, f);
    if (other) { /* the window got its size before the program was ready for it */
        UWinEvent ev = { UWIN_EV_RESIZE, uw->vw, uw->vh, 0, 0 };
        push_ev(handle, &ev);
    }
}

/* Called by the program itself (its address space is active): a new picture in another size */
int uwin_resize_buffer(int handle, uint32_t pid, uint64_t cr3, int32_t w, int32_t h, uint64_t *user_va_out)
{
    if (handle < 0 || handle >= MAX_USER_WINS || w < 64 || h < 64 || w > UWIN_MAX_W || h > UWIN_MAX_H)
        return -1;
    size_t pages = ((size_t)w * (size_t)h * 4u + PAGE_SIZE - 1) / PAGE_SIZE;
    uint64_t phys = pmm_alloc_pages(pages);
    if (!phys) return -1;
    kmemset((void *)(uintptr_t)phys_to_virt(phys), 0, pages * PAGE_SIZE);

    uint64_t f = spinlock_acquire(&g_uwin_lock);
    UserWinSlot *uw = &g_uwins[handle];
    int keep = -1;
    for (int i = 0; i < 4 && keep < 0; ++i) if (!uw->old_phys[i]) keep = i;
    if (!uw->active || uw->owner_pid != pid || keep < 0) {
        spinlock_release(&g_uwin_lock, f);
        pmm_free_pages(phys, pages);
        return -1;
    }
    uint64_t flags = VMM_PRESENT | VMM_USER | VMM_WRITE | VMM_NX | VMM_SHARED;
    for (uint64_t p = 0; p < uw->n_pages; ++p) vmm_unmap_page(cr3, uw->user_va + p * PAGE_SIZE);
    int ok = 1;
    for (size_t p = 0; p < pages && ok; ++p)
        if (vmm_map_page(cr3, uw->user_va + p * PAGE_SIZE, phys + p * PAGE_SIZE, flags) != 0) ok = 0;
    if (!ok) { /* out of memory for page tables: back to the old picture */
        for (size_t p = 0; p < pages; ++p) vmm_unmap_page(cr3, uw->user_va + p * PAGE_SIZE);
        for (uint64_t p = 0; p < uw->n_pages; ++p) (void)vmm_map_page(cr3, uw->user_va + p * PAGE_SIZE, uw->phys_base + p * PAGE_SIZE, flags);
        spinlock_release(&g_uwin_lock, f);
        pmm_free_pages(phys, pages);
        return -1;
    }
    /* Take over what is there, so that nothing flickers until the program has drawn */
    const uint32_t *op = uw->fb_kernel;
    uint32_t *np = (uint32_t *)(uintptr_t)phys_to_virt(phys);
    int32_t cw = w < uw->w ? w : uw->w, ch = h < uw->h ? h : uw->h;
    for (int32_t y = 0; y < ch; ++y) kmemcpy(np + (size_t)y * (size_t)w, op + (size_t)y * (size_t)uw->w, (size_t)cw * 4u);
    uw->old_phys[keep]  = uw->phys_base;
    uw->old_pages[keep] = uw->n_pages;
    uw->phys_base = phys;
    uw->n_pages   = pages;
    uw->fb_kernel = (uint32_t *)(uintptr_t)phys_to_virt(phys);
    uw->w = w;
    uw->h = h;
    if (user_va_out) *user_va_out = uw->user_va;
    spinlock_release(&g_uwin_lock, f);
    return 0;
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

void uwin_picture_rect(const UserWinSlot *uw, int32_t *ox, int32_t *oy, int32_t *pw, int32_t *ph)
{
    *ox = *oy = 0;
    *pw = uw->vw;
    *ph = uw->vh;
    if (uw->resizable || uw->w <= 0 || uw->h <= 0) return;
    if ((int64_t)uw->vw * uw->h > (int64_t)uw->vh * uw->w) *pw = (int32_t)((int64_t)uw->vh * uw->w / uw->h);
    else                                                   *ph = (int32_t)((int64_t)uw->vw * uw->h / uw->w);
    *ox = (uw->vw - *pw) / 2;
    *oy = (uw->vh - *ph) / 2;
}

/* Window coordinates to picture coordinates of a scaled program */
static void to_picture(int handle, int32_t *x, int32_t *y)
{
    UserWinSlot *uw = uwin_get_slot(handle);
    if (!uw || !uw->active || uw->resizable) return;
    int32_t ox, oy, pw, ph;
    uwin_picture_rect(uw, &ox, &oy, &pw, &ph);
    if (pw > 0 && ph > 0) {
        *x = (int32_t)((int64_t)(*x - ox) * uw->w / pw);
        *y = (int32_t)((int64_t)(*y - oy) * uw->h / ph);
    }
}

static void push_ev(int handle, const UWinEvent *ev)
{
    if (handle < 0 || handle >= MAX_USER_WINS)
        return;
    uint64_t f = spinlock_acquire(&g_uwin_lock);
    UserWinSlot *uw = &g_uwins[handle];
    if (uw->active) {
        uint32_t next = (uw->ev_head + 1u) % UWIN_EV_CAP;
        uint32_t last = (uw->ev_head + UWIN_EV_CAP - 1u) % UWIN_EV_CAP;
        if ((ev->type == UWIN_EV_MOVE || ev->type == UWIN_EV_RESIZE) && uw->ev_head != uw->ev_tail && uw->ev_q[last].type == ev->type) {
            uw->ev_q[last] = *ev;                       /* only the newest position matters */
        } else if (ev->type == UWIN_EV_MOVE &&
                   (uw->ev_head + UWIN_EV_CAP - uw->ev_tail) % UWIN_EV_CAP > UWIN_EV_CAP / 2) {
            /* a busy program: keep the room for clicks and keys */
        } else if (next != uw->ev_tail) {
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

/* The user gave the window another size */
void uwin_set_view(int handle, int32_t w, int32_t h)
{
    UserWinSlot *uw = uwin_get_slot(handle);
    if (!uw || !uw->active) return;
    if (w < uw->min_w) w = uw->min_w;
    if (h < uw->min_h) h = uw->min_h;
    if (w > UWIN_MAX_W) w = UWIN_MAX_W;
    if (h > UWIN_MAX_H) h = UWIN_MAX_H;
    if (w == uw->vw && h == uw->vh) return;
    uw->vw = w;
    uw->vh = h;
    if (uw->resizable) {
        UWinEvent ev = { UWIN_EV_RESIZE, w, h, 0, 0 };
        push_ev(handle, &ev);
    }
}

void uwin_push_mouse(int handle, int32_t rx, int32_t ry, uint32_t btn)
{
    to_picture(handle, &rx, &ry);
    UWinEvent ev = { UWIN_EV_MOUSE, rx, ry, 0, btn };
    push_ev(handle, &ev);
}

void uwin_push_wheel(int handle, int32_t dz)
{
    UWinEvent ev = { UWIN_EV_WHEEL, 0, dz, 0, 0 };
    push_ev(handle, &ev);
}

void uwin_push_move(int handle, int32_t rx, int32_t ry, uint32_t btn)
{
    to_picture(handle, &rx, &ry);
    UWinEvent ev = { UWIN_EV_MOVE, rx, ry, 0, btn };
    push_ev(handle, &ev);
}

void uwin_push_up(int handle, int32_t rx, int32_t ry)
{
    to_picture(handle, &rx, &ry);
    UWinEvent ev = { UWIN_EV_UP, rx, ry, 0, 0 };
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
        for (int k = 0; k < 4; ++k) { /* the desktop is not drawing now */
            uint64_t op = g_uwins[i].old_phys[k], on = g_uwins[i].old_pages[k];
            if (!op) continue;
            g_uwins[i].old_phys[k] = 0;
            spinlock_release(&g_uwin_lock, f);
            pmm_free_pages(op, on);
            f = spinlock_acquire(&g_uwin_lock);
        }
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
