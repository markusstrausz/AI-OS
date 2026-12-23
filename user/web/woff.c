#include "web.h"
#include "third_party/brotli/include/brotli/decode.h"

/* Unpacks web fonts (WOFF, WOFF2) into plain TrueType/OpenType files. The input
 * comes from the network: every read is checked, a damaged font is refused. */

char *stbi_zlib_decode_malloc_guesssize_headerflag(const char *buffer, int len, int initial_size, int *outlen, int parse_header);

#define MAX_FONT (12u << 20)
#define MAX_TABLES 64

typedef struct { const uint8_t *p, *e; int bad; } Rd;

static uint32_t rd(Rd *r, int n)
{
    uint32_t v = 0;
    if (r->e - r->p < n) { r->bad = 1; r->p = r->e; return 0; }
    while (n-- > 0) v = (v << 8) | *r->p++;
    return v;
}
static Rd part(Rd *r, uint32_t n) /* cuts off the next n bytes */
{
    Rd o = { r->p, r->p, 0 };
    if ((size_t)(r->e - r->p) < n) { r->bad = 1; return o; }
    o.e = r->p += n;
    return o;
}
static uint32_t rd128(Rd *r)
{
    uint32_t v = 0;
    for (int i = 0; i < 5; ++i) {
        uint32_t b = rd(r, 1);
        if (v & 0xFE000000u) r->bad = 1;
        v = (v << 7) | (b & 127u);
        if (!(b & 128u)) return v;
    }
    r->bad = 1;
    return 0;
}
static uint32_t rd255(Rd *r)
{
    uint32_t c = rd(r, 1);
    return c == 253 ? rd(r, 2) : c == 255 ? rd(r, 1) + 253 : c == 254 ? rd(r, 1) + 506 : c;
}
static void w16(Buf *b, uint32_t v) { char t[2] = { (char)(v >> 8), (char)v }; buf_add(b, t, 2); }
static void w32(Buf *b, uint32_t v) { w16(b, v >> 16); w16(b, v & 0xFFFFu); }

typedef struct { uint32_t tag; const uint8_t *p; uint32_t len, raw; int transformed; char *own; } Tab;

static int wanted(uint32_t t)
{
    static const char list[] = "cmapheadhheahmtxmaxpglyflocaCFF ";
    for (int i = 0; i < 8; ++i) if (t == (((uint32_t)list[i * 4] << 24) | ((uint32_t)list[i * 4 + 1] << 16) | ((uint32_t)list[i * 4 + 2] << 8) | (uint32_t)list[i * 4 + 3])) return 1;
    return 0;
}
#define TAG(a, b, c, d) (((uint32_t)(a) << 24) | ((uint32_t)(b) << 16) | ((uint32_t)(c) << 8) | (uint32_t)(d))

static Tab *find(Tab *t, int n, uint32_t tag) { for (int i = 0; i < n; ++i) if (t[i].tag == tag) return &t[i]; return 0; }

static uint8_t *assemble(uint32_t flavor, Tab *t, int n, size_t *out_n)
{
    Buf b = {0};
    int cnt = 0;
    uint32_t off;
    for (int i = 0; i < n; ++i) if (wanted(t[i].tag)) ++cnt;
    w32(&b, flavor);
    w16(&b, (uint32_t)cnt);
    w16(&b, 0); w16(&b, 0); w16(&b, 0);
    off = 12 + 16 * (uint32_t)cnt;
    for (int i = 0; i < n; ++i) {
        if (!wanted(t[i].tag)) continue;
        w32(&b, t[i].tag); w32(&b, 0); w32(&b, off); w32(&b, t[i].len);
        off += (t[i].len + 3) & ~3u;
    }
    for (int i = 0; i < n; ++i) {
        if (!wanted(t[i].tag)) continue;
        buf_add(&b, t[i].p, t[i].len);
        while (b.len & 3) buf_ch(&b, 0);
    }
    *out_n = b.len;
    return (uint8_t *)b.p;
}

static uint8_t *woff1(const uint8_t *d, size_t n, size_t *out_n)
{
    Rd r = { d + 4, d + n, 0 };
    Tab t[MAX_TABLES];
    uint32_t flavor = rd(&r, 4), sum = 0;
    (void)rd(&r, 4);
    int cnt = (int)rd(&r, 2);
    r.p = d + 44;
    if (n < 44 || cnt > MAX_TABLES) return 0;
    memset(t, 0, sizeof(t));
    int ok = 1;
    for (int i = 0; i < cnt && ok; ++i) {
        uint32_t tag = rd(&r, 4), off = rd(&r, 4), cl = rd(&r, 4), ol = rd(&r, 4);
        (void)rd(&r, 4);
        t[i].tag = tag;
        if (r.bad || off > n || cl > n - off || ol > MAX_FONT || cl > ol) { ok = 0; break; }
        if (!wanted(tag)) continue;
        t[i].len = ol;
        t[i].p = d + off;
        if ((sum += ol) > MAX_FONT) { ok = 0; break; }
        if (cl < ol) {
            int got = 0;
            t[i].own = stbi_zlib_decode_malloc_guesssize_headerflag((const char *)d + off, (int)cl, (int)ol + 1, &got, 1);
            t[i].p = (const uint8_t *)t[i].own;
            if (!t[i].own || (uint32_t)got < ol) ok = 0;
        }
    }
    uint8_t *o = ok ? assemble(flavor, t, cnt, out_n) : 0;
    for (int i = 0; i < cnt; ++i) free(t[i].own);
    return o;
}

/* Rebuilds glyf and loca from the split streams of WOFF2 */
static int rebuild_glyf(const Tab *src, Buf *glyf, Buf *loca)
{
    Rd r = { src->p, src->p + src->len, 0 };
    (void)rd(&r, 4);
    uint32_t n = rd(&r, 2), size[7];
    (void)rd(&r, 2);
    for (int i = 0; i < 7; ++i) size[i] = rd(&r, 4);
    Rd cont = part(&r, size[0]), pts = part(&r, size[1]), flg = part(&r, size[2]), gl = part(&r, size[3]), comp = part(&r, size[4]), bb = part(&r, size[5]);
    Rd bits = part(&bb, ((n + 31) >> 5) << 2);
    if (r.bad || bb.bad) return 0;
    Buf flags = {0}, xs = {0}, ys = {0};
    int ok = 1;
    for (uint32_t g = 0; g < n && ok; ++g) {
        w32(loca, (uint32_t)glyf->len);
        uint32_t nc = rd(&cont, 2);
        int boxed = (bits.p[g >> 3] >> (7 - (g & 7))) & 1;
        if (nc == 0) continue;
        if (nc == 0xFFFF) {
            const uint8_t *start = comp.p;
            uint32_t f, instr = 0;
            do {
                f = rd(&comp, 2);
                (void)rd(&comp, 2);
                (void)part(&comp, (f & 1) ? 4 : 2);
                (void)part(&comp, (f & 8) ? 2 : (f & 0x40) ? 4 : (f & 0x80) ? 8 : 0);
                if (f & 0x100) instr = 1;
            } while ((f & 0x20) && !comp.bad);
            if (instr) (void)rd255(&gl); /* instructions are not used: leave them out */
            if (comp.bad || !boxed) { ok = 0; break; }
            w16(glyf, nc);
            Rd box = part(&bb, 8);
            buf_add(glyf, box.p, (size_t)(box.e - box.p));
            size_t at = glyf->len;
            buf_add(glyf, start, (size_t)(comp.p - start));
            for (size_t i = at; instr && i + 4 <= glyf->len; ) { /* clear WE_HAVE_INSTRUCTIONS */
                uint32_t k = ((uint32_t)(uint8_t)glyf->p[i] << 8) | (uint8_t)glyf->p[i + 1];
                glyf->p[i] = (char)(glyf->p[i] & ~1);
                i += 4u + ((k & 1) ? 4u : 2u) + ((k & 8) ? 2u : (k & 0x40) ? 4u : (k & 0x80) ? 8u : 0u);
                if (!(k & 0x20)) break;
            }
        } else {
            uint32_t total = 0;
            int x = 0, y = 0, x0 = 32767, y0 = 32767, x1 = -32768, y1 = -32768;
            flags.len = xs.len = ys.len = 0;
            w16(glyf, nc);
            size_t box_at = glyf->len;
            w32(glyf, 0); w32(glyf, 0);
            for (uint32_t c = 0; c < nc && !pts.bad; ++c) { total += rd255(&pts); if (total > 65535 || !total) { ok = 0; break; } w16(glyf, total - 1); }
            if (!ok || pts.bad) { ok = 0; break; }
            for (uint32_t i = 0; i < total; ++i) {
                uint32_t f = rd(&flg, 1), k = f & 127u;
                int dx, dy;
#define SGN(bit, v) (((bit) & 1u) ? (int)(v) : -(int)(v))
                if (k < 10) { dx = 0; dy = SGN(k, ((k & 14) << 7) + rd(&gl, 1)); }
                else if (k < 20) { dx = SGN(k, (((k - 10) & 14) << 7) + rd(&gl, 1)); dy = 0; }
                else if (k < 84) { uint32_t a = k - 20, b = rd(&gl, 1); dx = SGN(k, 1 + (a & 0x30) + (b >> 4)); dy = SGN(k >> 1, 1 + ((a & 0x0C) << 2) + (b & 15)); }
                else if (k < 120) { uint32_t a = k - 84, b = rd(&gl, 1), c = rd(&gl, 1); dx = SGN(k, 1 + ((a / 12) << 8) + b); dy = SGN(k >> 1, 1 + (((a % 12) >> 2) << 8) + c); }
                else if (k < 124) { uint32_t a = rd(&gl, 1), b = rd(&gl, 1), c = rd(&gl, 1); dx = SGN(k, (a << 4) + (b >> 4)); dy = SGN(k >> 1, ((b & 15) << 8) + c); }
                else { uint32_t a = rd(&gl, 2), b = rd(&gl, 2); dx = SGN(k, a); dy = SGN(k >> 1, b); }
                x += dx;
                y += dy;
                if (x < x0) x0 = x;
                if (x > x1) x1 = x;
                if (y < y0) y0 = y;
                if (y > y1) y1 = y;
                buf_ch(&flags, (char)(!(f >> 7)));
                w16(&xs, (uint32_t)dx & 0xFFFFu);
                w16(&ys, (uint32_t)dy & 0xFFFFu);
            }
            (void)rd255(&gl);  /* length of the instructions, which stay unused */
            w16(glyf, 0);
            buf_add(glyf, flags.p ? flags.p : "", flags.len);
            buf_add(glyf, xs.p ? xs.p : "", xs.len);
            buf_add(glyf, ys.p ? ys.p : "", ys.len);
            Buf box = {0};
            if (boxed) { Rd q = part(&bb, 8); if (q.e - q.p == 8) memcpy(glyf->p + box_at, q.p, 8); }
            else { w16(&box, (uint32_t)x0 & 0xFFFFu); w16(&box, (uint32_t)y0 & 0xFFFFu); w16(&box, (uint32_t)x1 & 0xFFFFu); w16(&box, (uint32_t)y1 & 0xFFFFu); memcpy(glyf->p + box_at, box.p, 8); buf_free(&box); }
        }
        while (glyf->len & 3) buf_ch(glyf, 0);
        if (cont.bad || flg.bad || gl.bad || bb.bad || glyf->len > MAX_FONT) ok = 0;
    }
    w32(loca, (uint32_t)glyf->len);
    buf_free(&flags);
    buf_free(&xs);
    buf_free(&ys);
    return ok;
}

static uint8_t *woff2(const uint8_t *d, size_t n, size_t *out_n)
{
    static const char known[] = "cmapheadhheahmtxmaxpnameOS/2postcvt fpgmglyflocaprepCFF VORGEBDTEBLCgasphdmxkernLTSHPCLTVDMXvheavmtxBASEGDEFGPOSGSUBEBSCJSTFMATH"
        "CBDTCBLCCOLRCPALSVG sbixacntavarbdatblocbslncvarfdscfeatfmtxfvargvarhstyjustlcarmortmorxopbdproptrakZapfSilfGlatGlocFeatSill";
    Rd r = { d + 4, d + n, 0 };
    Tab t[MAX_TABLES];
    uint32_t flavor = rd(&r, 4), sum = 0;
    (void)rd(&r, 4);
    int cnt = (int)rd(&r, 2);
    (void)rd(&r, 2);
    (void)rd(&r, 4);
    uint32_t clen = rd(&r, 4);
    (void)part(&r, 24);
    if (r.bad || cnt > MAX_TABLES - 2 || flavor == TAG('t', 't', 'c', 'f')) return 0;
    memset(t, 0, sizeof(t));
    for (int i = 0; i < cnt; ++i) {
        uint32_t f = rd(&r, 1), k = f & 63u, v = f >> 6;
        t[i].tag = k == 63 ? rd(&r, 4) : TAG(known[k * 4], known[k * 4 + 1], known[k * 4 + 2], known[k * 4 + 3]);
        t[i].len = rd128(&r);
        int gl = t[i].tag == TAG('g', 'l', 'y', 'f') || t[i].tag == TAG('l', 'o', 'c', 'a');
        t[i].transformed = gl ? v != 3 : v != 0;
        t[i].raw = t[i].transformed ? rd128(&r) : t[i].len;
        if (r.bad || t[i].raw > MAX_FONT || (sum += t[i].raw) > MAX_FONT) return 0;
    }
    Rd body = part(&r, clen);
    if (r.bad || !sum) return 0;
    uint8_t *raw = (uint8_t *)malloc(sum), *o = 0;
    size_t got = sum;
    Buf glyf = {0}, loca = {0}, hm = {0}, head = {0};
    if (!raw) return 0;
    if (BrotliDecoderDecompress(clen, body.p, &got, raw) != BROTLI_DECODER_RESULT_SUCCESS || got != sum) { free(raw); return 0; }
    uint32_t off = 0;
    for (int i = 0; i < cnt; ++i) { t[i].p = raw + off; off += t[i].raw; t[i].len = t[i].raw; }
    int ok = 1;
    Tab *g = find(t, cnt, TAG('g', 'l', 'y', 'f')), *l = find(t, cnt, TAG('l', 'o', 'c', 'a')), *h = find(t, cnt, TAG('h', 'e', 'a', 'd')),
        *x = find(t, cnt, TAG('h', 'm', 't', 'x')), *hh = find(t, cnt, TAG('h', 'h', 'e', 'a'));
    if (g && g->transformed) {
        ok = l && h && h->len >= 54 && rebuild_glyf(g, &glyf, &loca);
        if (ok) {
            buf_add(&head, h->p, h->len);
            head.p[50] = 0;
            head.p[51] = 1;                         /* long offsets */
            h->p = (uint8_t *)head.p;
            if (!glyf.len) w32(&glyf, 0);
            g->p = (uint8_t *)glyf.p; g->len = (uint32_t)glyf.len;
            l->p = (uint8_t *)loca.p; l->len = (uint32_t)loca.len;
        }
    }
    if (ok && x && x->transformed) {
        uint32_t m = hh && hh->len >= 36 ? ((uint32_t)hh->p[34] << 8) | hh->p[35] : 0;
        Rd q = { x->p, x->p + x->len, 0 };
        (void)rd(&q, 1);
        for (uint32_t i = 0; i < m; ++i) { w16(&hm, rd(&q, 2)); w16(&hm, 0); } /* side bearings are not used */
        if (q.bad || !m) ok = 0;
        else { x->p = (uint8_t *)hm.p; x->len = (uint32_t)hm.len; }
    }
    if (ok) o = assemble(flavor, t, cnt, out_n);
    buf_free(&glyf);
    buf_free(&loca);
    buf_free(&hm);
    buf_free(&head);
    free(raw);
    return o;
}

/* Returns a malloc'ed sfnt file, or NULL */
uint8_t *font_unpack(const uint8_t *d, size_t n, size_t *out_n)
{
    if (n < 48 || n > MAX_FONT) return 0;
    if (!memcmp(d, "wOF2", 4)) return woff2(d, n, out_n);
    if (!memcmp(d, "wOFF", 4)) return woff1(d, n, out_n);
    if (memcmp(d, "\0\1\0\0", 4) && memcmp(d, "OTTO", 4) && memcmp(d, "true", 4)) return 0;
    uint8_t *o = (uint8_t *)xmalloc(n);
    memcpy(o, d, n);
    *out_n = n;
    return o;
}

/* Content-Encoding: br. malloc'ed, NUL-terminated */
char *unbrotli(const char *s, size_t n, size_t *out_n)
{
    BrotliDecoderState *st = BrotliDecoderCreateInstance(0, 0, 0);
    if (!st) return 0;
    const uint8_t *in = (const uint8_t *)s;
    size_t left = n;
    Buf b = {0};
    static uint8_t tmp[32768];
    BrotliDecoderResult r;
    do {
        uint8_t *o = tmp;
        size_t room = sizeof(tmp);
        r = BrotliDecoderDecompressStream(st, &left, &in, &room, &o, 0);
        buf_add(&b, tmp, sizeof(tmp) - room);
    } while (r == BROTLI_DECODER_RESULT_NEEDS_MORE_OUTPUT && b.len < (32u << 20));
    BrotliDecoderDestroyInstance(st);
    if (r != BROTLI_DECODER_RESULT_SUCCESS) { buf_free(&b); return 0; }
    *out_n = b.len;
    return b.p;
}
