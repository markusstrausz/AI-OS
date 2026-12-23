#include "web.h"

#define STBI_ONLY_JPEG
#define STBI_ONLY_PNG
#define STBI_ONLY_GIF
#define STBI_ONLY_BMP
#define STBI_NO_STDIO
#define STBI_NO_LINEAR
#define STBI_NO_HDR
#define STBI_NO_THREAD_LOCALS
#define STBI_MAX_DIMENSIONS 16384
#define STBI_ASSERT(x) ((void)0)
#define STB_IMAGE_IMPLEMENTATION
#pragma GCC diagnostic push
#pragma GCC diagnostic ignored "-Wunused-function"
#pragma GCC diagnostic ignored "-Wunused-parameter"
#pragma GCC diagnostic ignored "-Wsign-compare"
#include "third_party/stb_image.h"
#pragma GCC diagnostic pop

#define SIMPLEWEBP_DISABLE_STDIO
#define SIMPLEWEBP_IMPLEMENTATION
#pragma GCC diagnostic push
#pragma GCC diagnostic ignored "-Wunused-function"
#pragma GCC diagnostic ignored "-Wunused-parameter"
#pragma GCC diagnostic ignored "-Wsign-compare"
#pragma GCC diagnostic ignored "-Wextra"
#include "third_party/simplewebp.h"
#pragma GCC diagnostic pop

#define MAX_PIXELS  (24 * 1000 * 1000)
#define KEEP_PIXELS (1200 * 1200)

/* gzip member -> malloc'ed data; used by net.c */
char *gunzip(const char *s, size_t n, size_t *out_n)
{
    const uint8_t *p = (const uint8_t *)s;
    size_t i = 10;
    if (n < 18 || p[0] != 0x1F || p[1] != 0x8B || p[2] != 8) return 0;
    int fl = p[3];
    if (fl & 4) i += 2u + p[10] + ((size_t)p[11] << 8);
    if (fl & 8)  { while (i < n && p[i]) ++i; ++i; }
    if (fl & 16) { while (i < n && p[i]) ++i; ++i; }
    if (fl & 2) i += 2;
    if (i + 8 >= n) return 0;
    size_t guess = p[n - 4] | ((size_t)p[n - 3] << 8) | ((size_t)p[n - 2] << 16) | ((size_t)p[n - 1] << 24);
    if (guess < 1024) guess = 1024;
    if (guess > 32u << 20) return 0;
    int len = 0;
    char *r = stbi_zlib_decode_malloc_guesssize_headerflag(s + i, (int)(n - i), (int)guess + 1, &len, 0);
    if (!r) return 0;
    char *z = (char *)realloc(r, (size_t)len + 1);
    if (!z) { free(r); return 0; }
    z[len] = '\0';
    *out_n = (size_t)len;
    return z;
}

/* Box filter; averages with premultiplied alpha */
static uint32_t *shrink(const uint32_t *src, int sw, int sh, int dw, int dh)
{
    uint32_t *dst = (uint32_t *)malloc((size_t)dw * (size_t)dh * 4u);
    if (!dst) return 0;
    for (int y = 0; y < dh; ++y) {
        int y0 = (int)((int64_t)y * sh / dh), y1 = (int)((int64_t)(y + 1) * sh / dh);
        if (y1 <= y0) y1 = y0 + 1;
        for (int x = 0; x < dw; ++x) {
            int x0 = (int)((int64_t)x * sw / dw), x1 = (int)((int64_t)(x + 1) * sw / dw);
            if (x1 <= x0) x1 = x0 + 1;
            uint64_t a = 0, r = 0, g = 0, b = 0;
            uint32_t n = (uint32_t)((x1 - x0) * (y1 - y0));
            for (int j = y0; j < y1; ++j)
                for (int i = x0; i < x1; ++i) {
                    uint32_t c = src[(size_t)j * (size_t)sw + (size_t)i], ca = c >> 24;
                    a += ca;
                    r += ((c >> 16) & 255u) * ca;
                    g += ((c >> 8) & 255u) * ca;
                    b += (c & 255u) * ca;
                }
            uint32_t o = 0;
            if (a) o = ((uint32_t)(a / n) << 24) | ((uint32_t)(r / a) << 16) | ((uint32_t)(g / a) << 8) | (uint32_t)(b / a);
            dst[(size_t)y * (size_t)dw + (size_t)x] = o;
        }
    }
    return dst;
}

static uint32_t mix(uint32_t p, uint32_t q, int f) /* f: 0..256 */
{
    uint32_t rb = (((p & 0xFF00FFu) * (uint32_t)(256 - f) + (q & 0xFF00FFu) * (uint32_t)f) >> 8) & 0xFF00FFu;
    uint32_t ag = (((p >> 8) & 0xFF00FFu) * (uint32_t)(256 - f) + ((q >> 8) & 0xFF00FFu) * (uint32_t)f) & 0xFF00FF00u;
    return rb | ag;
}

static uint32_t *enlarge(const uint32_t *src, int sw, int sh, int dw, int dh)
{
    uint32_t *dst = (uint32_t *)malloc((size_t)dw * (size_t)dh * 4u);
    if (!dst) return 0;
    for (int y = 0; y < dh; ++y) {
        int64_t fy = ((int64_t)(2 * y + 1) * sh * 128) / dh - 128;
        if (fy < 0) fy = 0;
        int y0 = (int)(fy >> 8), y1 = y0 + 1 < sh ? y0 + 1 : y0;
        for (int x = 0; x < dw; ++x) {
            int64_t fx = ((int64_t)(2 * x + 1) * sw * 128) / dw - 128;
            if (fx < 0) fx = 0;
            int x0 = (int)(fx >> 8), x1 = x0 + 1 < sw ? x0 + 1 : x0;
            const uint32_t *a = src + (size_t)y0 * (size_t)sw, *b = src + (size_t)y1 * (size_t)sw;
            dst[(size_t)y * (size_t)dw + (size_t)x] =
                mix(mix(a[x0], a[x1], (int)(fx & 255)), mix(b[x0], b[x1], (int)(fx & 255)), (int)(fy & 255));
        }
    }
    return dst;
}

/* An animation becomes a still picture of its first frame */
static uint8_t *webp_first_frame(const uint8_t *d, size_t n, size_t *out_n)
{
    for (size_t i = 12; i + 8 <= n; ) {
        size_t l = d[i + 4] | ((size_t)d[i + 5] << 8) | ((size_t)d[i + 6] << 16) | ((size_t)d[i + 7] << 24);
        if (l > n - i - 8) l = n - i - 8;
        if (!memcmp(d + i, "ANMF", 4) && l > 24) {
            const uint8_t *f = d + i + 8;
            size_t body = l - 16, tot = 30 + body;
            uint8_t *o = (uint8_t *)xmalloc(tot + 8);
            memcpy(o, "RIFF\0\0\0\0WEBPVP8X\12\0\0\0\0\0\0\0", 24);
            for (int k = 0; k < 4; ++k) o[4 + k] = (uint8_t)((tot - 8) >> (8 * k));
            if (!memcmp(f + 16, "ALPH", 4)) o[20] = 16;
            memcpy(o + 24, f + 6, 6);          /* frame width and height, minus one */
            memcpy(o + 30, f + 16, body);
            *out_n = tot;
            return o;
        }
        i += 8 + l + (l & 1);
    }
    return 0;
}

/* The decoder forgets some blocks when a file is damaged: keep a list and free the rest afterwards */
typedef struct Block { struct Block *next, *prev; } Block;
static void *webp_alloc(void *list, size_t n)
{
    Block *b = (Block *)malloc(sizeof(Block) + n), *h = (Block *)list;
    if (!b) return 0;
    b->next = h->next;
    b->prev = h;
    if (h->next) h->next->prev = b;
    h->next = b;
    return b + 1;
}
static void webp_free(void *list, void *p)
{
    (void)list;
    if (!p) return;
    Block *b = (Block *)p - 1;
    b->prev->next = b->next;
    if (b->next) b->next->prev = b->prev;
    free(b);
}

static uint8_t *webp_load(const uint8_t *d, size_t n, int *w, int *h)
{
    uint8_t *anim = webp_first_frame(d, n, &n), *px = 0;
    simplewebp *s = 0;
    Block all = { 0, 0 };
    simplewebp_allocator mem = { webp_alloc, webp_free, &all };
    size_t sw = 0, sh = 0;
    if (simplewebp_load_from_memory((void *)(uintptr_t)(anim ? anim : d), n, &mem, &s) == SIMPLEWEBP_NO_ERROR) {
        simplewebp_get_dimensions(s, &sw, &sh);
        if (sw && sh && sw <= 16384 && sh <= 16384 && (uint64_t)sw * sh <= MAX_PIXELS && (px = (uint8_t *)malloc(sw * sh * 4)) != 0) {
            memset(px, 0, sw * sh * 4);
            if (simplewebp_decode(s, px, 0) != SIMPLEWEBP_NO_ERROR) { free(px); px = 0; }
        }
        simplewebp_unload(s);
    }
    while (all.next) webp_free(&all, all.next + 1);
    free(anim);
    *w = (int)sw;
    *h = (int)sh;
    return px;
}

static int looks_like_svg(const char *s, size_t n)
{
    size_t i = 0;
    if (n >= 3 && !memcmp(s, "\xEF\xBB\xBF", 3)) i = 3;
    while (i < n && is_ws(s[i])) ++i;
    if (i >= n || s[i] != '<') return 0;
    for (size_t end = n < i + 4096 ? n : i + 4096; i + 4 < end; ++i) if (s[i] == '<' && ieqn(s + i + 1, "svg", 3)) return 1;
    return 0;
}

int img_decode(Image *im, const void *data, size_t n)
{
    int w = 0, h = 0, comp = 0;
    uint8_t *px;
    im->state = 2;
    if (looks_like_svg((const char *)data, n)) return svg_load(im, (const char *)data, n);
    if (n > 30 && !memcmp(data, "RIFF", 4) && !memcmp((const char *)data + 8, "WEBP", 4)) {
        px = webp_load((const uint8_t *)data, n, &w, &h);
        goto have;
    }
    if (n > 0x7FFFFFFF || !stbi_info_from_memory((const stbi_uc *)data, (int)n, &w, &h, &comp)) return 0;
    if (w <= 0 || h <= 0 || (int64_t)w * h > MAX_PIXELS) return 0;
    px = stbi_load_from_memory((const stbi_uc *)data, (int)n, &w, &h, &comp, 4);
have:
    if (!px) return 0;
    uint32_t *out = (uint32_t *)px;
    for (size_t i = 0, cnt = (size_t)w * (size_t)h; i < cnt; ++i) {
        const uint8_t *q = px + i * 4;
        out[i] = ((uint32_t)q[3] << 24) | ((uint32_t)q[0] << 16) | ((uint32_t)q[1] << 8) | q[2];
    }
    im->w = im->pw = w;
    im->h = im->ph = h;
    if ((int64_t)w * h > KEEP_PIXELS) { /* store large photos reduced */
        int k = 2;
        while ((int64_t)(w / k) * (h / k) > KEEP_PIXELS) ++k;
        int dw = w / k > 0 ? w / k : 1, dh = h / k > 0 ? h / k : 1;
        uint32_t *s = shrink(out, w, h, dw, dh);
        if (s) { free(out); out = s; im->pw = dw; im->ph = dh; }
    }
    im->px = out;
    im->state = 1;
    return 1;
}

uint32_t *img_shrink(const uint32_t *src, int sw, int sh, int dw, int dh) { return shrink(src, sw, sh, dw, dh); }

const uint32_t *img_scaled(Image *im, int w, int h)
{
    if (im->state != 1 || w <= 0 || h <= 0 || (int64_t)w * h > 4000 * 4000) return 0;
    if (!im->svg && w == im->pw && h == im->ph) return im->px;
    if (im->spx && im->sw == w && im->sh == h) return im->spx;
    free(im->spx);
    im->spx = im->svg ? svg_render(im, w, h) : (w <= im->pw && h <= im->ph) ? shrink(im->px, im->pw, im->ph, w, h)
                                           : enlarge(im->px, im->pw, im->ph, w, h);
    im->sw = w;
    im->sh = h;
    return im->spx;
}

void img_free(Image *im)
{
    free(im->px);
    free(im->spx);
    svg_free(im);
    im->px = im->spx = 0;
    im->state = 2;
}
