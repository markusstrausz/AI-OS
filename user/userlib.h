#ifndef AIOS_USERLIB_H
#define AIOS_USERLIB_H

#include <stdint.h>
#include <stddef.h>

static inline int64_t syscall3(uint64_t num, uint64_t a1, uint64_t a2, uint64_t a3)
{
    int64_t ret;
    __asm__ volatile("int $0x80"
                     : "=a"(ret)
                     : "a"(num), "D"(a1), "S"(a2), "d"(a3)
                     : "memory", "cc");
    return ret;
}

static inline void sys_write(const char *s, size_t len)
{
    (void)syscall3(1, 1, (uint64_t)(uintptr_t)s, (uint64_t)len);
}

static inline void sys_yield(void)
{
    (void)syscall3(2, 0, 0, 0);
}

static inline void sys_sleep(uint64_t ms)
{
    (void)syscall3(3, ms, 0, 0);
}

static inline uint64_t sys_getpid(void)
{
    return (uint64_t)syscall3(4, 0, 0, 0);
}

static inline uint64_t sys_uptime(void)
{
    return (uint64_t)syscall3(5, 0, 0, 0);
}

static inline void sys_exit(int code)
{
    (void)syscall3(60, (uint64_t)code, 0, 0);
    for (;;) {}
}

static inline void u_puts(const char *s)
{
    size_t n = 0;
    while (s[n]) ++n;
    if (n > 0) sys_write(s, n);
}

static inline void u_put_uint(uint64_t v)
{
    char buf[24];
    int n = 0;
    if (v == 0) {
        buf[n++] = '0';
    } else {
        char tmp[24];
        int k = 0;
        while (v > 0) {
            tmp[k++] = (char)('0' + (v % 10));
            v /= 10;
        }
        while (k > 0)
            buf[n++] = tmp[--k];
    }
    buf[n] = '\0';
    u_puts(buf);
}

#endif
