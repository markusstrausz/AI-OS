#include "web.h"

static void oom(void)
{
    printf("[web] Speicher erschoepft\n");
    sys_exit(3);
}

void *xmalloc(size_t n)
{
    void *p = malloc(n ? n : 1);
    if (!p) oom();
    return p;
}

void *ar_alloc(Arena *a, size_t n)
{
    n = (n + 15u) & ~(size_t)15u;
    if (!a->head || a->head->cap - a->head->used < n) {
        size_t cap = n > 65536 ? n : 65536;
        ArBlock *b = (ArBlock *)xmalloc(sizeof(ArBlock) + 16 + cap);
        b->used = 0;
        b->cap  = cap;
        if (n > 65536 && a->head) { /* keep filling the current block */
            b->next = a->head->next;
            a->head->next = b;
        } else {
            b->next = a->head;
            a->head = b;
        }
        a->total += cap;
        if (b != a->head) {
            b->used = n;
            void *p = (uint8_t *)(((uintptr_t)(b + 1) + 15u) & ~(uintptr_t)15u);
            memset(p, 0, n);
            return p;
        }
    }
    uint8_t *base = (uint8_t *)(((uintptr_t)(a->head + 1) + 15u) & ~(uintptr_t)15u);
    void *p = base + a->head->used;
    a->head->used += n;
    memset(p, 0, n);
    return p;
}

char *ar_strn(Arena *a, const char *s, size_t n)
{
    char *p = (char *)ar_alloc(a, n + 1);
    memcpy(p, s, n);
    return p;
}

char *ar_str(Arena *a, const char *s) { return ar_strn(a, s, strlen(s)); }

void ar_free(Arena *a)
{
    ArBlock *b = a->head;
    while (b) { ArBlock *n = b->next; free(b); b = n; }
    a->head = 0;
    a->total = 0;
}

void buf_add(Buf *b, const void *s, size_t n)
{
    if (b->len + n + 1 > b->cap) {
        size_t cap = b->cap ? b->cap : 256;
        while (cap < b->len + n + 1) cap *= 2;
        char *p = (char *)realloc(b->p, cap);
        if (!p) oom();
        b->p = p;
        b->cap = cap;
    }
    if (n) memcpy(b->p + b->len, s, n);
    b->len += n;
    b->p[b->len] = '\0';
}
void buf_str(Buf *b, const char *s) { buf_add(b, s, strlen(s)); }
void buf_ch(Buf *b, char c) { buf_add(b, &c, 1); }
void buf_free(Buf *b) { free(b->p); b->p = 0; b->len = b->cap = 0; }

void buf_utf8(Buf *b, uint32_t c)
{
    char o[4];
    int n = 0;
    if (c == 0 || c > 0x10FFFF || (c >= 0xD800 && c < 0xE000)) c = 0xFFFD;
    if (c < 0x80) o[n++] = (char)c;
    else if (c < 0x800) { o[n++] = (char)(0xC0 | (c >> 6)); o[n++] = (char)(0x80 | (c & 63)); }
    else if (c < 0x10000) {
        o[n++] = (char)(0xE0 | (c >> 12)); o[n++] = (char)(0x80 | ((c >> 6) & 63)); o[n++] = (char)(0x80 | (c & 63));
    } else {
        o[n++] = (char)(0xF0 | (c >> 18)); o[n++] = (char)(0x80 | ((c >> 12) & 63));
        o[n++] = (char)(0x80 | ((c >> 6) & 63)); o[n++] = (char)(0x80 | (c & 63));
    }
    buf_add(b, o, (size_t)n);
}

int lc(int c) { return (c >= 'A' && c <= 'Z') ? c + 32 : c; }
int is_ws(int c) { return c == ' ' || c == '\n' || c == '\t' || c == '\r' || c == '\f'; }
int is_digit(int c) { return c >= '0' && c <= '9'; }
int is_alnum(int c) { return is_digit(c) || (lc(c) >= 'a' && lc(c) <= 'z'); }

int ieqn(const char *a, const char *b, size_t n)
{
    for (size_t i = 0; i < n; ++i) {
        if (lc((unsigned char)a[i]) != lc((unsigned char)b[i])) return 0;
        if (!a[i]) return 1;
    }
    return 1;
}
int ieq(const char *a, const char *b)
{
    while (*a && lc((unsigned char)*a) == lc((unsigned char)*b)) { ++a; ++b; }
    return *a == '\0' && *b == '\0';
}
int istarts(const char *s, const char *prefix) { return ieqn(s, prefix, strlen(prefix)); }

const char *istr(const char *hay, const char *needle)
{
    size_t n = strlen(needle);
    for (; *hay; ++hay) if (ieqn(hay, needle, n)) return hay;
    return 0;
}

uint32_t hash_n(const char *s, size_t n)
{
    uint32_t h = 2166136261u;
    for (size_t i = 0; i < n; ++i) h = (h ^ (uint8_t)s[i]) * 16777619u;
    return h ? h : 1;
}
uint32_t hash_lc(const char *s, size_t n)
{
    uint32_t h = 2166136261u;
    for (size_t i = 0; i < n; ++i) h = (h ^ (uint8_t)lc((unsigned char)s[i])) * 16777619u;
    return h ? h : 1;
}

uint32_t utf8_next(const char **pp, const char *end)
{
    const uint8_t *p = (const uint8_t *)*pp, *e = (const uint8_t *)end;
    uint32_t c = *p++;
    int n = 0;
    if (c >= 0xF0 && c < 0xF5) { n = 3; c &= 7; }
    else if (c >= 0xE0) { n = c < 0xF0 ? 2 : 0; c = n ? (c & 15) : 0xFFFD; }
    else if (c >= 0xC2) { n = 1; c &= 31; }
    else if (c >= 0x80) c = 0xFFFD;
    while (n-- > 0) {
        if (p >= e || (*p & 0xC0) != 0x80) { c = 0xFFFD; break; }
        c = (c << 6) | (*p++ & 63);
    }
    *pp = (const char *)p;
    return c;
}

double num_parse(const char **pp)
{
    const char *p = *pp;
    double v = 0, sign = 1;
    int digits = 0;
    if (*p == '+' || *p == '-') { if (*p == '-') sign = -1; ++p; }
    while (is_digit(*p)) { if (v < 1e12) v = v * 10 + (*p - '0'); ++p; ++digits; }
    if (*p == '.' && is_digit(p[1])) {
        double f = 0.1;
        ++p;
        while (is_digit(*p)) { v += (*p++ - '0') * f; f *= 0.1; ++digits; }
    }
    if (!digits) return 0;
    if (lc(*p) == 'e' && (is_digit(p[1]) || ((p[1] == '-' || p[1] == '+') && is_digit(p[2])))) {
        int neg = (p[1] == '-'), e = 0;
        p += is_digit(p[1]) ? 1 : 2;
        while (is_digit(*p)) { if (e < 30) e = e * 10 + (*p - '0'); ++p; }
        while (e-- > 0) v = neg ? v / 10 : v * 10;
    }
    *pp = p;
    return v * sign;
}

float fmin2(float a, float b) { return a < b ? a : b; }
float fmax2(float a, float b) { return a > b ? a : b; }

void sort_ptrs(void **v, int n, int (*cmp)(const void *, const void *))
{
    if (n < 2) return;
    if (n <= 12) {
        for (int i = 1; i < n; ++i) {
            void *x = v[i];
            int j = i;
            while (j > 0 && cmp(v[j - 1], x) > 0) { v[j] = v[j - 1]; --j; }
            v[j] = x;
        }
        return;
    }
    int m = n / 2;
    sort_ptrs(v, m, cmp);
    sort_ptrs(v + m, n - m, cmp);
    void **t = (void **)xmalloc((size_t)m * sizeof(void *));
    memcpy(t, v, (size_t)m * sizeof(void *));
    int i = 0, j = m, k = 0;
    while (i < m && j < n) v[k++] = (cmp(v[j], t[i]) < 0) ? v[j++] : t[i++];
    while (i < m) v[k++] = t[i++];
    free(t);
}
