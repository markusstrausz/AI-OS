#include "dev/clip.h"
#include "lib/kstring.h"
#include "lib/sync.h"

static char     g_clip_buf[CLIP_MAX_BYTES];
static size_t   g_clip_len = 0;
static Spinlock g_clip_lock = {0};

int clip_set(const char *text, size_t len)
{
    uint64_t f = spinlock_acquire(&g_clip_lock);
    if (!text || len == 0) {
        g_clip_buf[0] = '\0';
        g_clip_len = 0;
        spinlock_release(&g_clip_lock, f);
        return 0;
    }
    if (len >= CLIP_MAX_BYTES)
        len = CLIP_MAX_BYTES - 1;
    kmemcpy(g_clip_buf, text, len);
    g_clip_buf[len] = '\0';
    g_clip_len = len;
    spinlock_release(&g_clip_lock, f);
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

size_t clip_len(void)
{
    uint64_t f = spinlock_acquire(&g_clip_lock);
    size_t n = g_clip_len;
    spinlock_release(&g_clip_lock, f);
    return n;
}

void clip_clear(void)
{
    uint64_t f = spinlock_acquire(&g_clip_lock);
    g_clip_buf[0] = '\0';
    g_clip_len = 0;
    spinlock_release(&g_clip_lock, f);
}
