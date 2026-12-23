#include "dev/clip.h"
#include "lib/kstring.h"
#include "lib/sync.h"
#include "mm/heap.h"

/* One clipboard for desktop, terminal and all programs. Plain text (UTF-8). */
static char    *g_clip_buf = 0;
static size_t   g_clip_len = 0;
static Spinlock g_clip_lock = {0};

/* Returns the length, or -1 if the text is too long or memory is short; then the
 * old content stays. Nothing is ever cut off silently. */
int clip_set(const char *text, size_t len)
{
    if (!text || len == 0) {
        clip_clear();
        return 0;
    }
    if (len >= CLIP_MAX_BYTES)
        return -1;
    char *nb = (char *)kmalloc(len + 1);
    if (!nb)
        return -1;
    kmemcpy(nb, text, len);
    nb[len] = '\0';
    uint64_t f = spinlock_acquire(&g_clip_lock);
    char *old = g_clip_buf;
    g_clip_buf = nb;
    g_clip_len = len;
    spinlock_release(&g_clip_lock, f);
    if (old) kfree(old);
    return (int)len;
}

int clip_get(char *out, size_t cap)
{
    if (!out || cap == 0)
        return 0;
    uint64_t f = spinlock_acquire(&g_clip_lock);
    size_t n = g_clip_len;
    if (n >= cap)
        n = cap - 1;
    if (n > 0)
        kmemcpy(out, g_clip_buf, n);
    out[n] = '\0';
    spinlock_release(&g_clip_lock, f);
    return (int)n;
}

char *clip_dup(size_t *len_out)
{
    size_t cap = clip_len() + 1;
    char *b = (char *)kmalloc(cap);
    int n = clip_get(b, cap);
    if (len_out) *len_out = (size_t)n;
    return b;
}

size_t clip_len(void)
{
    return g_clip_len;
}

void clip_clear(void)
{
    uint64_t f = spinlock_acquire(&g_clip_lock);
    char *old = g_clip_buf;
    g_clip_buf = 0;
    g_clip_len = 0;
    spinlock_release(&g_clip_lock, f);
    if (old) kfree(old);
}
