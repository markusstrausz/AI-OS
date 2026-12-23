#include "syscall.h"
#include "../cpu/rtc.h"
#include "../dev/clip.h"
#include "../drivers/audio.h"
#include "../drivers/serial.h"
#include "../drivers/timer.h"
#include "../fs/fat32.h"
#include "../fs/vfs.h"
#include "../gui/uwin.h"
#include "../lib/kstring.h"
#include "../lib/sync.h"
#include "../mm/heap.h"
#include "../mm/pmm.h"
#include "../mm/vmm.h"
#include "../net/net.h"
#include "../net/stream.h"
#include "../sched/sched.h"

#define TERM_OUT_CAP 8192
#define TERM_IN_CAP  1024
#define MAX_PROC_FDS 16
#define MAX_HEAP_SZ  (256ULL * 1024ULL * 1024ULL)
#define MAX_FD_SIZE  (32ULL * 1024ULL * 1024ULL)

static char g_term_out[TERM_OUT_CAP];
static volatile uint32_t g_term_head = 0;
static volatile uint32_t g_term_tail = 0;
static Spinlock g_term_lock = {0};

static char g_term_in[TERM_IN_CAP];
static volatile uint32_t g_in_head = 0;
static volatile uint32_t g_in_tail = 0;
static Spinlock g_in_lock = {0};
static volatile uint32_t g_fg_pid = 0;

static uint64_t g_syscall_gs[2] __attribute__((aligned(16)));
static int g_syscall_msr_ok = 0;

static uint32_t g_cap_pid = 0;
static char    *g_cap_buf = 0;
static size_t   g_cap_cap = 0;
static size_t  *g_cap_len = 0;
static Spinlock g_cap_lock = {0};

extern void syscall_msr_entry(void);

static inline uint64_t rdmsr64(uint32_t msr)
{
    uint32_t lo = 0, hi = 0;
    __asm__ volatile("rdmsr" : "=a"(lo), "=d"(hi) : "c"(msr));
    return ((uint64_t)hi << 32) | lo;
}

static inline void wrmsr64(uint32_t msr, uint64_t val)
{
    uint32_t lo = (uint32_t)(val & 0xFFFFFFFFULL);
    uint32_t hi = (uint32_t)(val >> 32);
    __asm__ volatile("wrmsr" : : "c"(msr), "a"(lo), "d"(hi));
}

void syscall_set_kstack(uint64_t ktop)
{
    g_syscall_gs[0] = ktop;
}

int syscall_msr_enabled(void)
{
    return g_syscall_msr_ok;
}

void syscall_set_stdout_cap(uint32_t pid, char *buf, size_t cap, size_t *len_out)
{
    uint64_t fl = spinlock_acquire(&g_cap_lock);
    g_cap_pid = pid;
    g_cap_buf = buf;
    g_cap_cap = cap;
    g_cap_len = len_out;
    spinlock_release(&g_cap_lock, fl);
}

typedef struct {
    int      used;
    uint32_t owner_pid;
    int      flags;
    char     path[128];
    uint8_t *buf;
    size_t   size;
    size_t   cap;
    size_t   pos;
    int      dirty;
} KernelFd;

#define TOTAL_FD_SLOTS 64
static KernelFd g_fds[TOTAL_FD_SLOTS];
static Spinlock g_fd_lock = {0};
static uint64_t g_prng_state = 0x9E3779B97F4A7C15ULL;
static int g_gui_enabled = 1;

void syscall_set_gui_enabled(int enabled)
{
    g_gui_enabled = enabled != 0;
}

void term_out_push(const char *str)
{
    if (!str)
        return;
    uint64_t f = spinlock_acquire(&g_term_lock);
    while (*str) {
        uint32_t next = (g_term_head + 1u) % TERM_OUT_CAP;
        if (next == g_term_tail)
            g_term_tail = (g_term_tail + 1u) % TERM_OUT_CAP;
        g_term_out[g_term_head] = *str++;
        g_term_head = next;
    }
    spinlock_release(&g_term_lock, f);
}

int term_out_pop_char(char *ch_out)
{
    uint64_t f = spinlock_acquire(&g_term_lock);
    if (g_term_head == g_term_tail) {
        spinlock_release(&g_term_lock, f);
        return 0;
    }
    *ch_out = g_term_out[g_term_tail];
    g_term_tail = (g_term_tail + 1u) % TERM_OUT_CAP;
    spinlock_release(&g_term_lock, f);
    return 1;
}

void term_in_push(char ch)
{
    uint64_t f = spinlock_acquire(&g_in_lock);
    uint32_t next = (g_in_head + 1u) % TERM_IN_CAP;
    if (next != g_in_tail) {
        g_term_in[g_in_head] = ch;
        g_in_head = next;
    }
    spinlock_release(&g_in_lock, f);
}

void term_in_push_str(const char *str)
{
    if (!str) return;
    while (*str)
        term_in_push(*str++);
}

int term_in_pop_char(char *ch_out)
{
    uint64_t f = spinlock_acquire(&g_in_lock);
    if (g_in_head == g_in_tail) {
        spinlock_release(&g_in_lock, f);
        return 0;
    }
    *ch_out = g_term_in[g_in_tail];
    g_in_tail = (g_in_tail + 1u) % TERM_IN_CAP;
    spinlock_release(&g_in_lock, f);
    return 1;
}

void term_set_fg_pid(uint32_t pid)
{
    g_fg_pid = pid;
    if (pid != 0) {
        uint64_t f = spinlock_acquire(&g_in_lock);
        g_in_head = 0;
        g_in_tail = 0;
        spinlock_release(&g_in_lock, f);
    }
}

uint32_t term_get_fg_pid(void)
{
    if (g_fg_pid != 0 && !sched_is_pid_alive(g_fg_pid))
        g_fg_pid = 0;
    return g_fg_pid;
}

static int close_fd_slot(KernelFd *kfd)
{
    if (!kfd || !kfd->used)
        return -1;
    int rc = 0;
    if (kfd->dirty && kfd->path[0]) {
        rc = vfs_write_file(kfd->path, kfd->buf ? (const void *)kfd->buf : (const void *)"", kfd->size);
    }
    if (kfd->buf)
        kfree(kfd->buf);
    kmemset(kfd, 0, sizeof(*kfd));
    return rc;
}

static void syscall_on_proc_exit(uint32_t pid)
{
    if (g_fg_pid == pid)
        g_fg_pid = 0;
    uint64_t f = spinlock_acquire(&g_fd_lock);
    for (int i = 0; i < TOTAL_FD_SLOTS; ++i) {
        if (g_fds[i].used && g_fds[i].owner_pid == pid) {
            (void)close_fd_slot(&g_fds[i]);
        }
    }
    spinlock_release(&g_fd_lock, f);
}

static KernelFd *find_proc_fd(uint32_t pid, int fd_num)
{
    int slot = fd_num - 3;
    if (slot < 0 || slot >= TOTAL_FD_SLOTS)
        return 0;
    if (!g_fds[slot].used || g_fds[slot].owner_pid != pid)
        return 0;
    return &g_fds[slot];
}

static uint64_t next_rand64(void)
{
    uint32_t lo = 0, hi = 0;
    __asm__ volatile("rdtsc" : "=a"(lo), "=d"(hi));
    uint64_t ent = (((uint64_t)hi << 32) | lo) ^ timer_uptime_ms();
    g_prng_state ^= ent;
    g_prng_state ^= g_prng_state >> 12;
    g_prng_state ^= g_prng_state << 25;
    g_prng_state ^= g_prng_state >> 27;
    return g_prng_state * 0x2545F4914F6CDD1DULL;
}

static uint64_t handle_syscall(InterruptFrame *frame)
{
    uint64_t num = frame->rax;
    uint64_t a1  = frame->rdi;
    uint64_t a2  = frame->rsi;
    uint64_t a3  = frame->rdx;
    Task *cur    = sched_current_task();
    uint64_t cr3 = cur->cr3;

    switch (num) {
    case SYS_WRITE: {
        int fd = (int)a1;
        size_t len = (size_t)a3;
        if (len == 0) { frame->rax = 0; break; }
        if (len > 4096) len = 4096;

        char *tmp = (char *)kmalloc(len + 1);
        if (!tmp) { frame->rax = (uint64_t)-1; break; }
        if (copy_from_user(cr3, tmp, a2, len) != 0) {
            kfree(tmp);
            frame->rax = (uint64_t)-1;
            break;
        }
        tmp[len] = '\0';

        if (fd == 1 || fd == 2) {
            if (g_gui_enabled) serial_puts(tmp);
            int captured = 0;
            uint64_t cfl = spinlock_acquire(&g_cap_lock);
            if (g_cap_pid && g_cap_pid == cur->pid && g_cap_buf && g_cap_len && g_cap_cap > 0) {
                size_t l = *g_cap_len;
                for (size_t k = 0; k < len && l + 1 < g_cap_cap; ++k) {
                    g_cap_buf[l++] = tmp[k];
                }
                g_cap_buf[l] = '\0';
                *g_cap_len = l;
                captured = 1;
            }
            spinlock_release(&g_cap_lock, cfl);
            if (!captured) term_out_push(tmp);
            frame->rax = len;
        } else {
            uint64_t fl = spinlock_acquire(&g_fd_lock);
            KernelFd *kfd = find_proc_fd(cur->pid, fd);
            if (!kfd) {
                spinlock_release(&g_fd_lock, fl);
                kfree(tmp);
                frame->rax = (uint64_t)-1;
                break;
            }
            if ((kfd->flags & SYS_O_WRONLY) == 0 &&
                (kfd->flags & SYS_O_RDWR) == 0) {
                spinlock_release(&g_fd_lock, fl);
                kfree(tmp);
                frame->rax = (uint64_t)-1;
                break;
            }
            if (kfd->flags & SYS_O_APPEND)
                kfd->pos = kfd->size;
            if (len > MAX_FD_SIZE || kfd->pos > MAX_FD_SIZE - len) {
                spinlock_release(&g_fd_lock, fl);
                kfree(tmp);
                frame->rax = (uint64_t)-1;
                break;
            }
            size_t needed = kfd->pos + len;
            if (needed + 1 > kfd->cap) {
                size_t ncap = (needed + 1) * 2;
                if (ncap < 512) ncap = 512;
                if (ncap > MAX_FD_SIZE + 1) ncap = MAX_FD_SIZE + 1;
                uint8_t *nb = (uint8_t *)krealloc(kfd->buf, ncap);
                if (!nb) {
                    spinlock_release(&g_fd_lock, fl);
                    kfree(tmp);
                    frame->rax = (uint64_t)-1;
                    break;
                }
                kfd->buf = nb;
                kfd->cap = ncap;
            }
            /* Zero-fill hole if seeking past EOF to prevent kernel heap data leak */
            if (kfd->pos > kfd->size) {
                kmemset(kfd->buf + kfd->size, 0, kfd->pos - kfd->size);
            }
            kmemcpy(kfd->buf + kfd->pos, tmp, len);
            kfd->pos += len;
            if (kfd->pos > kfd->size)
                kfd->size = kfd->pos;
            kfd->buf[kfd->size] = '\0';
            kfd->dirty = 1;
            spinlock_release(&g_fd_lock, fl);
            frame->rax = len;
        }
        kfree(tmp);
        break;
    }

    case SYS_OPEN: {
        char path[128];
        if (copy_user_str(cr3, path, a1, sizeof(path)) < 0 || path[0] != '/') {
            frame->rax = (uint64_t)-1;
            break;
        }
        int oflags = (int)a2;
        {
            int allowed = SYS_O_RDONLY | SYS_O_WRONLY | SYS_O_RDWR |
                          SYS_O_CREAT | SYS_O_TRUNC | SYS_O_APPEND;
            if ((oflags & ~allowed) != 0 ||
                ((oflags & (SYS_O_WRONLY | SYS_O_RDWR)) == (SYS_O_WRONLY | SYS_O_RDWR)))
            {
                frame->rax = (uint64_t)-1;
                break;
            }
            if ((oflags & (SYS_O_WRONLY | SYS_O_RDWR)) == 0)
                oflags |= SYS_O_RDONLY;
        }
        const void *rdata = 0;
        size_t rsize = 0;
        int exists = (vfs_read_file(path, &rdata, &rsize) == 0);
        if (!exists && !(oflags & SYS_O_CREAT)) {
            frame->rax = (uint64_t)-1;
            break;
        }

        uint64_t fl = spinlock_acquire(&g_fd_lock);
        int slot = -1;
        for (int i = 0; i < TOTAL_FD_SLOTS; ++i) {
            if (!g_fds[i].used) { slot = i; break; }
        }
        if (slot < 0) {
            spinlock_release(&g_fd_lock, fl);
            frame->rax = (uint64_t)-1;
            break;
        }

        KernelFd *kfd = &g_fds[slot];
        kmemset(kfd, 0, sizeof(*kfd));
        kfd->used = 1;
        kfd->owner_pid = cur->pid;
        kfd->flags = oflags;
        kstrncpy(kfd->path, path, sizeof(kfd->path));

        if (exists && !(oflags & SYS_O_TRUNC) && rsize > 0 && rdata) {
            kfd->buf = (uint8_t *)kmalloc(rsize + 1);
            if (!kfd->buf) {
                kmemset(kfd, 0, sizeof(*kfd));
                spinlock_release(&g_fd_lock, fl);
                frame->rax = (uint64_t)-1;
                break;
            }
            kmemcpy(kfd->buf, rdata, rsize);
            kfd->buf[rsize] = '\0';
            kfd->size = rsize;
            kfd->cap  = rsize + 1;
        } else {
            kfd->buf = (uint8_t *)kmalloc(256);
            if (!kfd->buf) {
                kmemset(kfd, 0, sizeof(*kfd));
                spinlock_release(&g_fd_lock, fl);
                frame->rax = (uint64_t)-1;
                break;
            }
            kfd->buf[0] = '\0';
            kfd->size = 0;
            kfd->cap  = 256;
            if (!exists || (oflags & SYS_O_TRUNC))
                kfd->dirty = 1;
        }
        spinlock_release(&g_fd_lock, fl);
        frame->rax = (uint64_t)(slot + 3);
        break;
    }

    case SYS_READ: {
        int fd = (int)a1;
        size_t len = (size_t)a3;
        if (len == 0) { frame->rax = 0; break; }
        if (len > 4096) len = 4096;
        if (vmm_check_user_range(cr3, a2, len, 1) != 0) {
            frame->rax = (uint64_t)-1;
            break;
        }

        if (fd == 0) {
            char tmp[256];
            size_t cap = (len < sizeof(tmp)) ? len : sizeof(tmp);
            size_t got = 0;
            char ch = 0;
            while (got < cap && term_in_pop_char(&ch)) {
                if ((unsigned char)ch == 4) { /* Ctrl+D EOF */
                    if (got == 0) {
                        frame->rax = 0;
                        goto done_read;
                    }
                    break;
                }
                tmp[got++] = ch;
                if (ch == '\n') break;
            }
            if (got == 0) {
                frame->rax = (uint64_t)-11; /* EAGAIN */
            } else if (copy_to_user(cr3, a2, tmp, got) != 0) {
                frame->rax = (uint64_t)-1;
            } else {
                frame->rax = got;
            }
        done_read:
            break;
        }

        uint64_t fl = spinlock_acquire(&g_fd_lock);
        KernelFd *kfd = find_proc_fd(cur->pid, fd);
        if (!kfd) {
            spinlock_release(&g_fd_lock, fl);
            frame->rax = (uint64_t)-1;
            break;
        }
        if ((kfd->flags & SYS_O_WRONLY) != 0 &&
            (kfd->flags & SYS_O_RDWR) == 0) {
            spinlock_release(&g_fd_lock, fl);
            frame->rax = (uint64_t)-1;
            break;
        }
        size_t avail = (kfd->pos < kfd->size) ? (kfd->size - kfd->pos) : 0;
        size_t n = (len < avail) ? len : avail;
        if (n > 0) {
            uint8_t *tmp = (uint8_t *)kmalloc(n);
            if (!tmp) {
                spinlock_release(&g_fd_lock, fl);
                frame->rax = (uint64_t)-1;
                break;
            }
            kmemcpy(tmp, kfd->buf + kfd->pos, n);
            kfd->pos += n;
            spinlock_release(&g_fd_lock, fl);
            int cpy_rc = copy_to_user(cr3, a2, tmp, n);
            kfree(tmp);
            frame->rax = (cpy_rc == 0) ? n : (uint64_t)-1;
        } else {
            spinlock_release(&g_fd_lock, fl);
            frame->rax = 0;
        }
        break;
    }

    case SYS_CLOSE: {
        int fd = (int)a1;
        uint64_t fl = spinlock_acquire(&g_fd_lock);
        KernelFd *kfd = find_proc_fd(cur->pid, fd);
        if (!kfd) {
            spinlock_release(&g_fd_lock, fl);
            frame->rax = (uint64_t)-1;
            break;
        }
        int wrc = close_fd_slot(kfd); /* the file is written here: disk full, stick gone, ... */
        spinlock_release(&g_fd_lock, fl);
        frame->rax = wrc == 0 ? 0 : (uint64_t)-1;
        break;
    }

    case SYS_LSEEK: {
        int fd = (int)a1;
        int64_t off = (int64_t)a2;
        int whence = (int)a3;
        if (whence < 0 || whence > 2) {
            frame->rax = (uint64_t)-1;
            break;
        }
        uint64_t fl = spinlock_acquire(&g_fd_lock);
        KernelFd *kfd = find_proc_fd(cur->pid, fd);
        if (!kfd) {
            spinlock_release(&g_fd_lock, fl);
            frame->rax = (uint64_t)-1;
            break;
        }
        int64_t np = 0;
        if (whence == 0) np = off;
        else if (whence == 1) {
            if ((off > 0 && kfd->pos > (size_t)(INT64_MAX - off)) ||
                (off < 0 && kfd->pos < (size_t)(-(off + 1)))) {
                spinlock_release(&g_fd_lock, fl);
                frame->rax = (uint64_t)-1;
                break;
            }
            np = (int64_t)kfd->pos + off;
        } else {
            if ((off > 0 && kfd->size > (size_t)(INT64_MAX - off)) ||
                (off < 0 && kfd->size < (size_t)(-(off + 1)))) {
                spinlock_release(&g_fd_lock, fl);
                frame->rax = (uint64_t)-1;
                break;
            }
            np = (int64_t)kfd->size + off;
        }
        if (np < 0) np = 0;
        kfd->pos = (size_t)np;
        spinlock_release(&g_fd_lock, fl);
        frame->rax = (uint64_t)np;
        break;
    }

    case SYS_STAT: {
        char path[128];
        if (copy_user_str(cr3, path, a1, sizeof(path)) < 0) {
            frame->rax = (uint64_t)-1;
            break;
        }
        VfsType tp = VFS_FILE;
        size_t sz = 0;
        if (vfs_stat(path, &tp, &sz) != 0) {
            frame->rax = (uint64_t)-1;
            break;
        }
        SysStat st;
        st.type = (tp == VFS_DIR) ? 2u : 1u;
        st.size = sz;
        frame->rax = (copy_to_user(cr3, a2, &st, sizeof(st)) == 0) ? 0 : (uint64_t)-1;
        break;
    }

    case SYS_READDIR: {
        char path[128];
        int max_cnt = (int)a3;
        if (max_cnt > VFS_LIST_MAX) max_cnt = VFS_LIST_MAX;
        if (max_cnt <= 0 || copy_user_str(cr3, path, a1, sizeof(path)) < 0) {
            frame->rax = (uint64_t)-1;
            break;
        }
        if ((size_t)max_cnt > (UINT64_MAX - a2) / sizeof(SysDirent) ||
            vmm_check_user_range(cr3, a2, (size_t)max_cnt * sizeof(SysDirent), 1) != 0) {
            frame->rax = (uint64_t)-1;
            break;
        }
        VfsItem *items = (VfsItem *)kmalloc((size_t)max_cnt * sizeof(VfsItem));
        int n = items ? vfs_list_copy(path, items, max_cnt) : -1;
        for (int i = 0; i < n; ++i) {
            SysDirent de;
            kmemset(&de, 0, sizeof(de));
            kstrncpy(de.name, items[i].name, sizeof(de.name));
            de.type = (items[i].type == VFS_DIR) ? 2u : 1u;
            de.size = items[i].size;
            if (copy_to_user(cr3, a2 + (uint64_t)i * sizeof(SysDirent), &de, sizeof(de)) != 0)
                n = -1;
        }
        if (items) kfree(items);
        frame->rax = (uint64_t)(int64_t)n;
        break;
    }

    case SYS_MKDIR: {
        char path[128];
        if (copy_user_str(cr3, path, a1, sizeof(path)) < 0) {
            frame->rax = (uint64_t)-1;
            break;
        }
        frame->rax = vfs_mkdir(path) ? 0 : (uint64_t)-1;
        break;
    }

    case SYS_UNLINK: {
        char path[128];
        if (copy_user_str(cr3, path, a1, sizeof(path)) < 0) {
            frame->rax = (uint64_t)-1;
            break;
        }
        frame->rax = (vfs_delete(path) == 0) ? 0 : (uint64_t)-1;
        break;
    }

    case SYS_SBRK: {
        int64_t inc = (int64_t)a1;
        if (!cur->is_user || cur->heap_start == 0) {
            frame->rax = (uint64_t)-1;
            break;
        }
        uint64_t old_end = cur->heap_end;
        if (inc == 0) {
            frame->rax = old_end;
            break;
        }
        if (inc < 0) {
            uint64_t dec = (uint64_t)(-(inc + 1)) + 1ULL;
            if (dec > old_end - cur->heap_start) {
                frame->rax = (uint64_t)-1;
                break;
            }
            cur->heap_end = old_end - dec;
            frame->rax = old_end;
            break;
        }
        uint64_t new_end = old_end + (uint64_t)inc;
        if (new_end < old_end || new_end - cur->heap_start > MAX_HEAP_SZ) {
            frame->rax = (uint64_t)-1;
            break;
        }
        uint64_t map_from = (old_end + PAGE_SIZE - 1) & ~(PAGE_SIZE - 1);
        uint64_t map_to   = (new_end + PAGE_SIZE - 1) & ~(PAGE_SIZE - 1);
        for (uint64_t va = map_from; va < map_to; va += PAGE_SIZE) {
            if (!vmm_virt_to_phys(cr3, va, 0)) {
                uint64_t pa = pmm_alloc_page();
                if (!pa || vmm_map_page(cr3, va, pa, VMM_PRESENT | VMM_USER | VMM_WRITE | VMM_NX) != 0) {
                    if (pa) pmm_free_page(pa);
                    frame->rax = (uint64_t)-1;
                    goto done_sbrk;
                }
                cur->mem_bytes += PAGE_SIZE;
            }
        }
        cur->heap_end = new_end;
        frame->rax = old_end;
    done_sbrk:
        break;
    }

    case SYS_AUDIO_BEEP:
        audio_play_tone((uint32_t)a1, (uint32_t)a2);
        frame->rax = 0;
        break;

    case SYS_RAND:
        frame->rax = next_rand64();
        break;

    case SYS_PROC_ALIVE:
        frame->rax = (uint64_t)sched_is_pid_alive((uint32_t)a1);
        break;

    case SYS_AUDIO_PCM: {
        uint32_t frames = (uint32_t)a2;
        uint32_t rate   = (uint32_t)(a3 & 0xFFFFFu);
        uint32_t ch     = (uint32_t)((a3 >> 20) & 0xFu);
        if (ch != 1 && ch != 2) ch = 1;
        if (frames == 0 || frames > 16000u || rate < 4000u || rate > 96000u) {
            frame->rax = (uint64_t)-1;
            break;
        }
        size_t bytes = (size_t)frames * ch * sizeof(int16_t);
        int16_t *tmp = (int16_t *)kmalloc(bytes);
        if (!tmp || copy_from_user(cr3, tmp, a1, bytes) != 0) {
            if (tmp) kfree(tmp);
            frame->rax = (uint64_t)-1;
            break;
        }
        int rc = audio_play_pcm_async(tmp, frames, rate, ch);
        kfree(tmp);
        frame->rax = (uint64_t)rc;
        break;
    }

    case SYS_AUDIO_CTRL: {
        uint32_t op = (uint32_t)a1;
        if (op == 0) frame->rax = (uint64_t)audio_is_busy();
        else if (op == 1) { audio_stop(); frame->rax = 0; }
        else if (op == 2) { audio_set_volume((uint32_t)a2); frame->rax = 0; }
        else if (op == 3) frame->rax = (uint64_t)audio_has_ac97();
        else frame->rax = (uint64_t)-1;
        break;
    }

    case SYS_WIN_CREATE: {
        if (!g_gui_enabled) {
            term_out_push("Fenster sind im Konsolenmodus nicht verfuegbar.\n");
            frame->rax = (uint64_t)-1;
            break;
        }
        char title[48];
        if (copy_user_str(cr3, title, a1, sizeof(title)) < 0) {
            kstrncpy(title, "AI-OS App", sizeof(title));
        }
        int32_t w = (int32_t)((a2 >> 16) & 0xFFFFu);
        int32_t h = (int32_t)(a2 & 0xFFFFu);
        uint64_t fb_uva = 0;
        int handle = uwin_create(cur->pid, cr3, title, w, h, &fb_uva);
        if (handle < 0) {
            frame->rax = (uint64_t)-1;
            break;
        }
        if (a3 && copy_to_user(cr3, a3, &fb_uva, sizeof(fb_uva)) != 0) {
            uwin_close(handle, cur->pid);
            frame->rax = (uint64_t)-1;
            break;
        }
        frame->rax = (uint64_t)handle;
        break;
    }

    case SYS_WIN_PRESENT:
        frame->rax = (uint64_t)uwin_present((int)a1, cur->pid);
        break;

    case SYS_WIN_EVENT: {
        UWinEvent ev;
        int rc = uwin_pop_event((int)a1, cur->pid, &ev);
        if (rc == 1) {
            if (copy_to_user(cr3, a2, &ev, sizeof(ev)) != 0)
                rc = -1;
        }
        frame->rax = (uint64_t)rc;
        break;
    }

    case SYS_WIN_RESIZE: {
        if (a2 == 0) {
            uwin_announce_resizable((int)a1, cur->pid, (int32_t)((a3 >> 16) & 0xFFFFu), (int32_t)(a3 & 0xFFFFu));
            frame->rax = 0;
            break;
        }
        uint64_t va = 0;
        int rc = uwin_resize_buffer((int)a1, cur->pid, cr3, (int32_t)((a2 >> 16) & 0xFFFFu), (int32_t)(a2 & 0xFFFFu), &va);
        if (rc == 0 && a3 && copy_to_user(cr3, a3, &va, sizeof(va)) != 0) rc = -1;
        frame->rax = (uint64_t)(int64_t)rc;
        break;
    }

    case SYS_WIN_CLOSE:
        frame->rax = (uint64_t)uwin_close((int)a1, cur->pid);
        break;

    case SYS_CLIP_SET: {
        size_t len = (size_t)a2;
        if (len >= CLIP_MAX_BYTES) { frame->rax = (uint64_t)-1; break; } /* too long: keep the old content */
        if (len == 0 || !a1) {
            clip_clear();
            frame->rax = 0;
            break;
        }
        char *tmp = (char *)kmalloc(len + 1);
        if (!tmp) { frame->rax = (uint64_t)-1; break; }
        int rc = -1;
        if (copy_from_user(cr3, tmp, a1, len) == 0) {
            tmp[len] = '\0';
            rc = clip_set(tmp, len);
        }
        kfree(tmp);
        frame->rax = (uint64_t)rc;
        break;
    }

    case SYS_CLIP_GET: {
        size_t cap = (size_t)a2;
        if (!a1 || cap == 0) { frame->rax = clip_len(); break; } /* only the length */
        if (cap > clip_len() + 1) cap = clip_len() + 1;
        char *tmp = (char *)kmalloc(cap);
        if (!tmp) { frame->rax = (uint64_t)-1; break; }
        int n = clip_get(tmp, cap);
        if (copy_to_user(cr3, a1, tmp, (size_t)n + 1) != 0)
            n = -1;
        kfree(tmp);
        frame->rax = (uint64_t)n;
        break;
    }

    case SYS_NET_DNS: {
        char host[128];
        if (copy_user_str(cr3, host, a1, sizeof(host)) < 0) {
            frame->rax = (uint64_t)-1;
            break;
        }
        uint32_t ip = 0;
        int rc = net_dns_resolve(host, &ip);
        if (rc == 0 && copy_to_user(cr3, a2, &ip, sizeof(ip)) != 0)
            rc = -1;
        frame->rax = (uint64_t)rc;
        break;
    }

    case SYS_NET_CONNECT:
        frame->rax = (uint64_t)net_tcp_connect((uint32_t)a1, (uint16_t)a2, 3000);
        break;

    case SYS_NET_SEND: {
        size_t len = (size_t)a3;
        if (len > 4096) len = 4096;
        uint8_t *tmp = (uint8_t *)kmalloc(len ? len : 1);
        if (!tmp || copy_from_user(cr3, tmp, a2, len) != 0) {
            if (tmp) kfree(tmp);
            frame->rax = (uint64_t)-1;
            break;
        }
        int rc = net_tcp_send((int)a1, tmp, len);
        kfree(tmp);
        frame->rax = (uint64_t)rc;
        break;
    }

    case SYS_NET_RECV: {
        size_t cap = (size_t)a3;
        if (cap > 4096) cap = 4096;
        if (vmm_check_user_range(cr3, a2, cap, 1) != 0) {
            frame->rax = (uint64_t)-1;
            break;
        }
        uint8_t *tmp = (uint8_t *)kmalloc(cap ? cap : 1);
        if (!tmp) { frame->rax = (uint64_t)-1; break; }
        int rc = net_tcp_recv((int)a1, tmp, cap, 200);
        if (rc > 0 && copy_to_user(cr3, a2, tmp, (size_t)rc) != 0)
            rc = -1;
        kfree(tmp);
        frame->rax = (uint64_t)rc;
        break;
    }

    case SYS_NET_CLOSE:
        net_tcp_close((int)a1);
        frame->rax = 0;
        break;

    case SYS_NET_HTTP: {
        SysHttpReq req;
        if (copy_from_user(cr3, &req, a1, sizeof(req)) != 0 || req.out_cap == 0) {
            frame->rax = (uint64_t)-1;
            break;
        }
        char url[256];
        if (copy_user_str(cr3, url, req.url_ptr, sizeof(url)) < 0) {
            frame->rax = (uint64_t)-1;
            break;
        }
        size_t cap = (size_t)req.out_cap;
        if (cap > 65536) cap = 65536;
        if (vmm_check_user_range(cr3, req.out_ptr, cap, 1) != 0) {
            frame->rax = (uint64_t)-1;
            break;
        }
        char *buf = (char *)kmalloc(cap);
        if (!buf) { frame->rax = (uint64_t)-1; break; }
        size_t blen = 0;
        int status = net_http_get(url, buf, cap, &blen);
        if (status > 0 && blen > 0) {
            if (copy_to_user(cr3, req.out_ptr, buf, (blen < cap) ? blen : cap) != 0)
                status = -1;
        }
        if (req.out_len_ptr) {
            uint64_t bl64 = (uint64_t)blen;
            if (copy_to_user(cr3, req.out_len_ptr, &bl64, sizeof(bl64)) != 0)
                status = -1;
        }
        kfree(buf);
        frame->rax = (uint64_t)status;
        break;
    }

    case SYS_STREAM_OPEN: {
        char host[256];
        if (copy_user_str(cr3, host, a1, sizeof(host)) < 0) { frame->rax = (uint64_t)-1; break; }
        frame->rax = (uint64_t)(int64_t)stream_open(cur->pid, host, (uint16_t)a2, (int)((a2 >> 16) & 1u));
        break;
    }

    case SYS_STREAM_SEND: {
        size_t len = (size_t)a3;
        if (len > 16384) len = 16384;
        uint8_t *tmp = (uint8_t *)kmalloc(len ? len : 1);
        int64_t rc = -1;
        if (tmp && copy_from_user(cr3, tmp, a2, len) == 0)
            rc = stream_send(cur->pid, (int)a1, tmp, len);
        if (tmp) kfree(tmp);
        frame->rax = (uint64_t)rc;
        break;
    }

    case SYS_STREAM_RECV: {
        size_t cap = (size_t)(a3 & 0xFFFFFFFFu);
        uint32_t timeout = (uint32_t)(a3 >> 32);
        if (cap > 16384) cap = 16384;
        if (timeout > 5000) timeout = 5000;
        if (cap == 0 || vmm_check_user_range(cr3, a2, cap, 1) != 0) { frame->rax = (uint64_t)-1; break; }
        uint8_t *tmp = (uint8_t *)kmalloc(cap);
        if (!tmp) { frame->rax = (uint64_t)-1; break; }
        int64_t rc = stream_recv(cur->pid, (int)a1, tmp, cap, timeout);
        if (rc > 0 && copy_to_user(cr3, a2, tmp, (size_t)rc) != 0) rc = -1;
        kfree(tmp);
        frame->rax = (uint64_t)rc;
        break;
    }

    case SYS_STREAM_CLOSE:
        stream_close(cur->pid, (int)a1);
        frame->rax = 0;
        break;

    case SYS_NET_STRERROR: {
        const char *msg = net_http_strerror((int)(int64_t)a1);
        size_t n = kstrlen(msg) + 1;
        frame->rax = (n <= a3 && copy_to_user(cr3, a2, msg, n) == 0) ? 0 : (uint64_t)-1;
        break;
    }

    case SYS_TIME:
        frame->rax = (uint64_t)rtc_read_unix();
        break;

    case SYS_DISK_READY:
        frame->rax = fat32v_writable(fat32_disk_volume()) ? 1u : 0u;
        break;

    case SYS_YIELD:
        __asm__ volatile("cli");
        frame->rax = 0;
        return sched_schedule(frame);

    case SYS_SLEEP: {
        uint64_t ms = a1;
        if (ms > 10000) ms = 10000;
        uint64_t ticks_wait = (ms + 9ULL) / 10ULL;
        if (ticks_wait == 0) ticks_wait = 1;
        __asm__ volatile("cli");
        cur->wake_tick = timer_ticks() + ticks_wait;
        cur->state     = TASK_SLEEPING;
        frame->rax     = 0;
        return sched_schedule(frame);
    }

    case SYS_GETPID:
        frame->rax = sched_current_pid();
        break;

    case SYS_GETUID:
        frame->rax = sched_current_uid();
        break;

    case SYS_GETGID:
        frame->rax = sched_current_gid();
        break;

    case SYS_UPTIME:
        frame->rax = timer_uptime_ms();
        break;

    case SYS_EXIT:
        serial_printf("[USER] PID %u (%s) exited with code %llu\n",
                      (unsigned)cur->pid, cur->name, (unsigned long long)a1);
        __asm__ volatile("cli");
        sched_mark_current_dead();
        return sched_schedule(frame);

    default:
        frame->rax = (uint64_t)-1;
        break;
    }
    return (uint64_t)(uintptr_t)frame;
}

void syscall_init(void)
{
    kmemset(g_fds, 0, sizeof(g_fds));
    syscall_register_handler(handle_syscall);
    sched_register_exit_hook(syscall_on_proc_exit);

    /* Enable x86-64 SYSCALL/SYSRET MSRs (IA32_EFER.SCE, STAR, LSTAR, FMASK, KERNEL_GS_BASE) */
    uint32_t eax = 0, ebx = 0, ecx = 0, edx = 0;
    __asm__ volatile("cpuid" : "=a"(eax), "=b"(ebx), "=c"(ecx), "=d"(edx) : "a"(0x80000001u), "c"(0));
    if (edx & (1u << 11)) {
        uint64_t efer = rdmsr64(0xC0000080u);
        wrmsr64(0xC0000080u, efer | 1ULL);
        wrmsr64(0xC0000081u, (0x0010ULL << 48) | (0x0008ULL << 32));
        wrmsr64(0xC0000082u, (uint64_t)(uintptr_t)syscall_msr_entry);
        wrmsr64(0xC0000084u, 0x200ULL);
        g_syscall_gs[0] = 0;
        g_syscall_gs[1] = 0;
        wrmsr64(0xC0000101u, 0ULL);
        wrmsr64(0xC0000102u, (uint64_t)(uintptr_t)&g_syscall_gs[0]);
        g_syscall_msr_ok = 1;
    }
}
