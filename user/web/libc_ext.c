#include "libc_ext.h"

/* C library functions that only the bundled third-party code needs. Output goes to the terminal. */

int vfprintf(FILE *f, const char *fmt, va_list ap)
{
    char t[512];
    (void)f;
    int n = vsnprintf(t, sizeof(t), fmt, ap);
    printf("%s", t);
    return n;
}
int vprintf(const char *fmt, va_list ap) { return vfprintf(stdout, fmt, ap); }
int fprintf(FILE *f, const char *fmt, ...)
{
    va_list ap;
    va_start(ap, fmt);
    int n = vfprintf(f, fmt, ap);
    va_end(ap);
    return n;
}
int fputs(const char *s, FILE *f) { (void)f; printf("%s", s); return 0; }
int fputc(int c, FILE *f) { (void)f; printf("%c", c); return c; }
size_t fwrite(const void *p, size_t s, size_t n, FILE *f)
{
    (void)f;
    if (s && n) printf("%.*s", (int)(s * n), (const char *)p);
    return n;
}
int fflush(FILE *f) { (void)f; return 0; }

/* The clock is read once; the uptime counter supplies milliseconds from then on */
int gettimeofday(struct timeval *tv, void *tz)
{
    static int64_t base;
    static int ready;
    (void)tz;
    if (!ready) {
        int64_t t = sys_time();
        base = (t > 0 ? t : 1767225600) * 1000 - (int64_t)sys_uptime(); /* no clock: 2026-01-01 */
        ready = 1;
    }
    int64_t ms = base + (int64_t)sys_uptime();
    tv->tv_sec = ms / 1000;
    tv->tv_usec = ms % 1000 * 1000;
    return 0;
}

time_t time(time_t *t)
{
    struct timeval tv;
    gettimeofday(&tv, 0);
    if (t) *t = tv.tv_sec;
    return tv.tv_sec;
}

static void civil(int64_t days, int *y, int *m, int *d)
{
    days += 719468;
    int64_t era = (days >= 0 ? days : days - 146096) / 146097;
    int64_t doe = days - era * 146097, yoe = (doe - doe / 1460 + doe / 36524 - doe / 146096) / 365;
    int64_t doy = doe - (365 * yoe + yoe / 4 - yoe / 100), mp = (5 * doy + 2) / 153;
    *d = (int)(doy - (153 * mp + 2) / 5 + 1);
    *m = (int)(mp < 10 ? mp + 3 : mp - 9);
    *y = (int)(yoe + era * 400 + (*m <= 2));
}

/* Central European time: UTC+1, in summer (last Sunday of March to last Sunday of October, 01:00 UTC) UTC+2 */
struct tm *localtime_r(const time_t *tp, struct tm *o)
{
    int64_t t = *tp, day = (t >= 0 ? t : t - 86399) / 86400;
    int y, m, d, wd = (int)(((day % 7) + 11) % 7), summer = m = 0;
    civil(day, &y, &m, &d);
    if (m > 3 && m < 10) summer = 1;
    else if (m == 3 || m == 10) {
        int last = 31 - (wd + 31 - d) % 7; /* date of the last Sunday */
        int after = d > last || (d == last && t - day * 86400 >= 3600);
        summer = m == 3 ? after : !after;
    }
    memset(o, 0, sizeof(*o));
    o->tm_gmtoff = summer ? 7200 : 3600;
    o->tm_isdst = summer;
    t += o->tm_gmtoff;
    day = (t >= 0 ? t : t - 86399) / 86400;
    civil(day, &y, &m, &d);
    int s = (int)(t - day * 86400);
    o->tm_year = y - 1900;
    o->tm_mon = m - 1;
    o->tm_mday = d;
    o->tm_hour = s / 3600;
    o->tm_min = s / 60 % 60;
    o->tm_sec = s % 60;
    o->tm_wday = (int)(((day % 7) + 11) % 7);
    return o;
}

#ifndef HOST_BUILD
void abort(void)
{
    printf("[web] abort\n");
    sys_exit(134);
}

void *memchr(const void *s, int c, size_t n)
{
    const uint8_t *p = (const uint8_t *)s;
    for (; n; --n, ++p) if (*p == (uint8_t)c) return (void *)(uintptr_t)p;
    return 0;
}

size_t strcspn(const char *s, const char *reject)
{
    size_t n = 0;
    while (s[n] && !strchr(reject, s[n])) ++n;
    return n;
}

/* 128-bit division helper that the compiler calls */
unsigned __int128 __udivti3(unsigned __int128 a, unsigned __int128 b);
unsigned __int128 __udivti3(unsigned __int128 a, unsigned __int128 b)
{
    uint64_t ah = (uint64_t)(a >> 64), al = (uint64_t)a, bl = (uint64_t)b, qh, ql, r;
    if (!(uint64_t)(b >> 64)) {
        qh = ah / bl;
        r = ah % bl;
        __asm__("divq %4" : "=a"(ql), "=d"(r) : "0"(al), "1"(r), "r"(bl));
        return ((unsigned __int128)qh << 64) | ql;
    }
    unsigned __int128 rem = 0, q = 0;
    for (int i = 127; i >= 0; --i) {
        rem = (rem << 1) | ((a >> i) & 1u);
        q <<= 1;
        if (rem >= b) { rem -= b; q |= 1u; }
    }
    return q;
}
#endif
