#include "web.h"

/* ===================== Pixels ===================== */

static uint32_t blend(uint32_t d, uint32_t s, uint32_t a) /* a: 0..255 */
{
    a += a >> 7;
    uint32_t rb = (((s & 0xFF00FFu) * a + (d & 0xFF00FFu) * (256u - a)) >> 8) & 0xFF00FFu;
    uint32_t g  = (((s & 0x00FF00u) * a + (d & 0x00FF00u) * (256u - a)) >> 8) & 0x00FF00u;
    return rb | g;
}

static int rnd(float v) { return (int)floor((double)v + 0.5); }

static void span(const Canvas *c, int x0, int y0, int x1, int y1, uint32_t argb)
{
    uint32_t a = argb >> 24, rgb = argb & 0xFFFFFFu;
    if (x0 < c->x0) x0 = c->x0;
    if (y0 < c->y0) y0 = c->y0;
    if (x1 > c->x1) x1 = c->x1;
    if (y1 > c->y1) y1 = c->y1;
    if (!a || x0 >= x1) return;
    for (int y = y0; y < y1; ++y) {
        uint32_t *p = c->px + (size_t)y * (size_t)c->stride;
        if (a == 255) for (int x = x0; x < x1; ++x) p[x] = rgb;
        else for (int x = x0; x < x1; ++x) p[x] = blend(p[x], rgb, a);
    }
}

void cv_fill(const Canvas *c, float x, float y, float w, float h, uint32_t argb)
{
    if (w <= 0 || h <= 0 || y > c->y1 || y + h < c->y0) return;
    int x0 = rnd(fmax2(x, -30000)), y0 = rnd(fmax2(y, -30000)), x1 = rnd(fmin2(x + w, 30000)), y1 = rnd(fmin2(y + h, 30000));
    if (x1 == x0) x1 = x0 + 1; /* hairlines stay visible */
    if (y1 == y0) y1 = y0 + 1;
    span(c, x0, y0, x1, y1, argb);
}

/* Coverage of a pixel centre by a rounded rectangle, 0..1 */
static float rr_cov(float px, float py, float x, float y, float w, float h, float r)
{
    float dx = fmax2(fmax2(x + r - px, px - (x + w - r)), 0), dy = fmax2(fmax2(y + r - py, py - (y + h - r)), 0);
    if (px < x || py < y || px > x + w || py > y + h) return 0;
    if (dx <= 0 || dy <= 0) return 1;
    float d = r + 0.5f - (float)sqrt((double)(dx * dx + dy * dy));
    return fmin2(fmax2(d, 0), 1);
}

static void round_ring(const Canvas *c, float fx, float fy, float fw, float fh, float r, float bw, uint32_t argb)
{
    float x = (float)rnd(fx), y = (float)rnd(fy), w = (float)rnd(fx + fw) - x, h = (float)rnd(fy + fh) - y;
    r = fmin2(r, fmin2(w, h) / 2);
    int y0 = (int)fmax2(y, (float)c->y0), y1 = (int)fmin2(y + h, (float)c->y1), x0 = (int)fmax2(x, (float)c->x0), x1 = (int)fmin2(x + w, (float)c->x1);
    uint32_t a = argb >> 24, rgb = argb & 0xFFFFFFu;
    for (int j = y0; j < y1; ++j) {
        uint32_t *p = c->px + (size_t)j * (size_t)c->stride;
        float py = (float)j + 0.5f;
        int corner = py < y + r || py > y + h - r, mid = py > y + bw && py < y + h - bw;
        for (int i = x0; i < x1; ++i) {
            float px = (float)i + 0.5f, cov = 1;
            if (corner) cov = rr_cov(px, py, x, y, w, h, r);
            if (bw > 0 && cov > 0) {
                if (!corner && mid && px > x + bw && px < x + w - bw) { int to = (int)(x + w - bw) - 1; if (to >= x1) break; if (to > i) i = to; continue; }
                cov -= rr_cov(px, py, x + bw, y + bw, w - 2 * bw, h - 2 * bw, fmax2(r - bw, 0));
            }
            if (cov > 0) p[i] = blend(p[i], rgb, (uint32_t)((float)a * cov));
        }
    }
}

void cv_round(const Canvas *c, float x, float y, float w, float h, float r, uint32_t argb)
{
    if (r < 1) cv_fill(c, x, y, w, h, argb);
    else if (w > 0 && h > 0 && (argb >> 24)) round_ring(c, x, y, w, h, r, 0, argb);
}

float cv_text(const Canvas *c, const Style *st, float x, float base, const char *s, int n, uint32_t argb)
{
    const char *e = s + n;
    uint32_t a = argb >> 24, rgb = argb & 0xFFFFFFu;
    int by = rnd(base);
    int draw = a && by + (int)st->font_px * 2 > c->y0 && by - (int)st->font_px * 2 < c->y1;
    while (s < e) {
        uint32_t cp = utf8_next(&s, e);
        float adv;
        if (x > (float)c->x1 && draw) draw = 0;
        int ix = (int)floor((double)x);
        const Glyph *g = font_glyph(st, cp, x - (float)ix, &adv);
        if (draw && g->w) {
            int gx = ix + g->xoff, gy = by + g->yoff;
            int x0 = gx < c->x0 ? c->x0 - gx : 0, x1 = gx + g->w > c->x1 ? c->x1 - gx : g->w;
            int y0 = gy < c->y0 ? c->y0 - gy : 0, y1 = gy + g->h > c->y1 ? c->y1 - gy : g->h;
            for (int j = y0; j < y1; ++j) {
                const uint8_t *m = g->px + (size_t)j * (size_t)g->w;
                uint32_t *p = c->px + (size_t)(gy + j) * (size_t)c->stride + gx;
                for (int i = x0; i < x1; ++i) {
                    uint32_t v = m[i];
                    if (!v) continue;
                    if (a != 255) v = v * a / 255u;
                    p[i] = v >= 254 ? rgb : blend(p[i], rgb, v);
                }
            }
        }
        x += adv;
    }
    return x;
}

static void blit(const Canvas *c, const uint32_t *px, int w, int h, int x, int y, float opacity)
{
    int x0 = x < c->x0 ? c->x0 - x : 0, y0 = y < c->y0 ? c->y0 - y : 0;
    int x1 = x + w > c->x1 ? c->x1 - x : w, y1 = y + h > c->y1 ? c->y1 - y : h;
    uint32_t o = (uint32_t)(opacity * 256.0f);
    for (int j = y0; j < y1; ++j) {
        const uint32_t *s = px + (size_t)j * (size_t)w;
        uint32_t *d = c->px + (size_t)(y + j) * (size_t)c->stride + x;
        for (int i = x0; i < x1; ++i) {
            uint32_t a = ((s[i] >> 24) * o) >> 8;
            if (a >= 254) d[i] = s[i] & 0xFFFFFFu;
            else if (a) d[i] = blend(d[i], s[i] & 0xFFFFFFu, a);
        }
    }
}

void cv_image(const Canvas *c, Image *im, float x, float y, float w, float h, float opacity)
{
    if (y > c->y1 || y + h < c->y0) return;
    int ix = rnd(x), iy = rnd(y), iw = rnd(x + w) - ix, ih = rnd(y + h) - iy;
    const uint32_t *px = img_scaled(im, iw, ih);
    if (px) blit(c, px, iw, ih, ix, iy, opacity);
}

/* ===================== Boxes ===================== */

typedef struct { Box *b; float x, y, op; int z, seq; Canvas clip; } Layer;
typedef struct { Layer *v; int n, cap; } Layers;

static Node *g_focus;
static int g_caret;
static float g_vw, g_vh;

static uint32_t fade(uint32_t c, float op) { return op >= 0.999f ? c : (c & 0xFFFFFFu) | ((uint32_t)((float)(c >> 24) * op) << 24); }

static int positioned(const Box *b) { return b->kind != B_TEXT && b->kind != B_BREAK && b->kind != B_INLINE && b->st->position != POS_STATIC; }

static Canvas clip_to(const Canvas *c, float x, float y, float w, float h)
{
    Canvas r = *c;
    int x0 = rnd(fmax2(x, -30000)), y0 = rnd(fmax2(y, -30000)), x1 = rnd(fmin2(x + w, 30000)), y1 = rnd(fmin2(y + h, 30000));
    if (x0 > r.x0) r.x0 = x0;
    if (y0 > r.y0) r.y0 = y0;
    if (x1 < r.x1) r.x1 = x1;
    if (y1 < r.y1) r.y1 = y1;
    return r;
}

static void borders(const Canvas *c, const Style *s, float x, float y, float w, float h, float op, int left, int right)
{
    float t = s->bw[0], r = right ? s->bw[1] : 0, b = s->bw[2], l = left ? s->bw[3] : 0;
    if (t <= 0 && r <= 0 && b <= 0 && l <= 0) return;
    if (s->radius >= 1 && t > 0 && t == r && t == b && t == l && s->bc[0] == s->bc[1] && s->bc[0] == s->bc[2]) {
        round_ring(c, x, y, w, h, s->radius, t, fade(s->bc[0], op));
        return;
    }
    /* Neighbouring sides in different colours meet at an angle; triangles are made this way */
    int slanted = 0;
    float sw[4] = { t, r, b, l };
    for (int i = 0; i < 4; ++i) { int k = (i + 1) & 3; if (sw[i] > 1 && sw[k] > 1 && s->bc[i] != s->bc[k]) slanted = 1; }
    if (slanted) {
        int x0 = (int)fmax2(x, (float)c->x0), y0 = (int)fmax2(y, (float)c->y0), x1 = (int)fmin2(x + w + 1, (float)c->x1), y1 = (int)fmin2(y + h + 1, (float)c->y1);
        for (int j = y0; j < y1; ++j)
            for (int i = x0; i < x1; ++i) {
                if ((float)i > x + l + 1 && (float)i < x + w - r - 2 && (float)j > y + t + 1 && (float)j < y + h - b - 2) { int to = (int)(x + w - r - 2); if (to > i) i = to; continue; }
                uint32_t *p = c->px + (size_t)j * (size_t)c->stride + i;
                int hit[4] = { 0, 0, 0, 0 };
                for (int q = 0; q < 16; ++q) {
                    float px = (float)i + ((float)(q & 3) + 0.5f) / 4 - x, py = (float)j + ((float)(q >> 2) + 0.5f) / 4 - y;
                    float d[4] = { py, w - px, h - py, px }, best = 1;
                    int side = -1;
                    if (px < 0 || py < 0 || px >= w || py >= h) continue;
                    for (int k = 0; k < 4; ++k) if (sw[k] > 0 && d[k] / sw[k] < best) { best = d[k] / sw[k]; side = k; }
                    if (side >= 0) ++hit[side];
                }
                for (int k = 0; k < 4; ++k) if (hit[k]) { uint32_t col = fade(s->bc[k], op); *p = blend(*p, col & 0xFFFFFFu, (col >> 24) * (uint32_t)hit[k] / 16u); }
            }
        return;
    }
    for (int i = 0; i < 4; ++i) {
        float bw = i == 0 ? t : i == 1 ? r : i == 2 ? b : l;
        uint32_t col = fade(s->bc[i], op);
        if (bw <= 0 || !(col >> 24)) continue;
        float bx = i == 1 ? x + w - bw : x, by = i == 2 ? y + h - bw : y, ww = (i & 1) ? bw : w, hh = (i & 1) ? h : bw;
        if (s->bs[i] <= 1) { cv_fill(c, bx, by, ww, hh, col); continue; }
        float step = s->bs[i] == 2 ? fmax2(bw * 3, 4) : fmax2(bw, 1), len = (i & 1) ? h : w, from = 0;
        if (i & 1) from = fmax2(0, (float)(int)(((float)c->y0 - by) / (2 * step)) * 2 * step);
        for (float k = from; k < len && k < from + 4000; k += 2 * step) {
            float seg = fmin2(step, len - k);
            if (i & 1) cv_fill(c, bx, by + k, ww, seg, col); else cv_fill(c, bx + k, by, seg, hh, col);
        }
    }
}

static uint32_t stop_mix(const Grad *g, const float *pos, float t)
{
    int n = g->n;
    if (g->repeat && pos[n - 1] > pos[0]) {
        float len = pos[n - 1] - pos[0], f = (t - pos[0]) / len;
        t = pos[0] + (f - (float)floor((double)f)) * len;
    }
    if (t <= pos[0]) return g->st[0].c;
    for (int i = 1; i < n; ++i) {
        if (t > pos[i]) continue;
        uint32_t a = g->st[i - 1].c, b = g->st[i].c;
        float k = pos[i] > pos[i - 1] ? (t - pos[i - 1]) / (pos[i] - pos[i - 1]) : 1;
        float aa = (float)(a >> 24) * (1 - k), ba = (float)(b >> 24) * k, al = aa + ba; /* mix premultiplied */
        if (al < 0.5f) return 0;
        uint32_t o = (uint32_t)(al + 0.5f) << 24;
        for (int s = 0; s < 24; s += 8) o |= (uint32_t)(((float)((a >> s) & 255u) * aa + (float)((b >> s) & 255u) * ba) / al + 0.5f) << s;
        return o;
    }
    return g->st[n - 1].c;
}

static float atan_turn(float y, float x) /* 0..1, clockwise from the top */
{
    float ax = (float)fabs(x), ay = (float)fabs(y), m = fmin2(ax, ay), M = fmax2(ax, ay), q = M > 0 ? m / M : 0, s = q * q;
    float a = ((-0.0464964749f * s + 0.15931422f) * s - 0.327622764f) * s * q + q; /* atan on 0..1 */
    if (ax > ay) a = 1.57079637f - a;            /* angle from the vertical axis */
    if (y > 0) a = 3.14159265f - a;
    if (x < 0) a = 6.28318531f - a;
    return a / 6.28318531f;
}

static void gradient(const Canvas *c, const Grad *g, float x, float y, float w, float h, float r, float op)
{
    int x0 = rnd(x), y0 = rnd(y), x1 = rnd(x + w), y1 = rnd(y + h);
    float bx = (float)x0, by = (float)y0, bw = (float)(x1 - x0), bh = (float)(y1 - y0);
    if (x0 < c->x0) x0 = c->x0;
    if (y0 < c->y0) y0 = c->y0;
    if (x1 > c->x1) x1 = c->x1;
    if (y1 > c->y1) y1 = c->y1;
    if (x0 >= x1 || y0 >= y1 || bw <= 0 || bh <= 0) return;
    float dx = 0, dy = 0, len = 1, cx = bx + g->cx.px + g->cx.pct * w, cy = by + g->cy.px + g->cy.pct * h, rx = 1, ry = 1;
    if (g->kind == 0) {
        float sn, cs;
        if (g->corner) {
            int m = g->corner;
            sn = m & 2 ? 1.0f : m & 8 ? -1.0f : 0;
            cs = m & 1 ? 1.0f : m & 4 ? -1.0f : 0;
            if (sn != 0 && cs != 0) { float d = (float)sqrt((double)(bw * bw + bh * bh)); sn *= bh / d; cs *= bw / d; } /* the 50% line joins the other corners */
        } else { sn = (float)sin((double)g->angle); cs = (float)cos((double)g->angle); }
        len = (float)(fabs((double)(bw * sn)) + fabs((double)(bh * cs)));
        dx = sn;
        dy = -cs;
        cx = bx + bw / 2;
        cy = by + bh / 2;
    } else if (g->kind == 1) {
        float l = (float)fabs((double)(cx - bx)), rr = (float)fabs((double)(bx + bw - cx)), t = (float)fabs((double)(cy - by)), b = (float)fabs((double)(by + bh - cy));
        if (g->extent == 3) { rx = g->rx.px + g->rx.pct * bw; ry = g->circle ? rx : g->ry.px + g->ry.pct * bh; }
        else if (g->extent == 1) { rx = fmin2(l, rr); ry = fmin2(t, b); if (g->circle) rx = ry = fmin2(rx, ry); }
        else {
            rx = fmax2(l, rr);
            ry = fmax2(t, b);
            if (g->circle) rx = ry = g->extent == 2 ? fmax2(rx, ry) : (float)sqrt((double)(rx * rx + ry * ry));
            else if (g->extent == 0) { rx *= 1.41421356f; ry *= 1.41421356f; }
        }
        rx = fmax2(rx, 0.01f);
        ry = fmax2(ry, 0.01f);
        len = rx;
    }
    if (len <= 0) len = 1;
    float pos[12];
    int n = g->n;
    for (int i = 0; i < n; ++i) pos[i] = g->st[i].has_pos ? g->st[i].pct + (g->kind == 2 ? 0 : g->st[i].px / len) : -1e9f;
    if (pos[0] < -1e8f) pos[0] = 0;
    if (pos[n - 1] < -1e8f) pos[n - 1] = 1;
    for (int i = 1; i < n; ++i) {
        if (pos[i] < -1e8f) {
            int k = i;
            while (pos[k] < -1e8f) ++k;
            for (int j = i; j < k; ++j) pos[j] = pos[i - 1] + (pos[k] - pos[i - 1]) * (float)(j - i + 1) / (float)(k - i + 1);
        }
        if (pos[i] < pos[i - 1]) pos[i] = pos[i - 1];
    }
    uint32_t lut[257];
    float lo = pos[0], span_ = pos[n - 1] - pos[0];
    int fast = !g->repeat && span_ > 0;
    if (fast) for (int i = 0; i <= 256; ++i) lut[i] = stop_mix(g, pos, lo + span_ * (float)i / 256.0f);
    float rad = fmin2(r, fmin2(bw, bh) / 2);
    for (int j = y0; j < y1; ++j) {
        uint32_t *p = c->px + (size_t)j * (size_t)c->stride;
        float py = (float)j + 0.5f;
        int corner = rad >= 1 && (py < by + rad || py > by + bh - rad);
        for (int i = x0; i < x1; ++i) {
            float px = (float)i + 0.5f, t, cov = 1;
            if (g->kind == 0) t = ((px - cx) * dx + (py - cy) * dy) / len + 0.5f;
            else if (g->kind == 1) { float ex = (px - cx) / rx, ey = (py - cy) / ry; t = (float)sqrt((double)(ex * ex + ey * ey)); }
            else { t = atan_turn(py - cy, px - cx) - g->angle / 6.28318531f; t -= (float)floor((double)t); }
            uint32_t col;
            if (fast) { float q = (t - lo) / span_ * 256.0f; col = lut[q <= 0 ? 0 : q >= 256 ? 256 : (int)(q + 0.5f)]; }
            else col = stop_mix(g, pos, t);
            if (corner) cov = rr_cov(px, py, bx, by, bw, bh, rad);
            uint32_t a = (uint32_t)((float)(col >> 24) * cov * op + 0.5f);
            if (a >= 254) p[i] = col & 0xFFFFFFu;
            else if (a) p[i] = blend(p[i], col & 0xFFFFFFu, a);
        }
    }
}

/* Signed distance to a rounded rectangle, negative inside */
static float rr_dist(float px, float py, float x, float y, float w, float h, float r)
{
    float dx = (float)fabs((double)(px - x - w / 2)) - w / 2 + r, dy = (float)fabs((double)(py - y - h / 2)) - h / 2 + r;
    float ox = fmax2(dx, 0), oy = fmax2(dy, 0);
    return fmin2(fmax2(dx, dy), 0) + (ox > 0 && oy > 0 ? (float)sqrt((double)(ox * ox + oy * oy)) : ox + oy) - r;
}

static float smooth(float t) { t = fmin2(fmax2(t, 0), 1); return t * t * (3 - 2 * t); }

/* inset = 0: outside of the box only, else inside only */
static void shadows(const Canvas *c, const Style *s, float x, float y, float w, float h, float op, int inset)
{
    const Shadow *v[6];
    int n = 0;
    for (const Shadow *q = s->shadow; q && n < 6; q = q->next) if (q->inset == inset) v[n++] = q;
    float rad = fmin2(s->radius, fmin2(w, h) / 2);
    while (n-- > 0) {
        const Shadow *q = v[n];
        float e = inset ? -q->spread : q->spread, sx = x + q->x - e, sy = y + q->y - e, sw = w + 2 * e, sh = h + 2 * e;
        float bl = fmax2(q->blur, 0.8f), r = rad > 0 ? fmax2(rad + e, 0) : 0;
        if (sw <= 0 || sh <= 0) { if (!inset) continue; sw = fmax2(sw, 0); sh = fmax2(sh, 0); }
        r = fmin2(fmax2(r, bl * 0.4f), fmin2(sw, sh) / 2);
        float ax = inset ? x : sx - bl, ay = inset ? y : sy - bl, zx = inset ? x + w : sx + sw + bl, zy = inset ? y + h : sy + sh + bl;
        int x0 = (int)fmax2(ax, (float)c->x0), y0 = (int)fmax2(ay, (float)c->y0), x1 = (int)fmin2(zx + 1, (float)c->x1), y1 = (int)fmin2(zy + 1, (float)c->y1);
        uint32_t rgb = q->c & 0xFFFFFFu;
        float al = (float)(q->c >> 24) * op;
        for (int j = y0; j < y1; ++j) {
            uint32_t *p = c->px + (size_t)j * (size_t)c->stride;
            float py = (float)j + 0.5f;
            int mid = py > y + rad + 1 && py < y + h - rad - 1;
            for (int i = x0; i < x1; ++i) {
                float px = (float)i + 0.5f;
                if (!inset && mid && px > x + 1 && px < x + w - 1) { i = (int)(x + w - 1); if (i >= x1) break; continue; }
                float in = rr_cov(px, py, x, y, w, h, rad), k = smooth(0.5f - rr_dist(px, py, sx, sy, sw, sh, r) / (2 * bl));
                k = inset ? (1 - k) * in : k * (1 - in);
                uint32_t a = (uint32_t)(al * k + 0.5f);
                if (a) p[i] = blend(p[i], rgb, a > 255 ? 255 : a);
            }
        }
    }
}

/* Colour or gradient seen through the alpha of a picture (icons in one colour) */
static void masked(const Canvas *c, const Style *s, float x, float y, float w, float h, float op)
{
    Image *im = s->mask_img;
    if (!im || im->state != 1) return;
    float iw = (float)im->w * g_zoom, ih = (float)im->h * g_zoom;
    if (s->bg_size == 1 || s->bg_size == 2) { float a = w / iw, b = h / ih, f = s->bg_size == 1 ? fmax2(a, b) : fmin2(a, b); iw *= f; ih *= f; }
    else if (s->bg_size == 3) {
        float ow = s->bg_w.kind == L_LEN ? s->bg_w.px + s->bg_w.pct * w : -1, oh = s->bg_h.kind == L_LEN ? s->bg_h.px + s->bg_h.pct * h : -1;
        float ratio = iw / ih;
        iw = ow >= 0 ? ow : oh * ratio;
        ih = oh >= 0 ? oh : iw / ratio;
    }
    int mw = rnd(iw), mh = rnd(ih);
    if (mw < 1 || mh < 1) return;
    const uint32_t *m = img_scaled(im, mw, mh);
    if (!m) return;
    uint32_t col = s->bg >> 24 ? s->bg : s->grads ? s->grads->st[0].c : 0, rgb = col & 0xFFFFFFu;
    int ox = rnd(x + s->bg_x.px + s->bg_x.pct * (w - iw)), oy = rnd(y + s->bg_y.px + s->bg_y.pct * (h - ih));
    Canvas k = clip_to(c, x, y, w, h);
    for (int j = k.y0; j < k.y1; ++j) {
        int my = j - oy;
        if (s->bg_repeat & 2) { my %= mh; if (my < 0) my += mh; }
        if (my < 0 || my >= mh) continue;
        uint32_t *p = k.px + (size_t)j * (size_t)k.stride;
        for (int i = k.x0; i < k.x1; ++i) {
            int mx = i - ox;
            if (s->bg_repeat & 1) { mx %= mw; if (mx < 0) mx += mw; }
            if (mx < 0 || mx >= mw) continue;
            uint32_t a = (uint32_t)((float)((m[(size_t)my * (size_t)mw + (size_t)mx] >> 24) * (col >> 24)) / 255.0f * op);
            if (a) p[i] = blend(p[i], rgb, a);
        }
    }
}

static void background_image(const Canvas *c, const Style *s, float x, float y, float w, float h, float op);

static void background(const Canvas *c, const Style *s, float x, float y, float w, float h, float op)
{
    if (w <= 0 || h <= 0) return;
    if (s->mask_url) { masked(c, s, x, y, w, h, op); return; }
    if (s->shadow) shadows(c, s, x, y, w, h, op, 0);
    if (y > c->y1 || y + h < c->y0) return;
    if (s->bg >> 24) cv_round(c, x, y, w, h, s->radius, fade(s->bg, op));
    if (s->bg_img || s->grads) {
        const Grad *g[8];
        int n = 0;
        for (const Grad *q = s->grads; q && n < 8; q = q->next) g[n++] = q;
        for (int k = n; k-- > 0; ) if (!g[k]->over || !s->bg_img) {
            float gw = w, gh = h, gx = x, gy = y;
            if (s->bg_size == 3 && !s->bg_img) { /* one sized tile, e.g. an underline drawn as a gradient */
                if (s->bg_w.kind == L_LEN) gw = s->bg_w.px + s->bg_w.pct * w;
                if (s->bg_h.kind == L_LEN) gh = s->bg_h.px + s->bg_h.pct * h;
                gx += s->bg_x.px + s->bg_x.pct * (w - gw);
                gy += s->bg_y.px + s->bg_y.pct * (h - gh);
                if (gw < 1 || gh < 1) continue;
                Canvas kk = clip_to(c, x, y, w, h);
                int nx = s->bg_repeat & 1, ny = s->bg_repeat & 2, cnt = 0;
                if (nx) while (gx > x) gx -= gw;
                if (ny) while (gy > y) gy -= gh;
                for (float ty = gy; ty < y + h; ty += gh) {
                    for (float tx = gx; tx < x + w && cnt < 5000; tx += gw, ++cnt) { if (ty + gh >= (float)kk.y0 && ty <= (float)kk.y1) gradient(&kk, g[k], tx, ty, gw, gh, 0, op); if (!nx) break; }
                    if (!ny || cnt >= 5000) break;
                }
                continue;
            }
            gradient(c, g[k], gx, gy, gw, gh, s->radius, op);
        }
        if (s->bg_img) {
            background_image(c, s, x, y, w, h, op);
            for (int k = n; k-- > 0; ) if (g[k]->over) gradient(c, g[k], x, y, w, h, s->radius, op);
        }
    }
    if (s->shadow) shadows(c, s, x, y, w, h, op, 1);
}

static void background_image(const Canvas *c, const Style *s, float x, float y, float w, float h, float op)
{
    Image *im = s->bg_img;
    if (!im || im->state != 1) return;
    Canvas k = clip_to(c, x, y, w, h);
    if (k.x0 >= k.x1 || k.y0 >= k.y1) return;
    float iw = (float)im->w * g_zoom, ih = (float)im->h * g_zoom;
    if (s->bg_size == 3) {
        float ow = s->bg_w.kind == L_LEN ? s->bg_w.px + s->bg_w.pct * w : -1, oh = s->bg_h.kind == L_LEN ? s->bg_h.px + s->bg_h.pct * h : -1, ratio = iw / ih;
        iw = ow >= 0 ? ow : oh * ratio;
        ih = oh >= 0 ? oh : iw / ratio;
    } else if (s->bg_size) {
        float a = w / iw, b = h / ih, f = s->bg_size == 1 ? fmax2(a, b) : fmin2(a, b);
        iw *= f;
        ih *= f;
    }
    float px = x + s->bg_x.px + s->bg_x.pct * (w - iw), py = y + s->bg_y.px + s->bg_y.pct * (h - ih);
    if (iw < 1 || ih < 1) return;
    float x0 = px, y0 = py;
    int nx = 1, ny = 1;
    if (s->bg_repeat & 1) { while (x0 > (float)k.x0) x0 -= iw; while (x0 + iw < (float)k.x0) x0 += iw; nx = (int)(((float)k.x1 - x0) / iw) + 1; }
    if (s->bg_repeat & 2) { while (y0 > (float)k.y0) y0 -= ih; while (y0 + ih < (float)k.y0) y0 += ih; ny = (int)(((float)k.y1 - y0) / ih) + 1; }
    if (nx * ny > 20000) return;
    for (int j = 0; j < ny; ++j) for (int i = 0; i < nx; ++i) cv_image(&k, im, x0 + (float)i * iw, y0 + (float)j * ih, iw, ih, op);
}

static void decorate(const Canvas *c, const Box *b, const Frag *f, float ax, float ay, float op)
{
    /* Decorations come from the element that set them, up to the enclosing block */
    for (const Box *p = b->kind == B_TEXT ? b->parent : b; p; p = p->parent) {
        int d = p->st->deco;
        if (d) {
            float th = fmax2(1, (float)(int)(p->st->font_px / 14)), base = ay + f->base;
            uint32_t col = fade(p->st->color, op);
            if (d & DECO_UNDER)   cv_fill(c, ax + f->x, (float)rnd(base) + 2, f->w, th, col);
            if (d & DECO_THROUGH) cv_fill(c, ax + f->x, (float)rnd(base - p->st->font_px * 0.28f), f->w, th, col);
            if (d & DECO_OVER)    cv_fill(c, ax + f->x, ay + f->y, f->w, th, col);
        }
        if (p->atom || p->st->flt || p->st->position >= POS_ABSOLUTE) break;
    }
}

static const char *control_text(const Node *n, const char **hint)
{
    *hint = attr(n, "placeholder");
    if (n->value) return n->value;
    const char *v = attr(n, "value");
    return v ? v : "";
}

static void trim_label(const Node *o, Buf *b)
{
    for (const Node *t = o->first; t; t = node_next(t, o)) {
        if (!t->is_text) continue;
        for (const char *p = t->text; *p; ++p) {
            if (is_ws(*p)) { if (b->len && b->p[b->len - 1] != ' ') buf_ch(b, ' '); }
            else buf_ch(b, *p);
        }
    }
    while (b->len && b->p[b->len - 1] == ' ') b->p[--b->len] = '\0';
}

static void paint_control(const Canvas *c, const Box *b, float x, float y, float op)
{
    Node *n = b->node;
    const Style *s = b->st;
    const char *type = attr(n, "type"), *hint;
    float cx = x + b->p[3] + s->bw[3], cy = y + b->p[0] + s->bw[0], cw = b->w - b->p[1] - b->p[3] - s->bw[1] - s->bw[3], ch = b->h - b->p[0] - b->p[2] - s->bw[0] - s->bw[2];
    float a, d;
    Canvas k = clip_to(c, x + s->bw[3], y + s->bw[0], b->w - s->bw[1] - s->bw[3], b->h - s->bw[0] - s->bw[2]);
    font_metrics(s, &a, &d);
    uint32_t col = fade(s->color, op);
    float base = cy + (ch - a - d) / 2 + a;
    int focus = n == g_focus;

    if (type && n->tag == T_input && (ieq(type, "checkbox") || ieq(type, "radio"))) {
        if (n->checked) {
            if (ieq(type, "radio")) cv_round(c, x + b->w / 4, y + b->h / 4, b->w / 2, b->h / 2, b->w / 4, 0xFF3366CC);
            else for (int i = 0; i < 9; ++i) { float q = (float)i; cv_fill(c, x + 3 + (q < 3 ? q : q), y + (q < 3 ? 6 + q : 11 - q), 2, 2, 0xFF3366CC); }
        }
        if (focus) round_ring(c, x - 2, y - 2, b->w + 4, b->h + 4, 3, 1, 0xFF3366CC);
        return;
    }
    if (type && n->tag == T_input && (ieq(type, "submit") || ieq(type, "button") || ieq(type, "reset"))) {
        const char *v = attr(n, "value");
        if (!v) v = ieq(type, "submit") ? "Absenden" : ieq(type, "reset") ? "Zur\xC3\xBC" "cksetzen" : "";
        float w = font_width(s, v, (int)strlen(v));
        cv_text(&k, s, cx + fmax2((cw - w) / 2, 0), base, v, (int)strlen(v), col);
        return;
    }
    if (n->tag == T_select) {
        Buf t = {0};
        if (n->picked) trim_label(n->picked, &t);
        Canvas kk = k;
        kk.x1 = kk.x1 - 16;
        if (t.p) cv_text(&kk, s, cx, base, t.p, (int)t.len, col);
        for (int i = 0; i < 4; ++i) cv_fill(c, x + b->w - 15 + (float)i, y + b->h / 2 - 2 + (float)i, (float)(8 - 2 * i), 1, 0xFF54595D);
        buf_free(&t);
        if (focus) round_ring(c, x - 1, y - 1, b->w + 2, b->h + 2, 3, 2, 0xFF3366CC);
        return;
    }
    const char *v = control_text(n, &hint);
    if (n->tag == T_textarea && !n->value) v = n->first && n->first->is_text ? n->first->text : "";
    if (n->tag == T_textarea) {
        float lh = s->font_px * 1.25f, ty = cy + a;
        int pos = 0;
        const char *p = v;
        float caret_x = cx, caret_y = cy;
        for (;;) { /* hard line breaks plus wrapping at the box width */
            int len = 0, last = 0;
            float w = 0;
            while (p[len] && p[len] != '\n') {
                const char *q = p + len;
                utf8_next(&q, p + strlen(p));
                float g = font_width(s, p + len, (int)(q - p - len));
                if (w + g > cw && len) break;
                w += g;
                len = (int)(q - p);
                if (p[len - 1] == ' ') last = len;
            }
            if (p[len] && p[len] != '\n' && last) len = last;
            cv_text(&k, s, cx, ty, p, len, col);
            if (focus && g_caret >= pos && g_caret <= pos + len) { caret_x = cx + font_width(s, p, g_caret - pos); caret_y = ty - a; }
            pos += len;
            p += len;
            if (*p == '\n') { ++p; ++pos; }
            else if (!*p) break;
            ty += lh;
        }
        if (focus) { cv_fill(&k, caret_x, caret_y, 1, s->font_px * 1.2f, 0xFF000000); round_ring(c, x - 1, y - 1, b->w + 2, b->h + 2, 3, 2, 0xFF3366CC); }
        return;
    }
    Buf stars = {0};
    int caret = g_caret;
    if (type && ieq(type, "password")) {
        int k2 = 0, i = 0;
        for (const char *p = v; *p; ++i) { if ((int)(p - v) == g_caret) k2 = i; utf8_next(&p, v + strlen(v)); buf_str(&stars, "\xE2\x80\xA2"); }
        if (g_caret >= (int)strlen(v)) k2 = i;
        caret = k2 * 3;
        v = stars.p ? stars.p : "";
    }
    if (*v) {
        float cp = focus ? font_width(s, v, caret) : 0, shift = cp > cw - 2 ? cp - cw + 2 : 0;
        cv_text(&k, s, cx - shift, base, v, (int)strlen(v), col);
        if (focus) cv_fill(&k, cx + cp - shift, base - a, 1, a + d, 0xFF000000);
    } else {
        if (hint) cv_text(&k, s, cx, base, hint, (int)strlen(hint), 0xFF72777D);
        if (focus) cv_fill(&k, cx, base - a, 1, a + d, 0xFF000000);
    }
    buf_free(&stars);
    if (focus) round_ring(c, x - 1, y - 1, b->w + 2, b->h + 2, 3, 2, 0xFF3366CC);
}

static void paint_replaced(const Canvas *c, const Box *b, float x, float y, float op)
{
    Node *n = b->node;
    const Style *s = b->st;
    if (s->hidden) return;
    background(c, s, x, y, b->w, b->h, op);
    borders(c, s, x, y, b->w, b->h, op, 1, 1);
    float cx = x + b->p[3] + s->bw[3], cy = y + b->p[0] + s->bw[0], cw = b->w - b->p[1] - b->p[3] - s->bw[1] - s->bw[3], ch = b->h - b->p[0] - b->p[2] - s->bw[0] - s->bw[2];
    if (n->img && n->img->state == 1) { cv_image(c, n->img, cx, cy, cw, ch, op); return; }
    if (n->tag == T_input || n->tag == T_select || n->tag == T_textarea) { paint_control(c, b, x, y, op); return; }
    if (n->tag == T_img && cw > 3 && ch > 3) {
        const char *alt = attr(n, "alt");
        int waiting = n->img && n->img->state == 0;
        if (cw >= 16 && ch >= 16 && (waiting || (alt && *alt))) round_ring(c, cx, cy, cw, ch, 0, 1, fade(0xFFC8CCD1, op));
        if (alt && *alt && !waiting) {
            Canvas k = clip_to(c, cx + 2, cy, cw - 4, ch);
            float a, d;
            font_metrics(s, &a, &d);
            cv_text(&k, s, cx + 4, cy + fmin2((ch - a - d) / 2, 4) + a, alt, (int)strlen(alt), fade(0xFF54595D, op));
        }
    } else if ((n->tag == T_video || n->tag == T_audio || n->tag == T_iframe || n->tag == T_embed || n->tag == T_canvas) && cw > 60 && ch > 16) {
        static const char *const what[] = { "Video", "Audio", "Eingebettete Seite", "Interaktiver Inhalt" };
        const char *t = what[n->tag == T_video ? 0 : n->tag == T_audio ? 1 : n->tag == T_canvas ? 3 : 2];
        Canvas k = clip_to(c, cx, cy, cw, ch);
        if (n->tag == T_canvas && n->canvas_px && n->canvas_w && n->canvas_h) {
            for (int py = 0; py < (int)ch; ++py) {
                int sy = py * (int)n->canvas_h / (int)ch;
                for (int px = 0; px < (int)cw; ++px) {
                    int sx = px * (int)n->canvas_w / (int)cw;
                    uint32_t col = n->canvas_px[(size_t)sy * n->canvas_w + sx];
                    if (col) cv_fill(c, cx + px, cy + py, 1, 1, fade(col, op));
                }
            }
        } else {
            cv_fill(c, cx, cy, cw, ch, fade(0xFFEAECF0, op));
            float w = font_width(s, t, (int)strlen(t));
            cv_text(&k, s, cx + fmax2((cw - w) / 2, 2), cy + ch / 2 + s->font_px * 0.35f, t, (int)strlen(t), fade(0xFF54595D, op));
        }
    }
}

static void paint_atomic(const Canvas *c, Box *b, float x, float y, float op);

static int off_screen(const Canvas *c, const Box *b, float y) { return y + b->vy1 < (float)c->y0 - 40 || y + b->vy0 > (float)c->y1 + 40; }

static int atomic(const Box *b)
{
    int d = b->st->display;
    return b->kind == B_REPLACED || b->atom || b->st->flt || b->st->overflow == OV_HIDDEN || b->st->opacity < 0.999f ||
           d == D_FLEX || d == D_INLINE_FLEX || d == D_GRID || d == D_CELL;
}

static const Node *g_canvas_node;    /* its background covers the whole page already */

static void own_background(const Canvas *c, const Box *b, float x, float y, float op)
{
    if (b->st->hidden || b->kind == B_INLINE || !b->parent) return;
    if (b->node != g_canvas_node) background(c, b->st, x, y, b->w, b->h, op);
    borders(c, b->st, x, y, b->w, b->h, op, 1, 1);
}

/* Backgrounds of row groups and rows go below all cells, because cells can span rows */
static void row_backgrounds(const Canvas *c, const Box *b, float x, float y, float op)
{
    for (const Box *q = b->first; q; q = q->next) {
        if (q->kind != B_BLOCK || (q->st->display != D_ROW_GROUP && q->st->display != D_ROW) || positioned(q)) continue;
        if (off_screen(c, q, y + q->y)) continue;
        if (!q->st->hidden) background(c, q->st, x + q->x, y + q->y, q->w, q->h, op);
        if (q->st->display == D_ROW_GROUP) row_backgrounds(c, q, x + q->x, y + q->y, op);
    }
}

/* Phases inside one flow: 0 backgrounds of blocks, 1 floats, 2 text and inline boxes */
static void paint_flow(const Canvas *c, Box *b, float x, float y, float op, int phase)
{
    if (off_screen(c, b, y)) return;
    if (b->inl_ctx) {
        if (phase == 1) {
            for (Box *q = b->first; q; ) { /* floats may sit inside of inline wrappers */
                if (q->kind == B_INLINE && q->first) { q = q->first; continue; }
                if (q->kind != B_TEXT && q->kind != B_BREAK && q->st->flt && !positioned(q)) paint_atomic(c, q, x + q->x, y + q->y, op);
                while (q && q != b && !q->next) q = q->parent;
                if (!q || q == b) break;
                q = q->next;
            }
            return;
        }
        if (phase != 2) return;
        for (const Frag *f = b->frags; f; f = f->next) {
            const Style *s = f->box->st;
            if (!f->t && !f->deco_box && f->box->kind != B_INLINE) { if (!positioned(f->box)) paint_atomic(c, f->box, x + f->box->x, y + f->box->y, op); continue; }
            if (y + f->y > (float)c->y1 || y + f->y + f->h < (float)c->y0 || s->hidden) continue;
            float o = op;
            for (const Box *p = f->box->kind == B_TEXT ? f->box->parent : f->box; p && p != b; p = p->parent) o *= p->st->opacity;
            if (o <= 0.01f) continue;
            if (f->deco_box) {
                background(c, s, x + f->x, y + f->y, f->w, f->h, o);
                borders(c, s, x + f->x, y + f->y, f->w, f->h, o, f->edge_l, f->edge_r);
            } else if (f->t) {
                for (const Shadow *q = s->text_shadow; q; q = q->next) { /* soft shadows: a few faint copies */
                    int k = q->blur > 1.5f ? 2 : 0;
                    uint32_t col = fade(q->c, o * (k ? 0.22f : 1));
                    float d = q->blur * 0.35f;
                    for (int i = -k; i <= k; ++i) cv_text(c, s, x + f->x + q->x + (i == -2 || i == 2 ? (float)i * d / 2 : 0), y + f->base + q->y + (i == -1 || i == 1 ? (float)i * d : 0), f->t, f->len, col);
                }
                cv_text(c, s, x + f->x, y + f->base, f->t, f->len, fade(s->color, o));
                decorate(c, f->box, f, x, y, o);
            }
        }
        return;
    }
    int table = b->st->display == D_TABLE || b->st->display == D_INLINE_TABLE;
    if (table && phase == 0) row_backgrounds(c, b, x, y, op);
    for (Box *q = b->first; q; q = q->next) {
        if (q->kind == B_TEXT || q->kind == B_BREAK || positioned(q)) continue;
        float qx = x + q->x, qy = y + q->y;
        if (off_screen(c, q, qy)) continue;
        if (q->st->flt) { if (phase == 1) paint_atomic(c, q, qx, qy, op); continue; }
        if (atomic(q)) { if (phase == 0) paint_atomic(c, q, qx, qy, op); continue; }
        if (phase == 0 && q->st->display != D_ROW && q->st->display != D_ROW_GROUP) own_background(c, q, qx, qy, op);
        if (phase == 2 && q->marker && !q->st->hidden) {
            float w = font_width(q->st, q->marker, (int)strlen(q->marker));
            cv_text(c, q->st, qx - w - 7, qy + q->mark_base, q->marker, (int)strlen(q->marker), fade(q->st->color, op));
        }
        paint_flow(c, q, qx, qy, op, phase);
    }
}

static void paint_atomic(const Canvas *c, Box *b, float x, float y, float op)
{
    op *= b->st->opacity;
    if (op <= 0.01f || off_screen(c, b, y)) return;
    if (b->kind == B_REPLACED) { paint_replaced(c, b, x, y, op); return; }
    own_background(c, b, x, y, op);
    if (b->marker && !b->st->hidden) {
        float w = font_width(b->st, b->marker, (int)strlen(b->marker));
        cv_text(c, b->st, x - w - 7, y + b->mark_base, b->marker, (int)strlen(b->marker), fade(b->st->color, op));
    }
    Canvas k = *c;
    if (b->st->overflow == OV_HIDDEN) {
        k = clip_to(c, x + b->st->bw[3], y + b->st->bw[0], b->w - b->st->bw[1] - b->st->bw[3], b->h - b->st->bw[0] - b->st->bw[2]);
        if (k.x0 >= k.x1 || k.y0 >= k.y1) return;
    }
    for (int phase = 0; phase < 3; ++phase) paint_flow(&k, b, x, y, op, phase);
}

int g_hide_overlays;
static float g_scroll;

/* Without JavaScript nobody can close cookie walls and modal dialogs: leave them out */
static int suppressed(const Box *b) { return g_hide_overlays && b->st->position == POS_FIXED && b->w * b->h > g_vw * g_vh * 0.3f; }

static int fixed_to_view(const Box *b)
{
    for (const Box *p = b->parent; p; p = p->parent) if (p->st->position == POS_FIXED && p->kind == B_BLOCK) return 0; /* moves with it */
    return b->st->inset[0].kind == L_LEN || b->st->inset[2].kind == L_LEN;
}

/* Collects positioned boxes in tree order; clip = clip of the containing block */
static void gather(Layers *l, Box *b, float x, float y, float op, int z, const Canvas *clip, const Canvas *pclip)
{
    for (Box *q = b->first; q; q = q->next) {
        if (q->kind == B_TEXT || q->kind == B_BREAK) continue;
        float qx = x + q->x, qy = y + q->y, o = op * q->st->opacity;
        int qz = z;
        const Canvas *use = q->st->position >= POS_ABSOLUTE ? pclip : clip;
        Canvas mine = *use, *pc = (Canvas *)pclip;
        if (suppressed(q) || o <= 0.01f) continue;
        if (q->st->position == POS_FIXED && fixed_to_view(q)) qy += g_scroll; /* stays in place while the page moves */
        if (q->st->overflow == OV_HIDDEN && q->kind == B_BLOCK) mine = clip_to(use, qx + q->st->bw[3], qy + q->st->bw[0], q->w - q->st->bw[1] - q->st->bw[3], q->h - q->st->bw[0] - q->st->bw[2]);
        if (positioned(q)) {
            if (q->st->has_z) qz = z + q->st->z;
            if (l->n == l->cap) {
                l->cap = l->cap ? l->cap * 2 : 64;
                l->v = (Layer *)realloc(l->v, (size_t)l->cap * sizeof(Layer));
                if (!l->v) { l->n = l->cap = 0; return; }
            }
            l->v[l->n] = (Layer){ q, qx, qy, op, qz, l->n, *use };
            ++l->n;
            pc = &mine;
        }
        gather(l, q, qx, qy, o, qz, &mine, pc);
    }
}

static int by_z(const void *a, const void *b)
{
    const Layer *x = (const Layer *)a, *y = (const Layer *)b;
    return x->z != y->z ? (x->z < y->z ? -1 : 1) : x->seq - y->seq;
}

static Layer **layers(Layers *l, Box *root, float x, float y, const Canvas *c)
{
    gather(l, root, x, y, 1, 0, c, c);
    Layer **p = (Layer **)xmalloc((size_t)(l->n + 1) * sizeof(Layer *));
    for (int i = 0; i < l->n; ++i) p[i] = &l->v[i];
    sort_ptrs((void **)p, l->n, by_z);
    return p;
}

void paint_page(const Canvas *c, Box *root, float ox, float oy, Node *focus, int caret, float vw, float vh)
{
    g_focus = focus;
    g_caret = caret;
    g_vw = vw;
    g_vh = vh;
    g_scroll = -oy;
    /* The canvas takes the background of <html>, else of <body> */
    const Style *bg = root->st;
    Node *html = root->node;
    if (!(html->style->bg >> 24) && !html->style->bg_img && !html->style->grads)
        for (Node *n = html->first; n; n = n->next) if (n->tag == T_body && n->style) bg = n->style;
    g_canvas_node = html;
    for (Node *n = html->first; n; n = n->next) if (n->tag == T_body && n->style == bg && bg != root->st) g_canvas_node = n;
    if (bg == root->st) bg = html->style;
    span(c, c->x0, c->y0, c->x1, c->y1, 0xFFFFFFFFu);
    Style page = *bg;
    page.radius = 0;
    page.shadow = 0;
    page.mask_url = 0;
    background(c, &page, ox, oy, fmax2(root->w, vw), fmax2(root->vy1, vh), 1);

    Layers l = {0};
    Layer **v = layers(&l, root, ox, oy, c);
    int i = 0;
    for (; i < l.n && v[i]->z < 0; ++i) paint_atomic(&v[i]->clip, v[i]->b, v[i]->x, v[i]->y, v[i]->op);
    for (int phase = 0; phase < 3; ++phase) paint_flow(c, root, ox, oy, 1, phase);
    for (; i < l.n; ++i) paint_atomic(&v[i]->clip, v[i]->b, v[i]->x, v[i]->y, v[i]->op);
    free(v);
    free(l.v);
}

/* ===================== Hit testing ===================== */

static Node *hit_flow(const Box *b, float x, float y) /* x, y relative to b */
{
    Node *r = 0;
    if (y < b->vy0 || y > b->vy1) return 0;
    if (b->st->overflow == OV_HIDDEN && (x < 0 || y < 0 || x > b->w || y > b->h)) return 0;
    if (b->kind != B_INLINE && b->parent && x >= 0 && y >= 0 && x < b->w && y < b->h && !b->st->hidden) r = b->node;
    for (const Frag *f = b->frags; f; f = f->next) {
        if (x < f->x || y < f->y || x >= f->x + f->w || y >= f->y + f->h || f->box->st->hidden) continue;
        if (!f->t && !f->deco_box) { if (!positioned(f->box)) { Node *h = hit_flow(f->box, x - f->box->x, y - f->box->y); if (h) r = h; } }
        else r = f->box->node;
    }
    for (const Box *q = b->first; q; q = q->next) {
        if (q->kind == B_TEXT || q->kind == B_BREAK || positioned(q) || (b->inl_ctx && q->atom)) continue;
        Node *h = hit_flow(q, x - q->x, y - q->y);
        if (h) r = h;
    }
    return r;
}

Node *hit_test(Box *root, float x, float y, float scroll)
{
    g_scroll = scroll;
    Layers l = {0};
    Canvas all = { 0, 0, -30000, -30000, 30000, 30000 };
    Layer **v = layers(&l, root, 0, 0, &all);
    Node *r = 0;
    for (int i = l.n - 1; i >= 0 && !r; --i) if (v[i]->z >= 0) r = hit_flow(v[i]->b, x - v[i]->x, y - v[i]->y);
    if (!r) r = hit_flow(root, x, y);
    free(v);
    free(l.v);
    return r;
}

Box *find_box(Box *b, const Node *n, float *x, float *y)
{
    float ax = 0, ay = 0;
    Box *q = b;
    while (q) { /* depth-first with running offsets */
        if (q->node == n && q->kind != B_TEXT) {
            if (q->kind == B_INLINE) { /* position of its first fragment */
                Box *p = q;
                while (p && !p->inl_ctx) p = p->parent;
                float fx = 0, fy = 0;
                int found = 0;
                for (const Frag *f = p ? p->frags : 0; f && !found; f = f->next)
                    for (const Box *t = f->box; t && t != p && !found; t = t->parent) if (t == q) { fx = f->x; fy = f->y; found = 1; }
                *x = ax + fx;
                *y = ay + fy;
                return q;
            }
            *x = ax;
            *y = ay;
            return q;
        }
        if (q->first) { q = q->first; ax += q->x; ay += q->y; continue; }
        while (q && !q->next) { ax -= q->x; ay -= q->y; q = q->parent; if (q == b || !q) return 0; }
        ax -= q->x; ay -= q->y;
        q = q->next;
        ax += q->x; ay += q->y;
    }
    return 0;
}
