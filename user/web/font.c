#include "web.h"

static double f_pow(double a, double b) { return pow(a, b); }
static double f_zero(double a) { (void)a; return 0; } /* acos/cos are only used by the unused SDF code */
#define STBTT_ifloor(x) ((int)floor(x))
#define STBTT_iceil(x)  ((int)ceil(x))
#define STBTT_sqrt(x)   sqrt(x)
#define STBTT_pow(x, y) f_pow(x, y)
#define STBTT_fmod(x, y) fmod(x, y)
#define STBTT_cos(x)    f_zero(x)
#define STBTT_acos(x)   f_zero(x)
#define STBTT_fabs(x)   fabs(x)
#define STBTT_malloc(x, u) ((void)(u), malloc(x))
#define STBTT_free(x, u)   ((void)(u), free(x))
#define STBTT_assert(x) ((void)0)
#define STBTT_strlen(x) strlen(x)
#define STBTT_memcpy memcpy
#define STBTT_memset memset
#define STBTT_STATIC
#define STB_TRUETYPE_IMPLEMENTATION
#pragma GCC diagnostic push
#pragma GCC diagnostic ignored "-Wunused-function"
#pragma GCC diagnostic ignored "-Wunused-parameter"
#pragma GCC diagnostic ignored "-Wsign-compare"
#include "third_party/stb_truetype.h"
#pragma GCC diagnostic pop

extern const uint8_t font_sans[], font_sansb[], font_sansi[], font_sansbi[];
extern const uint8_t font_serif[], font_serifb[], font_serifi[], font_serifbi[];
extern const uint8_t font_mono[], font_monob[], font_symbols[];

#define N_FONTS 11
#define SYMBOLS 10
#define N_WEB   48
#define N_ALL   (N_FONTS + N_WEB)
static stbtt_fontinfo g_font[N_ALL];
static uint8_t *g_data[N_ALL];               /* malloc'ed file of a web font */
static size_t g_size[N_ALL];
static float g_ascii[N_ALL][128];            /* advances in font units, < 0: no such character */
static int g_asc[N_ALL], g_desc[N_ALL];
static FontFace *g_faces;

typedef struct Cached { struct Cached *next; uint64_t key; Glyph g; } Cached;
#define CACHE_N 4096
static Cached *g_cache[CACHE_N];
static size_t g_cache_bytes;

static void cache_clear(void)
{
    for (int i = 0; i < CACHE_N; ++i) {
        for (Cached *c = g_cache[i]; c; ) { Cached *nx = c->next; free(c); c = nx; }
        g_cache[i] = 0;
    }
    g_cache_bytes = 0;
}

static stbtt_fontinfo *fnt(int f) /* selects the memory the parser may read */
{
    tt_lo = g_font[f].data ? g_font[f].data : g_data[f];
    tt_hi = tt_lo + g_size[f];
    return &g_font[f];
}

static int setup(int f, const uint8_t *src, size_t n)
{
    int gap;
    memset(&g_font[f], 0, sizeof(g_font[f]));
    g_size[f] = n;
    tt_lo = src;
    tt_hi = src + n;
    if (!stbtt_InitFont(&g_font[f], src, 0)) return -1;
    int upm = ttUSHORT((stbtt_uint8 *)(uintptr_t)src + g_font[f].head + 18);
    if (upm < 16 || upm > 16384) return -1;
    stbtt_GetFontVMetrics(&g_font[f], &g_asc[f], &g_desc[f], &gap);
    if (g_asc[f] <= 0 || g_asc[f] > 4 * upm || g_desc[f] > 0 || g_desc[f] < -4 * upm) { g_asc[f] = upm * 9 / 10; g_desc[f] = -upm / 4; }
    for (int c = 32; c < 127; ++c) {
        int adv, lsb, gid = stbtt_FindGlyphIndex(&g_font[f], c);
        stbtt_GetGlyphHMetrics(&g_font[f], gid, &adv, &lsb);
        g_ascii[f][c] = gid || f < N_FONTS ? (float)adv : -1;
    }
    return 0;
}

int font_init(void)
{
    const uint8_t *src[N_FONTS] = { font_sans, font_sansb, font_sansi, font_sansbi, font_serif, font_serifb,
                                    font_serifi, font_serifbi, font_mono, font_monob, font_symbols };
    for (int i = 0; i < N_FONTS; ++i) if (setup(i, src[i], 16u << 20) != 0) return -1; /* our own files */
    return 0;
}

int font_load(FontFace *f, const uint8_t *data, size_t n)
{
    size_t len = 0;
    f->state = 3;
    int slot = N_FONTS;
    while (slot < N_ALL && g_data[slot]) ++slot;
    if (slot == N_ALL) return 0;
    uint8_t *d = font_unpack(data, n, &len);
    if (!d) return 0;
    if (setup(slot, d, len) != 0) { free(d); return 0; }
    g_data[slot] = d;
    f->slot = slot;
    f->state = 2;
    return 1;
}

void font_use(FontFace *faces) { g_faces = faces; }

void font_drop(FontFace *faces)
{
    int any = 0;
    for (FontFace *f = faces; f; f = f->next)
        if (f->state == 2) { free(g_data[f->slot]); g_data[f->slot] = 0; f->state = 3; any = 1; }
    if (any) { cache_clear(); font_changed(); }
    if (g_faces == faces) g_faces = 0;
}

int font_face_for(const Style *st, FontFace *faces, FontFace **out, int cap)
{
    int n = 0, score[16];
    if (!st->face) return 0;
    if (cap > 16) cap = 16;
    for (FontFace *f = faces; f; f = f->next) {
        if (f->id != st->face || f->state == 3) continue;
        int w = st->weight, d = w < f->w0 ? f->w0 - w : w > f->w1 ? w - f->w1 : 0;
        int s = d * 2 + (f->italic != st->italic ? 1500 : 0) + ((w >= 600) != (f->w1 >= 600) ? 300 : 0), i = n < cap ? n++ : cap;
        if (i == cap) { if (s >= score[cap - 1]) continue; i = cap - 1; }
        while (i > 0 && score[i - 1] > s) { score[i] = score[i - 1]; out[i] = out[i - 1]; --i; }
        score[i] = s;
        out[i] = f;
    }
    /* Other weights are no replacement for missing characters, other parts of the same cut are */
    int k = 1;
    while (k < n && score[k] == score[0]) ++k;
    return n ? k : 0;
}

typedef struct { uint16_t face, weight; uint8_t italic, family, bold; int n; int slot[4]; uint8_t fake[4]; FontFace *faces; } Choice;

/* Fonts of a style in the order of preference; the last answer is kept */
static Choice g_choice;
static const Choice *choice(const Style *st)
{
#define c g_choice
    if (c.n && c.face == st->face && c.weight == st->weight && c.italic == st->italic && c.family == st->family && c.bold == st->bold && c.faces == g_faces) return &c;
    c = (Choice){ st->face, st->weight, st->italic, st->family, st->bold, 0, { 0, 0, 0, 0 }, { 0, 0, 0, 0 }, g_faces };
    if (st->face && g_faces) {
        FontFace *f[8];
        int k = font_face_for(st, g_faces, f, 8);
        for (int i = 0; i < k && c.n < 3; ++i) if (f[i]->state == 2) { c.fake[c.n] = st->weight >= 600 && f[i]->w1 < 600; c.slot[c.n++] = f[i]->slot; }
    }
    c.slot[c.n++] = st->family == 2 ? 8 + (st->bold ? 1 : 0) : (st->family == 1 ? 4 : 0) + (st->bold ? 1 : 0) + (st->italic ? 2 : 0);
    return &c;
#undef c
}
void font_changed(void) { g_choice.n = 0; }

static float scale_of(int f, float px) { return stbtt_ScaleForMappingEmToPixels(fnt(f), px); }

static int invisible(uint32_t c)
{
    return c < 32 || (c >= 0x200B && c <= 0x200F) || c == 0xAD || c == 0x2060 || c == 0xFEFF || (c >= 0xFE00 && c <= 0xFE0F);
}
static int is_private(uint32_t c) { return c >= 0xE000 && c <= 0xF8FF; } /* icon fonts */

/* Font that has the character: web fonts, the built-in one, sans, symbols. -1: show nothing */
static int pick(const Choice *c, uint32_t cp, int *gid, int *fake)
{
    if (cp == 0xA0 || cp == 0x202F || cp == 0x2009) cp = ' ';
    *fake = 0;
    for (int i = 0; i < c->n; ++i) {
        if (is_private(cp) && c->slot[i] < N_FONTS) return -1;
        *gid = stbtt_FindGlyphIndex(fnt(c->slot[i]), (int)cp);
        if (*gid) { *fake = c->fake[i]; return c->slot[i]; }
    }
    int f = c->slot[c->n - 1], alt = f >= 4 ? (f & 1) : f;
    *gid = stbtt_FindGlyphIndex(fnt(alt), (int)cp);
    if (*gid) return alt;
    *gid = stbtt_FindGlyphIndex(fnt(SYMBOLS), (int)cp);
    if (*gid) return SYMBOLS;
    *gid = stbtt_FindGlyphIndex(fnt(SYMBOLS), 0x25A1); /* hollow box: no glyph */
    return SYMBOLS;
}

float font_width(const Style *st, const char *s, int n)
{
    const Choice *c = choice(st);
    int f = c->slot[0];
    float k = scale_of(f, st->font_px), w = 0;
    const char *end = s + n;
    while (s < end) {
        uint8_t ch = (uint8_t)*s;
        if (ch < 32) { ++s; continue; }
        if (ch < 127 && g_ascii[f][ch] >= 0) { ++s; w += g_ascii[f][ch] * k + st->letter; continue; }
        uint32_t cp = utf8_next(&s, end);
        if (invisible(cp)) continue;
        int gid, adv, lsb, fake, ff = pick(c, cp, &gid, &fake);
        if (ff < 0) continue;
        stbtt_GetGlyphHMetrics(fnt(ff), gid, &adv, &lsb);
        w += (float)adv * scale_of(ff, st->font_px) + st->letter;
    }
    return w;
}

void font_metrics(const Style *st, float *asc, float *desc)
{
    int f = choice(st)->slot[0];
    float k = scale_of(f, st->font_px);
    *asc = (float)g_asc[f] * k;
    *desc = -(float)g_desc[f] * k;
}

typedef struct { int f, gid; float k, dx; } Emit;
static void emit(void *ctx, OutlineFn add, void *arg)
{
    const Emit *e = (const Emit *)ctx;
    float k = e->k, dx = e->dx;
    stbtt_vertex *v = 0;
    int n = stbtt_GetGlyphShape(fnt(e->f), e->gid, &v);
    for (int i = 0; i < n; ++i) {
        float p[6] = { (float)v[i].x * k + dx, -(float)v[i].y * k };
        if (v[i].type == STBTT_vcurve || v[i].type == STBTT_vcubic) {
            p[2] = p[0]; p[3] = p[1];
            p[0] = (float)v[i].cx * k + dx; p[1] = -(float)v[i].cy * k;
        }
        if (v[i].type == STBTT_vcubic) { p[4] = p[2]; p[5] = p[3]; p[2] = (float)v[i].cx1 * k + dx; p[3] = -(float)v[i].cy1 * k; }
        add(arg, v[i].type == STBTT_vmove ? 0 : v[i].type == STBTT_vline ? 1 : v[i].type == STBTT_vcurve ? 2 : 3, p);
    }
    stbtt_FreeShape(&g_font[e->f], v);
}

void font_outline(const Style *st, uint32_t cp, OutlineFn add, void *arg, float *adv)
{
    int gid, a, lsb, f, fake;
    *adv = 0;
    if (invisible(cp) || (f = pick(choice(st), cp, &gid, &fake)) < 0) return;
    Emit e = { f, gid, scale_of(f, st->font_px), 0 };
    stbtt_GetGlyphHMetrics(fnt(f), gid, &a, &lsb);
    *adv = (float)a * e.k + st->letter;
    emit(&e, add, arg);
}

const Glyph *font_glyph(const Style *st, uint32_t cp, float frac, float *adv)
{
    static const Glyph none;
    int gid, a, lsb, fake, f;
    if (invisible(cp) || (f = pick(choice(st), cp, &gid, &fake)) < 0) { *adv = 0; return &none; }
    float px = st->font_px;
    if (px > 400) px = 400;
    int q = (int)(px * 4.0f + 0.5f);               /* sizes in quarter pixels, x in quarter pixels */
    int phase = px < 40 ? (int)(frac * 4.0f) & 3 : 0;
    float k = scale_of(f, (float)q / 4.0f);
    stbtt_GetGlyphHMetrics(fnt(f), gid, &a, &lsb);
    *adv = (float)a * scale_of(f, st->font_px) + st->letter;

    uint64_t key = ((uint64_t)f << 40) | ((uint64_t)fake << 39) | ((uint64_t)phase << 36) | ((uint64_t)q << 20) | (uint64_t)gid;
    uint32_t slot = (uint32_t)((key * 0x9E3779B97F4A7C15ull) >> 52) % CACHE_N;
    for (Cached *c = g_cache[slot]; c; c = c->next) if (c->key == key) return &c->g;
    if (g_cache_bytes > (12u << 20)) cache_clear(); /* simple and rare: start over */

    int x0 = 0, y0 = 0, x1 = 0, y1 = 0, w = 0, h = 0;
    float shift = (float)phase / 4.0f;
    uint8_t *mask = 0;
    if (f >= N_FONTS) {                            /* web fonts: our own rasteriser copes with any outline */
        Emit e = { f, gid, k, shift };
        mask = outline_mask(emit, &e, &x0, &y0, &w, &h);
    } else {
        stbtt_GetGlyphBitmapBoxSubpixel(fnt(f), gid, k, k, shift, 0, &x0, &y0, &x1, &y1);
        w = x1 - x0;
        h = y1 - y0;
        if (w < 0 || h < 0 || w > 1024 || h > 1024) w = h = 0;
    }
    int ow = w && fake ? w + 1 : w;
    size_t bytes = sizeof(Cached) + (size_t)ow * (size_t)h;
    Cached *c = (Cached *)xmalloc(bytes);
    uint8_t *bm = (uint8_t *)(c + 1);
    if (w && h) {
        memset(bm, 0, (size_t)ow * (size_t)h);
        if (!mask) stbtt_MakeGlyphBitmapSubpixel(&g_font[f], bm, w, h, w, k, k, shift, 0, gid);
        else for (int j = 0; j < h; ++j) for (int i = 0; i < w; ++i) { /* missing bold cut: thicken by a pixel */
            uint8_t v = mask[(size_t)j * (size_t)w + (size_t)i], *o = bm + (size_t)j * (size_t)ow + i;
            if (v > o[0]) o[0] = v;
            if (fake) o[1] = v;
        }
    }
    free(mask);
    c->key = key;
    c->g = (Glyph){ ow, h, x0, y0, bm };
    c->next = g_cache[slot];
    g_cache[slot] = c;
    g_cache_bytes += bytes;
    return &c->g;
}
