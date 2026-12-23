#include "libc.h"
#include "font8x8.h"

extern int main(int argc, char **argv);

void _start(int argc, char **argv)
{
    int rc = main(argc, argv);
    sys_exit(rc);
}

static inline int64_t sc3(uint64_t num, uint64_t a1, uint64_t a2, uint64_t a3)
{
    int64_t ret;
    __asm__ volatile("syscall"
                     : "=a"(ret)
                     : "a"(num), "D"(a1), "S"(a2), "d"(a3)
                     : "rcx", "r11", "memory", "cc");
    return ret;
}

/* The kernel takes 4 KB at a time; callers expect everything to be written */
int64_t  sys_write(int fd, const void *buf, size_t len)
{
    size_t done = 0;
    do {
        int64_t k = sc3(1, (uint64_t)fd, (uint64_t)(uintptr_t)buf + done, len - done);
        if (k <= 0) return done ? (int64_t)done : k;
        done += (size_t)k;
    } while (done < len);
    return (int64_t)done;
}
void     sys_yield(void)                                { (void)sc3(2, 0, 0, 0); }
void     sys_sleep(uint64_t ms)                         { (void)sc3(3, ms, 0, 0); }
uint64_t sys_getpid(void)                               { return (uint64_t)sc3(4, 0, 0, 0); }
uint64_t sys_uptime(void)                               { return (uint64_t)sc3(5, 0, 0, 0); }
int      sys_open(const char *path, int flags)          { return (int)sc3(6, (uint64_t)(uintptr_t)path, (uint64_t)flags, 0); }
int64_t  sys_read(int fd, void *buf, size_t len)        { return sc3(7, (uint64_t)fd, (uint64_t)(uintptr_t)buf, len); }
int      sys_close(int fd)                              { return (int)sc3(8, (uint64_t)fd, 0, 0); }
int64_t  sys_lseek(int fd, int64_t off, int whence)     { return sc3(9, (uint64_t)fd, (uint64_t)off, (uint64_t)whence); }
int      sys_stat(const char *path, FileStat *st)       { return (int)sc3(10, (uint64_t)(uintptr_t)path, (uint64_t)(uintptr_t)st, 0); }
int      sys_readdir(const char *path, DirEntry *o, int m) { return (int)sc3(11, (uint64_t)(uintptr_t)path, (uint64_t)(uintptr_t)o, (uint64_t)m); }
int      sys_mkdir(const char *path)                    { return (int)sc3(12, (uint64_t)(uintptr_t)path, 0, 0); }
int      sys_unlink(const char *path)                   { return (int)sc3(13, (uint64_t)(uintptr_t)path, 0, 0); }
void    *sys_sbrk(int64_t inc)                          { return (void *)(uintptr_t)sc3(14, (uint64_t)inc, 0, 0); }
void     sys_audio_beep(uint32_t freq, uint32_t ms)     { (void)sc3(15, freq, ms, 0); }
int      sys_audio_pcm(const int16_t *s, uint32_t frames, uint32_t rate, uint32_t ch)
{
    uint64_t packed = ((uint64_t)(ch & 0xFu) << 20) | (uint64_t)(rate & 0xFFFFFu);
    return (int)sc3(18, (uint64_t)(uintptr_t)s, frames, packed);
}
int      sys_audio_busy(void)                           { return (int)sc3(19, 0, 0, 0); }
void     sys_audio_stop(void)                           { (void)sc3(19, 1, 0, 0); }
void     sys_audio_set_vol(uint32_t v)                  { (void)sc3(19, 2, v, 0); }
int      sys_audio_has_ac97(void)                       { return (int)sc3(19, 3, 0, 0); }
int      sys_clip_set(const char *t, size_t l)          { return (int)sc3(24, (uint64_t)(uintptr_t)t, l, 0); }
int      sys_clip_get(char *o, size_t cap)              { return (int)sc3(25, (uint64_t)(uintptr_t)o, cap, 0); }
int      sys_proc_alive(uint64_t pid)                   { return (int)sc3(17, pid, 0, 0); }
int      sys_waitpid(uint64_t pid, uint32_t timeout_ms)
{
    uint64_t t0 = sys_uptime();
    while (sys_proc_alive(pid) > 0) {
        if (timeout_ms > 0 && (sys_uptime() - t0) >= timeout_ms)
            return -1;
        sys_sleep(10);
    }
    return 0;
}
uint64_t sys_rand(void)                                 { return (uint64_t)sc3(16, 0, 0, 0); }
void     sys_exit(int code)                             { (void)sc3(60, (uint64_t)code, 0, 0); for (;;) {} }

int sys_net_dns(const char *host, uint32_t *ip_out)     { return (int)sc3(30, (uint64_t)(uintptr_t)host, (uint64_t)(uintptr_t)ip_out, 0); }
int sys_net_connect(uint32_t ip, uint16_t port)         { return (int)sc3(31, ip, port, 0); }
int sys_net_send(int sock, const void *buf, size_t len) { return (int)sc3(32, (uint64_t)sock, (uint64_t)(uintptr_t)buf, len); }
int sys_net_recv(int sock, void *buf, size_t cap)       { return (int)sc3(33, (uint64_t)sock, (uint64_t)(uintptr_t)buf, cap); }
void sys_net_close(int sock)                            { (void)sc3(34, (uint64_t)sock, 0, 0); }

typedef struct {
    uint64_t url_ptr;
    uint64_t out_ptr;
    uint64_t out_cap;
    uint64_t out_len_ptr;
} SysHttpReq;

int sys_net_http_get(const char *url, char *out, size_t cap, size_t *len_out)
{
    uint64_t l64 = 0;
    SysHttpReq r = { (uint64_t)(uintptr_t)url, (uint64_t)(uintptr_t)out, (uint64_t)cap, (uint64_t)(uintptr_t)&l64 };
    int rc = (int)sc3(35, (uint64_t)(uintptr_t)&r, 0, 0);
    if (len_out) *len_out = (size_t)l64;
    return rc;
}

int sys_stream_open(const char *host, int port, int use_tls)
{
    return (int)sc3(36, (uint64_t)(uintptr_t)host, (uint64_t)(uint16_t)port | (use_tls ? 0x10000u : 0u), 0);
}
int sys_stream_send(int id, const void *buf, size_t len) { return (int)sc3(37, (uint64_t)id, (uint64_t)(uintptr_t)buf, len); }
int sys_stream_recv(int id, void *buf, size_t cap, uint32_t timeout_ms)
{
    return (int)sc3(38, (uint64_t)id, (uint64_t)(uintptr_t)buf, (uint64_t)(uint32_t)cap | ((uint64_t)timeout_ms << 32));
}
void sys_stream_close(int id) { (void)sc3(39, (uint64_t)id, 0, 0); }
int64_t sys_time(void) { return sc3(41, 0, 0, 0); }
int sys_disk_ready(void) { return (int)sc3(42, 0, 0, 0); }
int sys_net_strerror(int code, char *out, size_t cap) { return (int)sc3(40, (uint64_t)(int64_t)code, (uint64_t)(uintptr_t)out, cap); }

/* --- Heap: one tag in front of every block, free blocks in 64 lists by size.
 * All operations take constant time except for the search in one size class. --- */
#define UHEAP_MAGIC 0x55484541u
#define UH_BINS 64

typedef struct UBlk {
    uint32_t magic;
    uint32_t free;
    uint32_t size;                  /* including this header; 0 marks the end of a region */
    uint32_t before;                /* size of the block in front, 0 = none */
} UBlk;
typedef struct UFree { UBlk b; struct UFree *next, *prev; } UFree;

static UFree *g_bins[UH_BINS];
static UBlk  *g_heap_end;           /* end marker of the newest region */
static size_t g_heap_total;

static UBlk *blk_next(UBlk *b) { return (UBlk *)((uint8_t *)b + b->size); }

static int bin_of(uint32_t size)
{
    if (size < 512) return (int)(size >> 4);                 /* 2..31: exact */
    int lg = 31 - __builtin_clz(size);
    int k = 32 + (lg - 9) * 2 + (int)((size >> (lg - 1)) & 1u);
    return k < UH_BINS ? k : UH_BINS - 1;
}

static void bin_add(UBlk *b)
{
    UFree *f = (UFree *)b;
    int k = bin_of(b->size);
    b->free = 1;
    f->prev = 0;
    f->next = g_bins[k];
    if (f->next) f->next->prev = f;
    g_bins[k] = f;
}

static void bin_del(UBlk *b)
{
    UFree *f = (UFree *)b;
    if (f->prev) f->prev->next = f->next; else g_bins[bin_of(b->size)] = f->next;
    if (f->next) f->next->prev = f->prev;
    b->free = 0;
}

/* Gives the part behind "want" bytes back; b must not be in a list */
static void blk_split(UBlk *b, uint32_t want)
{
    uint32_t rest = b->size - want;
    if (rest < 48) return;
    b->size = want;
    UBlk *r = blk_next(b);
    r->magic = UHEAP_MAGIC;
    r->size = rest;
    r->before = want;
    UBlk *n = blk_next(r);
    if (n->free) { bin_del(n); r->size += n->size; n = blk_next(r); }
    n->before = r->size;
    bin_add(r);
}

static int heap_grow(uint32_t need)
{
    size_t step = g_heap_total < (1u << 20) ? 16384 : g_heap_total < (16u << 20) ? 262144 : 1048576;
    size_t n = ((size_t)need + 2 * sizeof(UBlk) + 4095) & ~(size_t)4095;
    if (n < step) n = step;
    uint8_t *m = (uint8_t *)sys_sbrk((int64_t)n);
    if (m == (uint8_t *)(intptr_t)-1 || !m) {
        n = ((size_t)need + 2 * sizeof(UBlk) + 4095) & ~(size_t)4095;
        m = (uint8_t *)sys_sbrk((int64_t)n);
        if (m == (uint8_t *)(intptr_t)-1 || !m) return 0;
    }
    g_heap_total += n;
    UBlk *b;
    uint32_t before = 0;
    if (g_heap_end && (uint8_t *)(g_heap_end + 1) == m) {    /* continues the last region */
        b = g_heap_end;
        before = b->before;
        n += sizeof(UBlk);
    } else {
        size_t skip = (16u - ((uintptr_t)m & 15u)) & 15u;
        b = (UBlk *)(m + skip);
        n = (n - skip) & ~(size_t)15u;
    }
    b->magic = UHEAP_MAGIC;
    b->free = 0;
    b->size = (uint32_t)(n - sizeof(UBlk));
    b->before = before;
    g_heap_end = blk_next(b);
    *g_heap_end = (UBlk){ UHEAP_MAGIC, 0, 0, b->size };
    free(b + 1);                                             /* joins with a free block in front */
    return 1;
}

void *malloc(size_t size)
{
    if (size > 0x3FFFFFFFu) return 0;
    uint32_t want = ((uint32_t)size + (uint32_t)sizeof(UBlk) + 15u) & ~15u;
    if (want < 32) want = 32;
    for (int round = 0; round < 2; ++round) {
        for (int k = bin_of(want); k < UH_BINS; ++k)
            for (UFree *f = g_bins[k]; f; f = f->next)
                if (f->b.size >= want) {
                    bin_del(&f->b);
                    blk_split(&f->b, want);
                    return &f->b + 1;
                }
        if (!heap_grow(want)) return 0;
    }
    return 0;
}

void free(void *ptr)
{
    if (!ptr) return;
    UBlk *b = (UBlk *)ptr - 1;
    if (b->magic != UHEAP_MAGIC || b->free) return;
    UBlk *n = blk_next(b);
    if (n->free) { bin_del(n); n->magic = 0; b->size += n->size; }
    if (b->before) {
        UBlk *p = (UBlk *)((uint8_t *)b - b->before);
        if (p->free) { bin_del(p); p->size += b->size; b->magic = 0; b = p; }
    }
    blk_next(b)->before = b->size;
    bin_add(b);
}

size_t malloc_usable_size(void *ptr) { return ptr ? ((UBlk *)ptr - 1)->size - sizeof(UBlk) : 0; }

void *calloc(size_t count, size_t size)
{
    if (size && count > (size_t)-1 / size) return 0;
    void *p = malloc(count * size);
    if (p) memset(p, 0, count * size);
    return p;
}

void *realloc(void *ptr, size_t new_size)
{
    if (!ptr) return malloc(new_size);
    if (new_size == 0) { free(ptr); return 0; }
    UBlk *b = (UBlk *)ptr - 1;
    if (b->magic != UHEAP_MAGIC || new_size > 0x3FFFFFFFu) return 0;
    uint32_t want = ((uint32_t)new_size + (uint32_t)sizeof(UBlk) + 15u) & ~15u;
    if (want < 32) want = 32;
    if (b->size < want) {
        UBlk *n = blk_next(b);
        if (n->free && b->size + n->size >= want) {
            bin_del(n);
            n->magic = 0;
            b->size += n->size;
            blk_next(b)->before = b->size;
        }
    }
    if (b->size >= want) {
        blk_split(b, want);
        return ptr;
    }
    void *np = malloc(new_size);
    if (!np) return 0;
    memcpy(np, ptr, b->size - sizeof(UBlk));
    free(ptr);
    return np;
}

/* --- Memory & Strings --- */
void *memcpy(void *dst, const void *src, size_t n)
{
    void *d = dst;
    size_t q = n >> 3, r = n & 7u;
    __asm__ volatile("rep movsq" : "+D"(d), "+S"(src), "+c"(q) : : "memory");
    __asm__ volatile("rep movsb" : "+D"(d), "+S"(src), "+c"(r) : : "memory");
    return dst;
}

void *memmove(void *dst, const void *src, size_t n)
{
    uint8_t *d = (uint8_t *)dst;
    const uint8_t *s = (const uint8_t *)src;
    if (d <= s || d >= s + n) return memcpy(dst, src, n);  /* rep movs copies upwards */
    while (n >= 8) { uint64_t t; n -= 8; __builtin_memcpy(&t, s + n, 8); __builtin_memcpy(d + n, &t, 8); }
    while (n > 0) { --n; d[n] = s[n]; }
    return dst;
}

void *memset(void *dst, int c, size_t n)
{
    void *d = dst;
    size_t q = n >> 3, r = n & 7u;
    uint64_t v = (uint64_t)(uint8_t)c * 0x0101010101010101ULL;
    __asm__ volatile("rep stosq" : "+D"(d), "+c"(q) : "a"(v) : "memory");
    __asm__ volatile("rep stosb" : "+D"(d), "+c"(r) : "a"(v) : "memory");
    return dst;
}

int memcmp(const void *a, const void *b, size_t n)
{
    const uint8_t *pa = (const uint8_t *)a;
    const uint8_t *pb = (const uint8_t *)b;
    for (size_t i = 0; i < n; ++i) {
        if (pa[i] != pb[i]) return (int)pa[i] - (int)pb[i];
    }
    return 0;
}

size_t strlen(const char *s)
{
    size_t n = 0;
    while (s && s[n]) ++n;
    return n;
}

int strcmp(const char *a, const char *b)
{
    while (*a && *a == *b) { ++a; ++b; }
    return (int)(unsigned char)*a - (int)(unsigned char)*b;
}

int strncmp(const char *a, const char *b, size_t n)
{
    for (size_t i = 0; i < n; ++i) {
        if (a[i] != b[i] || !a[i]) return (int)(unsigned char)a[i] - (int)(unsigned char)b[i];
    }
    return 0;
}

char *strcpy(char *dst, const char *src)
{
    char *r = dst;
    while ((*dst++ = *src++) != '\0') {}
    return r;
}

char *strncpy(char *dst, const char *src, size_t n)
{
    size_t i = 0;
    for (; i < n && src[i]; ++i) dst[i] = src[i];
    for (; i < n; ++i) dst[i] = '\0';
    return dst;
}

char *strchr(const char *s, int c)
{
    while (*s) {
        if (*s == (char)c) return (char *)s;
        ++s;
    }
    return (c == 0) ? (char *)s : 0;
}

char *strrchr(const char *s, int c)
{
    const char *last = 0;
    while (*s) {
        if (*s == (char)c) last = s;
        ++s;
    }
    if (c == 0) return (char *)s;
    return (char *)last;
}

char *strstr(const char *hay, const char *needle)
{
    if (!*needle) return (char *)hay;
    size_t nlen = strlen(needle);
    for (; *hay; ++hay) {
        if (*hay == *needle && strncmp(hay, needle, nlen) == 0)
            return (char *)hay;
    }
    return 0;
}

char *strdup(const char *s)
{
    size_t n = strlen(s) + 1;
    char *p = (char *)malloc(n);
    if (p) memcpy(p, s, n);
    return p;
}

int atoi(const char *s)
{
    return (int)strtoll_simple(s, 0, 10);
}

int64_t strtoll_simple(const char *s, char **endptr, int base)
{
    while (*s == ' ' || *s == '\t') ++s;
    int neg = 0;
    if (*s == '-') { neg = 1; ++s; }
    else if (*s == '+') ++s;
    if (base == 0) {
        if (s[0] == '0' && (s[1] == 'x' || s[1] == 'X')) { base = 16; s += 2; }
        else if (s[0] == '0' && (s[1] == 'b' || s[1] == 'B')) { base = 2; s += 2; }
        else base = 10;
    }
    int64_t val = 0;
    while (*s) {
        int d = -1;
        if (*s >= '0' && *s <= '9') d = *s - '0';
        else if (*s >= 'a' && *s <= 'f') d = *s - 'a' + 10;
        else if (*s >= 'A' && *s <= 'F') d = *s - 'A' + 10;
        if (d < 0 || d >= base) break;
        val = val * base + d;
        ++s;
    }
    if (endptr) *endptr = (char *)s;
    return neg ? -val : val;
}

double strtod_simple(const char *s, char **endptr)
{
    while (*s == ' ' || *s == '\t') ++s;
    int neg = 0;
    if (*s == '-') { neg = 1; ++s; }
    else if (*s == '+') ++s;
    double val = 0.0;
    while (*s >= '0' && *s <= '9') {
        val = val * 10.0 + (*s - '0');
        ++s;
    }
    if (*s == '.') {
        ++s;
        double frac = 0.1;
        while (*s >= '0' && *s <= '9') {
            val += (*s - '0') * frac;
            frac *= 0.1;
            ++s;
        }
    }
    if (*s == 'e' || *s == 'E') {
        ++s;
        int eneg = 0;
        if (*s == '-') { eneg = 1; ++s; }
        else if (*s == '+') ++s;
        int exp = 0;
        while (*s >= '0' && *s <= '9') { exp = exp * 10 + (*s - '0'); ++s; }
        double p10 = 1.0;
        for (int i = 0; i < exp; ++i) p10 *= 10.0;
        if (eneg) val /= p10; else val *= p10;
    }
    if (endptr) *endptr = (char *)s;
    return neg ? -val : val;
}

/* --- Formatting & Stdio --- */
static void put_ch(char *buf, size_t cap, size_t *pos, char ch)
{
    if (*pos + 1 < cap) buf[*pos] = ch;
    (*pos)++;
}

static void put_uint_fmt(char *buf, size_t cap, size_t *pos, uint64_t v, int base, int upper, int width, char pad)
{
    char tmp[65];
    const char *digs = upper ? "0123456789ABCDEF" : "0123456789abcdef";
    int k = 0;
    if (v == 0) tmp[k++] = '0';
    else while (v > 0) { tmp[k++] = digs[v % (uint64_t)base]; v /= (uint64_t)base; }
    for (int i = k; i < width; ++i) put_ch(buf, cap, pos, pad);
    while (k > 0) put_ch(buf, cap, pos, tmp[--k]);
}

int vsnprintf(char *buf, size_t cap, const char *fmt, va_list ap)
{
    size_t pos = 0;
    if (!buf || cap == 0) return 0;
    for (const char *p = fmt; *p; ++p) {
        if (*p != '%') { put_ch(buf, cap, &pos, *p); continue; }
        ++p;
        char pad = ' ';
        int width = 0, is_long = 0, prec = -1, left = 0;
        while (*p == '-' || *p == '0' || *p == '+') { if (*p == '-') left = 1; else if (*p == '0') pad = '0'; ++p; }
        if (*p == '*') { width = va_arg(ap, int); ++p; if (width < 0) { left = 1; width = -width; } }
        while (*p >= '0' && *p <= '9') { width = width * 10 + (*p - '0'); ++p; }
        int min = width;
        if (left) { width = 0; pad = ' '; }
        if (*p == '.') {
            ++p; prec = 0;
            if (*p == '*') { prec = va_arg(ap, int); ++p; }
            while (*p >= '0' && *p <= '9') { prec = prec * 10 + (*p - '0'); ++p; }
        }
        while (*p == 'l' || *p == 'z' || *p == 'j' || *p == 't') { is_long++; ++p; }
        while (*p == 'h') ++p;
        char spec = *p;
        if (!spec) break;
        size_t start = pos;
        if (spec == 's') {
            const char *s = va_arg(ap, const char *);
            if (!s) s = "(null)";
            int slen = 0;
            while (s[slen] && (prec < 0 || slen < prec)) ++slen;
            for (int i = slen; i < width; ++i) put_ch(buf, cap, &pos, ' ');
            for (int i = 0; i < slen; ++i) put_ch(buf, cap, &pos, s[i]);
        } else if (spec == 'c') {
            put_ch(buf, cap, &pos, (char)va_arg(ap, int));
        } else if (spec == 'd' || spec == 'i') {
            int64_t v = is_long ? va_arg(ap, int64_t) : (int64_t)va_arg(ap, int);
            if (v < 0) { put_ch(buf, cap, &pos, '-'); v = -v; if (width > 0) --width; }
            put_uint_fmt(buf, cap, &pos, (uint64_t)v, 10, 0, width, pad);
        } else if (spec == 'u') {
            uint64_t v = is_long ? va_arg(ap, uint64_t) : (uint64_t)va_arg(ap, unsigned);
            put_uint_fmt(buf, cap, &pos, v, 10, 0, width, pad);
        } else if (spec == 'x' || spec == 'X' || spec == 'p') {
            uint64_t v = (spec == 'p' || is_long) ? va_arg(ap, uint64_t) : (uint64_t)va_arg(ap, unsigned);
            if (spec == 'p') { put_ch(buf, cap, &pos, '0'); put_ch(buf, cap, &pos, 'x'); }
            put_uint_fmt(buf, cap, &pos, v, 16, spec == 'X', width, pad);
        } else if (spec == 'f' || spec == 'g') {
            double d = va_arg(ap, double);
            if (d < 0) { put_ch(buf, cap, &pos, '-'); d = -d; }
            uint64_t ip = (uint64_t)d;
            double frac = d - (double)ip;
            put_uint_fmt(buf, cap, &pos, ip, 10, 0, 0, ' ');
            int pr = (prec >= 0) ? prec : 6;
            if (pr > 9) pr = 9;
            if (spec == 'g') {
                while (pr > 0) {
                    uint64_t mul = 1;
                    for (int k = 0; k < pr; ++k) mul *= 10;
                    uint64_t fv = (uint64_t)(frac * (double)mul + 0.5);
                    if (fv == 0) { pr = 0; break; }
                    if (fv % 10 != 0) break;
                    --pr;
                }
            }
            if (pr > 0) {
                put_ch(buf, cap, &pos, '.');
                uint64_t mul = 1;
                for (int k = 0; k < pr; ++k) mul *= 10;
                uint64_t fv = (uint64_t)(frac * (double)mul + 0.5);
                if (fv >= mul) fv = mul - 1;
                put_uint_fmt(buf, cap, &pos, fv, 10, 0, pr, '0');
            }
        } else if (spec == '%') {
            put_ch(buf, cap, &pos, '%');
        }
        if (left) while (pos - start < (size_t)min) put_ch(buf, cap, &pos, ' ');
    }
    buf[(pos < cap) ? pos : (cap - 1)] = '\0';
    return (int)pos;
}

int snprintf(char *buf, size_t cap, const char *fmt, ...)
{
    va_list ap;
    va_start(ap, fmt);
    int r = vsnprintf(buf, cap, fmt, ap);
    va_end(ap);
    return r;
}

int printf(const char *fmt, ...)
{
    char buf[1024];
    va_list ap;
    va_start(ap, fmt);
    int r = vsnprintf(buf, sizeof(buf), fmt, ap);
    va_end(ap);
    size_t n = strlen(buf);
    if (n > 0) sys_write(1, buf, n);
    return r;
}

int puts(const char *s)
{
    size_t n = strlen(s);
    if (n > 0) sys_write(1, s, n);
    sys_write(1, "\n", 1);
    return 0;
}

int putchar(int c)
{
    char ch = (char)c;
    sys_write(1, &ch, 1);
    return c;
}

int getchar(void)
{
    char ch = 0;
    for (;;) {
        int64_t r = sys_read(0, &ch, 1);
        if (r == 1) return (unsigned char)ch;
        if (r == 0) return -1; /* EOF */
        sys_sleep(15);
    }
}

char *fgets_stdin(char *buf, int cap)
{
    if (!buf || cap <= 1) return 0;
    int pos = 0;
    while (pos + 1 < cap) {
        int c = getchar();
        if (c < 0) {
            if (pos == 0) return 0;
            break;
        }
        buf[pos++] = (char)c;
        if (c == '\n') break;
    }
    buf[pos] = '\0';
    return buf;
}

/* --- Math --- */
double fabs(double x) { return x < 0.0 ? -x : x; }

double floor(double x)
{
    int64_t i = (int64_t)x;
    return (x < (double)i) ? (double)(i - 1) : (double)i;
}

double ceil(double x)
{
    int64_t i = (int64_t)x;
    return (x > (double)i) ? (double)(i + 1) : (double)i;
}

double fmod(double a, double b)
{
    if (b == 0.0) return 0.0;
    return a - floor(a / b) * b;
}

double sqrt(double x)
{
    if (x <= 0.0) return 0.0;
    double g = (x > 1.0) ? x * 0.5 : 1.0;
    for (int i = 0; i < 32; ++i) g = 0.5 * (g + x / g);
    return g;
}

double sin(double x)
{
    const double PI = 3.14159265358979323846;
    x = fmod(x + PI, 2.0 * PI) - PI;
    if (x > PI * 0.5) x = PI - x;
    if (x < -PI * 0.5) x = -PI - x;
    double x2 = x * x;
    double term = x, sum = x;
    for (int k = 1; k <= 9; ++k) {
        term = -term * x2 / ((2.0 * k) * (2.0 * k + 1.0));
        sum += term;
    }
    return sum;
}

double cos(double x)
{
    return sin(x + 1.5707963267948966);
}

double pow(double base, double exp)
{
    if (exp == 0.0) return 1.0;
    if (exp == floor(exp) && exp >= 0.0 && exp <= 1024.0) {
        double res = 1.0, b = base;
        int64_t e = (int64_t)exp;
        while (e > 0) {
            if (e & 1) res *= b;
            b *= b;
            e >>= 1;
        }
        return res;
    }
    if (base <= 0.0) return 0.0;
    /* exp(exp * ln(base)) via simple range-reduced series */
    double y = base;
    int k = 0;
    while (y > 2.0) { y *= 0.5; ++k; }
    while (y < 0.5) { y *= 2.0; --k; }
    double t = (y - 1.0) / (y + 1.0);
    double t2 = t * t, s = 0.0, tp = t;
    for (int n = 1; n <= 19; n += 2) { s += tp / n; tp *= t2; }
    double ln_b = 2.0 * s + k * 0.6931471805599453;
    double p = exp * ln_b;
    double res = 1.0, term = 1.0;
    for (int n = 1; n <= 24; ++n) { term *= p / n; res += term; }
    return res;
}

/* --- 2D Window Graphics API --- */
int uwin_open(UWindow *win, const char *title, int32_t w, int32_t h)
{
    if (!win) return -1;
    uint64_t packed = ((uint64_t)(uint32_t)w << 16) | (uint64_t)(uint32_t)h;
    uint64_t fb_va = 0;
    int handle = (int)sc3(20, (uint64_t)(uintptr_t)title, packed, (uint64_t)(uintptr_t)&fb_va);
    if (handle < 0 || !fb_va) return -1;
    win->handle = handle;
    win->w = w;
    win->h = h;
    win->fb = (uint32_t *)(uintptr_t)fb_va;
    return 0;
}

void uwin_clear(UWindow *win, uint32_t rgb)
{
    if (!win || !win->fb) return;
    int32_t n = win->w * win->h;
    for (int32_t i = 0; i < n; ++i) win->fb[i] = rgb;
}

void uwin_pixel(UWindow *win, int32_t x, int32_t y, uint32_t rgb)
{
    if (!win || !win->fb || x < 0 || y < 0 || x >= win->w || y >= win->h) return;
    win->fb[y * win->w + x] = rgb;
}

void uwin_rect(UWindow *win, int32_t x, int32_t y, int32_t w, int32_t h, uint32_t rgb)
{
    if (!win || !win->fb || w <= 0 || h <= 0) return;
    int32_t x0 = x < 0 ? 0 : x;
    int32_t y0 = y < 0 ? 0 : y;
    int32_t x1 = (x + w > win->w) ? win->w : (x + w);
    int32_t y1 = (y + h > win->h) ? win->h : (y + h);
    for (int32_t yy = y0; yy < y1; ++yy) {
        uint32_t *row = win->fb + yy * win->w;
        for (int32_t xx = x0; xx < x1; ++xx) row[xx] = rgb;
    }
}

void uwin_rect_outline(UWindow *win, int32_t x, int32_t y, int32_t w, int32_t h, uint32_t rgb)
{
    uwin_rect(win, x, y, w, 1, rgb);
    uwin_rect(win, x, y + h - 1, w, 1, rgb);
    uwin_rect(win, x, y, 1, h, rgb);
    uwin_rect(win, x + w - 1, y, 1, h, rgb);
}

void uwin_circle(UWindow *win, int32_t cx, int32_t cy, int32_t r, uint32_t rgb)
{
    for (int32_t dy = -r; dy <= r; ++dy) {
        for (int32_t dx = -r; dx <= r; ++dx) {
            if (dx * dx + dy * dy <= r * r)
                uwin_pixel(win, cx + dx, cy + dy, rgb);
        }
    }
}

void uwin_text(UWindow *win, int32_t x, int32_t y, uint32_t fg, uint32_t scale, const char *s)
{
    if (!win || !win->fb || !s) return;
    if (scale == 0) scale = 1;
    int32_t cx = x;
    while (*s) {
        const uint8_t *glyph = font8x8_glyph(font8x8_next(&s));
        for (int row = 0; row < 8; ++row) {
            uint8_t bits = glyph[row];
            for (int col = 0; col < 8; ++col) {
                if (bits & (0x80u >> col)) {
                    uwin_rect(win, cx + col * (int32_t)scale, y + row * (int32_t)scale,
                              (int32_t)scale, (int32_t)scale, fg);
                }
            }
        }
        cx += 8 * (int32_t)scale;
    }
}

void uwin_flush(UWindow *win)
{
    if (win) (void)sc3(21, (uint64_t)win->handle, 0, 0);
}

void uwin_resizable(UWindow *win, int32_t min_w, int32_t min_h)
{
    if (win && win->handle >= 0) (void)sc3(43, (uint64_t)win->handle, 0, ((uint64_t)(uint32_t)min_w << 16) | (uint32_t)min_h);
}

int uwin_all_keys = 0;

int uwin_poll(UWindow *win, WinEvent *ev)
{
    if (!win || !ev) return -1;
    int rc = (int)sc3(22, (uint64_t)win->handle, (uint64_t)(uintptr_t)ev, 0);
    if (rc == 1 && ev->type == EV_RESIZE) {
        uint64_t va = 0;
        if (ev->x == win->w && ev->y == win->h) return rc;
        if ((int)sc3(43, (uint64_t)win->handle, ((uint64_t)(uint32_t)ev->x << 16) | (uint32_t)ev->y, (uint64_t)(uintptr_t)&va) == 0 && va) {
            win->w = ev->x;
            win->h = ev->y;
            win->fb = (uint32_t *)(uintptr_t)va;
        }
        return rc;
    }
    if (rc == 1 && ev->type == EV_KEY && !uwin_all_keys && ev->key >= KEY_SHIFTED && ev->key < KEY_CTRLED + 8) {
        static const uint8_t order[8] = { KEY_UP, KEY_DOWN, KEY_LEFT, KEY_RIGHT, KEY_HOME, KEY_END, KEY_PGUP, KEY_PGDN };
        ev->key = order[(ev->key - KEY_SHIFTED) & 7u];
    }
    return rc;
}

void uwin_destroy(UWindow *win)
{
    if (win && win->handle >= 0) {
        (void)sc3(23, (uint64_t)win->handle, 0, 0);
        win->handle = -1;
        win->fb = 0;
    }
}
