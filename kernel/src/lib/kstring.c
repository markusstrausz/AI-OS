#include "kstring.h"

void *kmemset(void *dest, int value, size_t count)
{
    uint8_t *p = (uint8_t *)dest;
    uint8_t v8 = (uint8_t)value;
    while (count > 0 && ((uintptr_t)p & 7u) != 0) {
        *p++ = v8;
        --count;
    }
    if (count >= 8) {
        uint64_t v64 = (uint64_t)v8 * 0x0101010101010101ULL;
        uint64_t *p64 = (uint64_t *)p;
        size_t q = count >> 3;
        while (q--) *p64++ = v64;
        p = (uint8_t *)p64;
        count &= 7u;
    }
    while (count--) *p++ = v8;
    return dest;
}

void *kmemcpy(void *dest, const void *src, size_t count)
{
    uint8_t *d = (uint8_t *)dest;
    const uint8_t *s = (const uint8_t *)src;
    if ((((uintptr_t)d ^ (uintptr_t)s) & 7u) == 0) {
        while (count > 0 && ((uintptr_t)d & 7u) != 0) {
            *d++ = *s++;
            --count;
        }
        uint64_t *d64 = (uint64_t *)d;
        const uint64_t *s64 = (const uint64_t *)s;
        size_t q = count >> 3;
        while (q--) *d64++ = *s64++;
        d = (uint8_t *)d64;
        s = (const uint8_t *)s64;
        count &= 7u;
    }
    while (count--) *d++ = *s++;
    return dest;
}

void *kmemmove(void *dest, const void *src, size_t count)
{
    uint8_t *d = (uint8_t *)dest;
    const uint8_t *s = (const uint8_t *)src;
    if (d == s || count == 0)
        return dest;
    if (d < s) {
        return kmemcpy(dest, src, count);
    } else {
        for (size_t i = count; i > 0; --i)
            d[i - 1] = s[i - 1];
    }
    return dest;
}

int kmemcmp(const void *a, const void *b, size_t count)
{
    const uint8_t *pa = (const uint8_t *)a;
    const uint8_t *pb = (const uint8_t *)b;
    for (size_t i = 0; i < count; ++i) {
        if (pa[i] != pb[i])
            return (int)pa[i] - (int)pb[i];
    }
    return 0;
}

size_t kstrlen(const char *str)
{
    size_t len = 0;
    if (!str)
        return 0;
    while (str[len] != '\0')
        ++len;
    return len;
}

int kstrcmp(const char *a, const char *b)
{
    while (*a && (*a == *b)) {
        ++a;
        ++b;
    }
    return (int)(unsigned char)*a - (int)(unsigned char)*b;
}

int kstrncmp(const char *a, const char *b, size_t n)
{
    for (size_t i = 0; i < n; ++i) {
        if (a[i] != b[i])
            return (int)(unsigned char)a[i] - (int)(unsigned char)b[i];
        if (a[i] == '\0')
            return 0;
    }
    return 0;
}

char *kstrncpy(char *dest, const char *src, size_t max_bytes)
{
    if (!dest || max_bytes == 0)
        return dest;
    size_t i = 0;
    if (src) {
        for (; i + 1 < max_bytes && src[i] != '\0'; ++i)
            dest[i] = src[i];
    }
    dest[i] = '\0';
    return dest;
}

void *memset(void *dest, int value, size_t count) { return kmemset(dest, value, count); }
void *memcpy(void *dest, const void *src, size_t count) { return kmemcpy(dest, src, count); }
void *memmove(void *dest, const void *src, size_t count) { return kmemmove(dest, src, count); }
int memcmp(const void *a, const void *b, size_t count) { return kmemcmp(a, b, count); }

static void emit_char(char *buf, size_t size, size_t *pos, char ch)
{
    if (*pos + 1 < size)
        buf[*pos] = ch;
    ++(*pos);
}

static void emit_str(char *buf, size_t size, size_t *pos, const char *s,
                     int min_width, int left_align, int max_prec)
{
    if (!s)
        s = "(null)";
    int len = 0;
    while (s[len] != '\0' && (max_prec < 0 || len < max_prec))
        len++;
    if (!left_align) {
        while (len < min_width) {
            emit_char(buf, size, pos, ' ');
            min_width--;
        }
    }
    for (int i = 0; i < len; i++)
        emit_char(buf, size, pos, s[i]);
    if (left_align) {
        while (len < min_width) {
            emit_char(buf, size, pos, ' ');
            min_width--;
        }
    }
}

static void emit_uint(char *buf, size_t size, size_t *pos, uint64_t value,
                      unsigned base, int uppercase, int min_width, char pad_char, int left_align)
{
    const char *digits = uppercase ? "0123456789ABCDEF" : "0123456789abcdef";
    char tmp[65];
    int n = 0;

    if (value == 0) {
        tmp[n++] = '0';
    } else {
        while (value > 0) {
            tmp[n++] = digits[value % base];
            value /= base;
        }
    }
    int count = n;
    if (!left_align) {
        while (count < min_width) {
            emit_char(buf, size, pos, pad_char);
            min_width--;
        }
    }
    while (n > 0)
        emit_char(buf, size, pos, tmp[--n]);
    if (left_align) {
        while (count < min_width) {
            emit_char(buf, size, pos, ' ');
            min_width--;
        }
    }
}

void kvsnprintf(char *buf, size_t size, const char *fmt, va_list args)
{
    size_t pos = 0;
    if (!buf || size == 0)
        return;

    while (*fmt) {
        if (*fmt != '%') {
            emit_char(buf, size, &pos, *fmt++);
            continue;
        }
        ++fmt;
        char pad = ' ';
        int left_align = 0;
        int width = 0;
        int prec = -1;
        int is_long = 0;

        while (*fmt == '-' || *fmt == '0') {
            if (*fmt == '-') left_align = 1;
            else if (*fmt == '0') pad = '0';
            ++fmt;
        }
        if (left_align) pad = ' ';

        while (*fmt >= '0' && *fmt <= '9') {
            width = width * 10 + (*fmt - '0');
            ++fmt;
        }
        if (*fmt == '.') {
            ++fmt;
            prec = 0;
            while (*fmt >= '0' && *fmt <= '9') {
                prec = prec * 10 + (*fmt - '0');
                ++fmt;
            }
        }
        while (*fmt == 'l') {
            is_long++;
            ++fmt;
        }
        switch (*fmt) {
        case '%':
            emit_char(buf, size, &pos, '%');
            break;
        case 'c':
            emit_char(buf, size, &pos, (char)va_arg(args, int));
            break;
        case 's':
            emit_str(buf, size, &pos, va_arg(args, const char *), width, left_align, prec);
            break;
        case 'd':
        case 'i': {
            int64_t val = is_long >= 2 ? va_arg(args, long long)
                        : is_long == 1 ? va_arg(args, long)
                                       : va_arg(args, int);
            if (val < 0) {
                emit_char(buf, size, &pos, '-');
                emit_uint(buf, size, &pos, (uint64_t)(-(val + 1)) + 1, 10, 0,
                          width > 0 ? width - 1 : 0, pad, left_align);
            } else {
                emit_uint(buf, size, &pos, (uint64_t)val, 10, 0, width, pad, left_align);
            }
            break;
        }
        case 'u': {
            uint64_t val = is_long >= 2 ? va_arg(args, unsigned long long)
                         : is_long == 1 ? va_arg(args, unsigned long)
                                        : va_arg(args, unsigned int);
            emit_uint(buf, size, &pos, val, 10, 0, width, pad, left_align);
            break;
        }
        case 'x':
        case 'X': {
            uint64_t val = is_long >= 2 ? va_arg(args, unsigned long long)
                         : is_long == 1 ? va_arg(args, unsigned long)
                                        : va_arg(args, unsigned int);
            emit_uint(buf, size, &pos, val, 16, (*fmt == 'X'), width, pad, left_align);
            break;
        }
        case 'p': {
            uint64_t val = (uint64_t)(uintptr_t)va_arg(args, void *);
            emit_str(buf, size, &pos, "0x", 0, 0, -1);
            emit_uint(buf, size, &pos, val, 16, 0, 16, '0', 0);
            break;
        }
        default:
            emit_char(buf, size, &pos, '%');
            if (*fmt)
                emit_char(buf, size, &pos, *fmt);
            break;
        }
        if (*fmt)
            ++fmt;
    }

    if (pos >= size)
        buf[size - 1] = '\0';
    else
        buf[pos] = '\0';
}

void ksnprintf(char *buf, size_t size, const char *fmt, ...)
{
    va_list args;
    va_start(args, fmt);
    kvsnprintf(buf, size, fmt, args);
    va_end(args);
}
