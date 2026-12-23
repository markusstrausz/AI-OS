#include "web.h"
#include "math.h"

/* =========================================================================
 * Vector pictures: shapes, paths, strokes, gradients, <use>, clip paths and
 * text. Styles come from the CSS engine. Filters, patterns, masks and
 * animation are left out.
 * ========================================================================= */

float g_zoom = 1;

struct SvgDoc { Arena a; Doc doc; };

typedef struct { float a, b, c, d, e, f; } Mat;
static const Mat UNIT = { 1, 0, 0, 1, 0, 0 };

static Mat mul(Mat p, Mat q) /* first q, then p */
{
    return (Mat){ p.a * q.a + p.c * q.b, p.b * q.a + p.d * q.b, p.a * q.c + p.c * q.d, p.b * q.c + p.d * q.d,
                  p.a * q.e + p.c * q.f + p.e, p.b * q.e + p.d * q.f + p.f };
}
static int invert(Mat m, Mat *o)
{
    float det = m.a * m.d - m.b * m.c;
    if (!(fabs(det) > 1e-12)) return 0;
    *o = (Mat){ m.d / det, -m.b / det, -m.c / det, m.a / det, (m.c * m.f - m.d * m.e) / det, (m.b * m.e - m.a * m.f) / det };
    return 1;
}

/* --- Flattened outlines --- */
typedef struct { float x, y; } Pt;
typedef struct { int first, n; uint8_t closed; } Sub;
typedef struct {
    Pt  *p; int n, cap;
    Sub *s; int ns, scap;
    Mat  m;                     /* user space -> pixels, applied while flattening */
    Pt   cur;                   /* user space */
    int  bad;
} Path;

#define MAX_PTS 400000

static void path_free(Path *p) { free(p->p); free(p->s); memset(p, 0, sizeof(*p)); }

static void add_pt(Path *p, float x, float y)
{
    if (p->n >= MAX_PTS || !p->ns) { p->bad = 1; return; }
    if (p->n == p->cap) {
        p->cap = p->cap ? p->cap * 2 : 128;
        p->p = (Pt *)realloc(p->p, (size_t)p->cap * sizeof(Pt));
        if (!p->p) { p->n = p->cap = 0; p->bad = 1; return; }
    }
    float px = p->m.a * x + p->m.c * y + p->m.e, py = p->m.b * x + p->m.d * y + p->m.f;
    if (!(px > -1e6f && px < 1e6f)) px = px > 0 ? 1e6f : -1e6f; /* also catches NaN */
    if (!(py > -1e6f && py < 1e6f)) py = py > 0 ? 1e6f : -1e6f;
    p->p[p->n++] = (Pt){ px, py };
    p->s[p->ns - 1].n++;
}

static void move_to(Path *p, float x, float y)
{
    if (p->ns == p->scap) {
        p->scap = p->scap ? p->scap * 2 : 16;
        p->s = (Sub *)realloc(p->s, (size_t)p->scap * sizeof(Sub));
        if (!p->s) { p->ns = p->scap = 0; p->bad = 1; return; }
    }
    p->s[p->ns++] = (Sub){ p->n, 0, 0 };
    p->cur = (Pt){ x, y };
    add_pt(p, x, y);
}
static void line_to(Path *p, float x, float y) { if (!p->ns) { move_to(p, x, y); return; } p->cur = (Pt){ x, y }; add_pt(p, x, y); }
static void close_path(Path *p) { if (p->ns) p->s[p->ns - 1].closed = 1; }

static float unit_of(Mat m) { return (float)sqrt(fabs(m.a * m.d - m.b * m.c)); }

static int pieces(const Path *p, float len) /* number of straight pieces for a curve of this length */
{
    float n = (float)sqrt(len * unit_of(p->m)) * 1.2f + 2;
    return n < 64 ? (int)n : 64;
}

static float dist(float x, float y) { return (float)sqrt(x * x + y * y); }

static void cubic_to(Path *p, float x1, float y1, float x2, float y2, float x, float y)
{
    Pt c = p->cur;
    int n = pieces(p, dist(x1 - c.x, y1 - c.y) + dist(x2 - x1, y2 - y1) + dist(x - x2, y - y2));
    for (int i = 1; i < n; ++i) {
        float t = (float)i / (float)n, u = 1 - t, a = u * u * u, b = 3 * u * u * t, d = 3 * u * t * t, e = t * t * t;
        add_pt(p, a * c.x + b * x1 + d * x2 + e * x, a * c.y + b * y1 + d * y2 + e * y);
    }
    line_to(p, x, y);
}
static void quad_to(Path *p, float x1, float y1, float x, float y)
{
    Pt c = p->cur;
    cubic_to(p, c.x + (x1 - c.x) * 2 / 3, c.y + (y1 - c.y) * 2 / 3, x + (x1 - x) * 2 / 3, y + (y1 - y) * 2 / 3, x, y);
}

static void arc_to(Path *p, float rx, float ry, float rot, int large, int sweep, float x, float y)
{
    Pt c = p->cur;
    rx = (float)fabs(rx);
    ry = (float)fabs(ry);
    if (rx < 1e-6f || ry < 1e-6f || (c.x == x && c.y == y)) { line_to(p, x, y); return; }
    float r = rot * (float)M_PI / 180, cs = (float)cos(r), sn = (float)sin(r);
    float dx = (c.x - x) / 2, dy = (c.y - y) / 2, x1 = cs * dx + sn * dy, y1 = -sn * dx + cs * dy;
    float l = x1 * x1 / (rx * rx) + y1 * y1 / (ry * ry);
    if (l > 1) { l = (float)sqrt(l); rx *= l; ry *= l; }
    float num = rx * rx * ry * ry - rx * rx * y1 * y1 - ry * ry * x1 * x1, den = rx * rx * y1 * y1 + ry * ry * x1 * x1;
    float k = num > 0 && den > 0 ? (float)sqrt(num / den) : 0;
    if (large == sweep) k = -k;
    float cx1 = k * rx * y1 / ry, cy1 = -k * ry * x1 / rx, cx = cs * cx1 - sn * cy1 + (c.x + x) / 2, cy = sn * cx1 + cs * cy1 + (c.y + y) / 2;
    float t0 = (float)atan2((y1 - cy1) / ry, (x1 - cx1) / rx), t1 = (float)atan2((-y1 - cy1) / ry, (-x1 - cx1) / rx), d = t1 - t0;
    if (sweep && d < 0) d += 2 * (float)M_PI;
    if (!sweep && d > 0) d -= 2 * (float)M_PI;
    int n = pieces(p, fmax2(rx, ry) * (float)fabs(d)) + 2;
    for (int i = 1; i < n; ++i) {
        float t = t0 + d * (float)i / (float)n, ex = rx * (float)cos(t), ey = ry * (float)sin(t);
        add_pt(p, cx + cs * ex - sn * ey, cy + sn * ex + cs * ey);
    }
    line_to(p, x, y);
}

static void ellipse(Path *p, float cx, float cy, float rx, float ry)
{
    move_to(p, cx + rx, cy);
    arc_to(p, rx, ry, 0, 0, 1, cx, cy + ry);
    arc_to(p, rx, ry, 0, 0, 1, cx - rx, cy);
    arc_to(p, rx, ry, 0, 0, 1, cx, cy - ry);
    arc_to(p, rx, ry, 0, 0, 1, cx + rx, cy);
    close_path(p);
}

static int num(const char **s, float *o)
{
    const char *p = *s;
    while (is_ws(*p) || *p == ',') ++p;
    const char *q = p;
    double v = num_parse(&p);
    if (p == q) return 0;
    if (*p == '.' && !is_digit(p[1])) ++p; /* "5." */
    *s = p;
    *o = (float)v;
    return 1;
}
static int flag(const char **s, int *o)
{
    const char *p = *s;
    while (is_ws(*p) || *p == ',') ++p;
    if (*p != '0' && *p != '1') return 0;
    *o = *p == '1';
    *s = p + 1;
    return 1;
}

static void path_data(Path *p, const char *s)
{
    char cmd = 0;
    float v[6];
    Pt start = { 0, 0 }, ctl = { 0, 0 };
    char last = 0;
    int fresh = 1; /* the next drawing command opens a new contour */
    while (*s && !p->bad) {
        while (is_ws(*s) || *s == ',') ++s;
        if (!*s) break;
        int implicit = 1;
        if (lc(*s) >= 'a' && lc(*s) <= 'z') { cmd = *s++; implicit = 0; }
        if (!cmd) return;
        int rel = cmd >= 'a', c = lc(cmd);
        float ox = rel ? p->cur.x : 0, oy = rel ? p->cur.y : 0;
        if (c == 'z') {
            if (implicit) return;
            close_path(p);
            p->cur = start;
            fresh = 1;
            last = 'z';
            continue;
        }
        int need = c == 'h' || c == 'v' ? 1 : c == 'm' || c == 'l' || c == 't' ? 2 : c == 's' || c == 'q' ? 4 : c == 'c' ? 6 : c == 'a' ? 3 : 0, i;
        if (!need) return;
        for (i = 0; i < need; ++i) if (!num(&s, &v[i])) return;
        if (c == 'm') {
            move_to(p, ox + v[0], oy + v[1]);
            start = p->cur;
            fresh = 0;
            cmd = rel ? 'l' : 'L'; /* further pairs are lines */
            last = 'm';
            continue;
        }
        if (fresh) { Pt k = p->cur; move_to(p, k.x, k.y); start = k; fresh = 0; }
        Pt k = p->cur;
        Pt refl = { 2 * k.x - ctl.x, 2 * k.y - ctl.y };
        switch (c) {
            case 'l': line_to(p, ox + v[0], oy + v[1]); break;
            case 'h': line_to(p, ox + v[0], k.y); break;
            case 'v': line_to(p, k.x, oy + v[0]); break;
            case 'c': ctl = (Pt){ ox + v[2], oy + v[3] }; cubic_to(p, ox + v[0], oy + v[1], ctl.x, ctl.y, ox + v[4], oy + v[5]); break;
            case 's':
                if (last != 'c' && last != 's') refl = k;
                ctl = (Pt){ ox + v[0], oy + v[1] };
                cubic_to(p, refl.x, refl.y, ctl.x, ctl.y, ox + v[2], oy + v[3]);
                break;
            case 'q': ctl = (Pt){ ox + v[0], oy + v[1] }; quad_to(p, ctl.x, ctl.y, ox + v[2], oy + v[3]); break;
            case 't': if (last != 'q' && last != 't') refl = k; ctl = refl; quad_to(p, ctl.x, ctl.y, ox + v[0], oy + v[1]); break;
            case 'a': {
                int fa, fs;
                if (!flag(&s, &fa) || !flag(&s, &fs) || !num(&s, &v[3]) || !num(&s, &v[4])) return;
                arc_to(p, v[0], v[1], v[2], fa, fs, ox + v[3], oy + v[4]);
                break;
            }
            default: break;
        }
        last = (char)c;
    }
}

typedef struct { Path *p; float x, y; } TextSink;
static void glyph_piece(void *arg, int kind, const float *v)
{
    TextSink *t = (TextSink *)arg;
    float x = t->x, y = t->y;
    if (kind == 0) move_to(t->p, x + v[0], y + v[1]);
    else if (kind == 1) line_to(t->p, x + v[0], y + v[1]);
    else if (kind == 2) quad_to(t->p, x + v[0], y + v[1], x + v[2], y + v[3]);
    else cubic_to(t->p, x + v[0], y + v[1], x + v[2], y + v[3], x + v[4], y + v[5]);
}

/* --- Rasteriser: sub-scanlines with exact horizontal coverage --- */
typedef struct { int w, h; uint32_t *px; /* premultiplied */ uint8_t *clip; } Surf;
typedef struct { float x0, y0, x1, y1; int dir; } Edge;

typedef struct {
    int       kind;                 /* 0 colour, 1 linear, 2 radial */
    uint32_t  color;
    float     op;
    Mat       inv;                  /* pixels -> gradient space */
    float     x1, y1, dx, dy, len2; /* linear */
    float     fx, fy, r;            /* radial */
    int       n, spread;            /* spread: 0 pad, 1 reflect, 2 repeat */
    float     pos[24];
    uint32_t  col[24];
} Ink;

static uint32_t mix(uint32_t a, uint32_t b, float t)
{
    uint32_t r = 0;
    for (int s = 0; s < 32; s += 8) {
        float x = (float)((a >> s) & 255u), y = (float)((b >> s) & 255u);
        r |= (uint32_t)(x + (y - x) * t + 0.5f) << s;
    }
    return r;
}

static uint32_t ink_at(const Ink *k, float x, float y)
{
    if (!k->kind) return k->color;
    float gx = k->inv.a * x + k->inv.c * y + k->inv.e, gy = k->inv.b * x + k->inv.d * y + k->inv.f, t;
    if (k->kind == 1) t = k->len2 > 0 ? ((gx - k->x1) * k->dx + (gy - k->y1) * k->dy) / k->len2 : 1;
    else {
        float dx = gx - k->fx, dy = gy - k->fy, cx = k->x1 - k->fx, cy = k->y1 - k->fy;
        float a = k->r * k->r - cx * cx - cy * cy, b = dx * cx + dy * cy, d = dx * dx + dy * dy;
        /* the circle around focus + t (centre - focus) with radius t r that goes through the point */
        t = a > 1e-6f ? (-b + (float)sqrt(fmax2(b * b + a * d, 0))) / a : 1;
    }
    if (!(t > -1e6f && t < 1e6f)) t = 1;
    if (k->spread) {
        float f = (float)floor(t);
        int odd = ((int)f) & 1;
        t -= f;
        if (k->spread == 1 && odd) t = 1 - t;
    }
    if (t <= k->pos[0]) return k->col[0];
    for (int i = 1; i < k->n; ++i)
        if (t <= k->pos[i]) return k->pos[i] > k->pos[i - 1] ? mix(k->col[i - 1], k->col[i], (t - k->pos[i - 1]) / (k->pos[i] - k->pos[i - 1])) : k->col[i];
    return k->col[k->n - 1];
}

static void over(uint32_t *d, uint32_t c, float cov) /* c: straight ARGB */
{
    uint32_t a = (uint32_t)((float)(c >> 24) * cov + 0.5f);
    if (!a) return;
    uint32_t r = ((c >> 16) & 255u) * a / 255u, g = ((c >> 8) & 255u) * a / 255u, b = (c & 255u) * a / 255u, i = 255u - a, o = *d;
    *d = ((a + (o >> 24) * i / 255u) << 24) | ((r + ((o >> 16) & 255u) * i / 255u) << 16) | ((g + ((o >> 8) & 255u) * i / 255u) << 8) | (b + (o & 255u) * i / 255u);
}

static int by_top(const void *a, const void *b)
{
    float x = ((const Edge *)a)->y0, y = ((const Edge *)b)->y0;
    return x < y ? -1 : x > y;
}

typedef struct { float x; int dir; } Cross;

/* Fills the outline with ink, or, if mask is given, writes its coverage there */
static void fill(Surf *s, const Path *p, int evenodd, const Ink *ink, uint8_t *mask)
{
    if (p->n < 2 || p->bad) return;
    Edge *e = (Edge *)xmalloc((size_t)(p->n + p->ns) * sizeof(Edge));
    int ne = 0;
    float top = 1e9f, bot = -1e9f, left = 1e9f, right = -1e9f;
    for (int i = 0; i < p->ns; ++i) {
        const Sub *u = &p->s[i];
        for (int k = 0; k < u->n; ++k) {
            Pt a = p->p[u->first + k], b = p->p[u->first + (k + 1 < u->n ? k + 1 : 0)];
            left = fmin2(left, a.x);
            right = fmax2(right, a.x);
            if (a.y == b.y) continue;
            if (a.y < b.y) e[ne++] = (Edge){ a.x, a.y, b.x, b.y, 1 }; else e[ne++] = (Edge){ b.x, b.y, a.x, a.y, -1 };
            top = fmin2(top, e[ne - 1].y0);
            bot = fmax2(bot, e[ne - 1].y1);
        }
    }
    int y0 = (int)fmax2((float)floor(top), 0), y1 = (int)fmin2((float)ceil(bot), (float)s->h);
    int x0 = (int)fmax2((float)floor(left), 0), x1 = (int)fmin2((float)ceil(right), (float)s->w);
    if (!ne || y0 >= y1 || x0 >= x1) { free(e); return; }
    if (ne > 1) {
        void **v = (void **)xmalloc((size_t)ne * sizeof(void *));
        Edge *t = (Edge *)xmalloc((size_t)ne * sizeof(Edge));
        for (int i = 0; i < ne; ++i) v[i] = &e[i];
        sort_ptrs(v, ne, by_top);
        for (int i = 0; i < ne; ++i) t[i] = *(Edge *)v[i];
        free(v);
        free(e);
        e = t;
    }
    int sub = s->h <= 400 ? 8 : 4;
    float *cov = (float *)xmalloc((size_t)(s->w + 2) * sizeof(float));
    int *act = (int *)xmalloc((size_t)ne * sizeof(int)), na = 0, next = 0;
    Cross *x = (Cross *)xmalloc((size_t)ne * sizeof(Cross));
    float w = 1.0f / (float)sub;
    for (int y = y0; y < y1; ++y) {
        int any = 0;
        for (int k = 0; k < sub; ++k) {
            float sy = (float)y + ((float)k + 0.5f) * w;
            while (next < ne && e[next].y0 <= sy) act[na++] = next++;
            int nx = 0, keep = 0;
            for (int i = 0; i < na; ++i) {
                const Edge *q = &e[act[i]];
                if (q->y1 <= sy) continue;
                act[keep++] = act[i];
                Cross c = { q->x0 + (q->x1 - q->x0) * (sy - q->y0) / (q->y1 - q->y0), q->dir };
                int j = nx++;
                while (j > 0 && x[j - 1].x > c.x) { x[j] = x[j - 1]; --j; }
                x[j] = c;
            }
            na = keep;
            int wind = 0;
            for (int i = 0; i + 1 < nx; ++i) {
                wind += evenodd ? 1 : x[i].dir;
                if (evenodd ? !(wind & 1) : !wind) continue;
                float a = fmax2(x[i].x, (float)x0), b = fmin2(x[i + 1].x, (float)x1);
                if (b <= a) continue;
                if (!any) { for (int c = x0; c < x1; ++c) cov[c] = 0; any = 1; }
                int ia = (int)a, ib = (int)b;
                if (ia == ib) { cov[ia] += (b - a) * w; continue; }
                cov[ia] += ((float)(ia + 1) - a) * w;
                for (int c = ia + 1; c < ib; ++c) cov[c] += w;
                if (ib < x1) cov[ib] += (b - (float)ib) * w;
            }
        }
        if (!any) continue;
        uint32_t *row = s->px ? s->px + (size_t)y * (size_t)s->w : 0;
        const uint8_t *cl = s->clip ? s->clip + (size_t)y * (size_t)s->w : 0;
        for (int c = x0; c < x1; ++c) {
            float v = fmin2(cov[c], 1);
            if (v < 0.004f) continue;
            if (mask) { uint8_t *m = mask + (size_t)y * (size_t)s->w + c; uint32_t t = (uint32_t)(v * 255 + 0.5f); if (t > *m) *m = (uint8_t)t; continue; }
            if (cl) v *= (float)cl[c] / 255.0f;
            over(&row[c], ink_at(ink, (float)c + 0.5f, (float)y + 0.5f), v * ink->op);
        }
    }
    free(x);
    free(act);
    free(cov);
    free(e);
}

uint8_t *outline_mask(void (*emit)(void *ctx, OutlineFn add, void *arg), void *ctx, int *ox, int *oy, int *ow, int *oh)
{
    Path p;
    memset(&p, 0, sizeof(p));
    p.m = UNIT;
    TextSink t = { &p, 0, 0 };
    emit(ctx, glyph_piece, &t);
    float x0 = 1e9f, y0 = 1e9f, x1 = -1e9f, y1 = -1e9f;
    for (int i = 0; i < p.n; ++i) { x0 = fmin2(x0, p.p[i].x); y0 = fmin2(y0, p.p[i].y); x1 = fmax2(x1, p.p[i].x); y1 = fmax2(y1, p.p[i].y); }
    uint8_t *m = 0;
    *ow = *oh = 0;
    if (p.n > 2 && x1 > x0 && y1 > y0 && x1 - x0 < 1024 && y1 - y0 < 1024) {
        int ix = (int)floor(x0), iy = (int)floor(y0), w = (int)ceil(x1) - ix, h = (int)ceil(y1) - iy;
        for (int i = 0; i < p.n; ++i) { p.p[i].x -= (float)ix; p.p[i].y -= (float)iy; }
        m = (uint8_t *)xmalloc((size_t)w * (size_t)h);
        memset(m, 0, (size_t)w * (size_t)h);
        Surf s = { w, h, 0, 0 };
        fill(&s, &p, 0, 0, m);
        *ox = ix; *oy = iy; *ow = w; *oh = h;
    }
    path_free(&p);
    return m;
}

/* --- Strokes: every segment, joint and end becomes a polygon with the same orientation --- */
static void poly(Path *o, const Pt *v, int n)
{
    float area = 0;
    for (int i = 0; i < n; ++i) { Pt a = v[i], b = v[(i + 1) % n]; area += a.x * b.y - b.x * a.y; }
    if (area == 0) return;
    for (int i = 0; i < n; ++i) { Pt a = v[area > 0 ? i : n - 1 - i]; if (i) line_to(o, a.x, a.y); else move_to(o, a.x, a.y); }
    close_path(o);
}

static void joint(Path *o, Pt p, Pt d0, Pt d1, float r, const SvgStyle *st)
{
    float cr = d0.x * d1.y - d0.y * d1.x, dt = d0.x * d1.x + d0.y * d1.y;
    if (st->join == 1) { if (cr * cr > 1e-4f || dt < 0) ellipse(o, p.x, p.y, r, r); return; }
    if (fabs(cr) < 1e-5f && dt > 0) return;
    float s = cr > 0 ? 1.0f : -1.0f; /* the outer side is opposite to the turn */
    Pt a = { p.x + s * d0.y * r, p.y - s * d0.x * r }, b = { p.x + s * d1.y * r, p.y - s * d1.x * r }, v[4] = { p, a, b };
    float c2 = (1 + dt) / 2; /* cos^2 of half the turning angle = 1 / miter^2 */
    if (st->join == 0 && c2 > 1e-6f && 1 / c2 <= st->miter * st->miter) {
        Pt m = { (a.x + b.x) / 2 - p.x, (a.y + b.y) / 2 - p.y };
        v[2] = (Pt){ p.x + m.x / c2, p.y + m.y / c2 };
        v[3] = b;
        poly(o, v, 4);
    } else poly(o, v, 3);
}

static void cap(Path *o, Pt p, Pt d, float r, int kind) /* d points outwards */
{
    if (kind == 1) ellipse(o, p.x, p.y, r, r);
    else if (kind == 2) {
        Pt v[4] = { { p.x + d.y * r, p.y - d.x * r }, { p.x + d.y * r + d.x * r, p.y - d.x * r + d.y * r },
                    { p.x - d.y * r + d.x * r, p.y + d.x * r + d.y * r }, { p.x - d.y * r, p.y + d.x * r } };
        poly(o, v, 4);
    }
}

static void stroke_line(Path *o, const Pt *p, int n, int closed, float r, const SvgStyle *st)
{
    Pt first = { 0, 0 }, prev = { 0, 0 }, at = p[0];
    int have = 0;
    for (int i = 1; i <= n && !o->bad; ++i) {
        if (i == n && !closed) break;
        Pt b = p[i % n];
        float dx = b.x - at.x, dy = b.y - at.y, l = dist(dx, dy);
        if (l < 1e-4f) continue;
        Pt d = { dx / l, dy / l };
        Pt v[4] = { { at.x + d.y * r, at.y - d.x * r }, { b.x + d.y * r, b.y - d.x * r }, { b.x - d.y * r, b.y + d.x * r }, { at.x - d.y * r, at.y + d.x * r } };
        poly(o, v, 4);
        if (have) joint(o, at, prev, d, r, st);
        else { first = d; have = 1; }
        prev = d;
        at = b;
    }
    if (!have) { /* a dot */
        if (st->cap) { Pt d = { 1, 0 }; cap(o, p[0], d, r, st->cap); if (st->cap == 2) { d.x = -1; cap(o, p[0], d, r, 2); } }
        return;
    }
    if (closed) joint(o, p[0], prev, first, r, st);
    else {
        Pt back = { -first.x, -first.y };
        cap(o, p[0], back, r, st->cap);
        cap(o, at, prev, r, st->cap);
    }
}

static void stroke(Surf *s, const Path *p, const SvgStyle *st, float scale, float width, const Ink *ink)
{
    Path o;
    memset(&o, 0, sizeof(o));
    o.m = UNIT;
    float r = width * scale / 2, op = 1;
    Ink k = *ink;
    if (r <= 0) return;
    if (r < 0.35f) { op = r / 0.35f; r = 0.35f; } /* hairline */
    k.op *= op;
    for (int i = 0; i < p->ns && !o.bad; ++i) {
        const Sub *u = &p->s[i];
        const Pt *v = p->p + u->first;
        if (!u->n) continue;
        if (!st->n_dash) { stroke_line(&o, v, u->n, u->closed, r, st); continue; }
        int nd = st->n_dash & 1 ? st->n_dash * 2 : st->n_dash, di = 0, cnt = 0, budget = 20000;
        float total = 0, left, off;
        for (int q = 0; q < nd; ++q) total += st->dash[q % st->n_dash] * scale;
        if (total < 0.05f) { stroke_line(&o, v, u->n, u->closed, r, st); continue; }
        off = (float)fmod(st->dash_off * scale, total);
        if (off < 0) off += total;
        while (off >= st->dash[di % st->n_dash] * scale && budget--) { off -= st->dash[di % st->n_dash] * scale; di = (di + 1) % nd; }
        left = st->dash[di % st->n_dash] * scale - off;
        Pt *seg = (Pt *)xmalloc((size_t)(u->n + 3) * sizeof(Pt)), at = v[0];
        if (!(di & 1)) seg[cnt++] = at;
        for (int q = 1; q <= u->n && budget > 0; ++q) {
            if (q == u->n && !u->closed) break;
            Pt b = v[q % u->n];
            float l = dist(b.x - at.x, b.y - at.y);
            while (l > left && budget-- > 0) {
                float t = l > 0 ? left / l : 0;
                at = (Pt){ at.x + (b.x - at.x) * t, at.y + (b.y - at.y) * t };
                l -= left;
                if (!(di & 1)) { seg[cnt++] = at; stroke_line(&o, seg, cnt, 0, r, st); cnt = 0; }
                else { cnt = 0; seg[cnt++] = at; }
                di = (di + 1) % nd;
                left = st->dash[di % st->n_dash] * scale;
            }
            left -= l;
            at = b;
            if (!(di & 1)) seg[cnt++] = b;
        }
        if (cnt > 1) stroke_line(&o, seg, cnt, 0, r, st);
        free(seg);
    }
    fill(s, &o, 0, &k, 0);
    path_free(&o);
}

/* --- Document --- */
typedef struct {
    Node *root;
    Surf *s;
    float vw, vh, diag;             /* viewport for percentages */
    int   depth, budget;
    const Style *from, *to;         /* inside <use>: values inherited at the original place, and at <use> */
} Ren;

static Node *by_id(Ren *r, const char *id)
{
    if (!id || !*id) return 0;
    uint32_t h = hash_n(id, strlen(id));
    for (Node *n = r->root; n; n = node_next(n, r->root)) {
        const char *v;
        if (n->id_h == h && (v = attr(n, "id")) != 0 && !strcmp(v, id)) return n;
    }
    return 0;
}

static Mat transform_of(const char *s)
{
    Mat m = UNIT;
    while (s && *s) {
        while (is_ws(*s) || *s == ',') ++s;
        const char *name = s;
        while (*s && *s != '(') ++s;
        if (!*s) break;
        ++s;
        float v[6] = {0};
        int n = 0;
        while (n < 6 && num(&s, &v[n])) { ++n; while (lc(*s) >= 'a' && lc(*s) <= 'z') ++s; } /* deg, px */
        while (*s && *s != ')') ++s;
        if (*s) ++s;
        Mat t = UNIT;
        if (istarts(name, "matrix") && n == 6) t = (Mat){ v[0], v[1], v[2], v[3], v[4], v[5] };
        else if (istarts(name, "translate")) { t.e = v[0]; t.f = v[1]; }
        else if (istarts(name, "scale")) { t.a = v[0]; t.d = n > 1 ? v[1] : v[0]; }
        else if (istarts(name, "rotate")) {
            float a = v[0] * (float)M_PI / 180, c = (float)cos(a), q = (float)sin(a);
            t = (Mat){ c, q, -q, c, v[1] - c * v[1] + q * v[2], v[2] - q * v[1] - c * v[2] };
        } else if (istarts(name, "skewx")) t.c = (float)tan(v[0] * M_PI / 180);
        else if (istarts(name, "skewy")) t.b = (float)tan(v[0] * M_PI / 180);
        m = mul(m, t);
    }
    return m;
}

static float length(const char *v, float base, float def)
{
    const char *p = v;
    if (!v) return def;
    float x;
    if (!num(&p, &x)) return def;
    if (*p == '%') return x * base / 100;
    if (istarts(p, "em") || istarts(p, "rem")) return x * 16;
    if (istarts(p, "pt")) return x * 4 / 3;
    if (istarts(p, "mm")) return x * 3.7795f;
    if (istarts(p, "cm")) return x * 37.795f;
    if (istarts(p, "in")) return x * 96;
    return x;
}

static const char *href(const Node *n) { const char *h = attr(n, "href"); return h ? h : attr(n, "xlink:href"); }

static int is(const Node *n, const char *name) { return !strcmp(n->name, name); }

/* Maps a viewBox into a w x h rectangle */
static Mat view_map(const Node *n, float w, float h, float *vw, float *vh)
{
    const char *vb = attr(n, "viewbox"), *pa = attr(n, "preserveaspectratio");
    float v[4];
    *vw = w;
    *vh = h;
    if (!vb) return UNIT;
    for (int i = 0; i < 4; ++i) if (!num(&vb, &v[i])) return UNIT;
    if (v[2] <= 0 || v[3] <= 0) return UNIT;
    float sx = w / v[2], sy = h / v[3], tx = 0, ty = 0;
    *vw = v[2];
    *vh = v[3];
    if (!pa || !istr(pa, "none")) {
        float k = pa && istr(pa, "slice") ? fmax2(sx, sy) : fmin2(sx, sy);
        float ax = pa && istr(pa, "xmin") ? 0 : pa && istr(pa, "xmax") ? 1 : 0.5f, ay = pa && istr(pa, "ymin") ? 0 : pa && istr(pa, "ymax") ? 1 : 0.5f;
        tx = (w - v[2] * k) * ax;
        ty = (h - v[3] * k) * ay;
        sx = sy = k;
    }
    return (Mat){ sx, 0, 0, sy, tx - v[0] * sx, ty - v[1] * sy };
}

static uint32_t paint_color(const Paint *p, const Style *st) { return p->kind == PAINT_CURRENT ? st->color : p->color; }

/* Returns 0 if nothing is to be painted */
static int make_ink(Ren *r, const Paint *p, const Style *st, float op, Mat m, const Path *shape, Ink *k)
{
    memset(k, 0, sizeof(*k));
    k->op = op;
    if (p->kind == PAINT_NONE || op <= 0) return 0;
    if (p->kind != PAINT_URL) { k->color = paint_color(p, st); return k->color >> 24 != 0; }
    Node *g = by_id(r, p->id);
    int radial = g && is(g, "radialgradient");
    if (!g || (!radial && !is(g, "lineargradient"))) { k->color = p->color; return p->color >> 24 != 0; }

    /* Attributes and stops can come from other gradients */
    const char *a[9] = {0};
    static const char *const names[9] = { "x1", "y1", "x2", "y2", "gradientunits", "gradienttransform", "spreadmethod", "fx", "fy" };
    static const char *const rnames[3] = { "cx", "cy", "r" };
    const Node *stops = 0;
    Node *q = g;
    for (int i = 0; q && i < 6; ++i) {
        for (int j = 0; j < 9; ++j) if (!a[j]) a[j] = attr(q, radial && j < 3 ? rnames[j] : names[j]);
        for (const Node *c = q->first; c && !stops; c = c->next) if (!c->is_text && is(c, "stop")) stops = q;
        const char *h = href(q);
        q = h && *h == '#' ? by_id(r, h + 1) : 0;
    }
    if (!stops) return 0;
    for (const Node *c = stops->first; c && k->n < 24; c = c->next) {
        if (c->is_text || !is(c, "stop") || !c->style) continue;
        static const SvgStyle plain = { .stop = { PAINT_COLOR, 0xFF000000u, 0 }, .stop_op = 1 };
        const SvgStyle *ss = c->style->svg ? c->style->svg : &plain;
        uint32_t col = paint_color(&ss->stop, c->style);
        col = (col & 0xFFFFFFu) | ((uint32_t)((float)(col >> 24) * ss->stop_op) << 24);
        float off = fmin2(fmax2(length(attr(c, "offset"), 1, 0), 0), 1);
        if (k->n && off < k->pos[k->n - 1]) off = k->pos[k->n - 1];
        k->pos[k->n] = off;
        k->col[k->n++] = col;
    }
    if (!k->n) return 0;
    int user = a[4] && ieq(a[4], "userspaceonuse");
    Mat box = UNIT, back;
    float bw = user ? r->vw : 1, bh = user ? r->vh : 1;
    if (!user) { /* bounding box in user space */
        float x0 = 1e9f, y0 = 1e9f, x1 = -1e9f, y1 = -1e9f;
        if (!invert(m, &back)) return 0;
        for (int i = 0; i < shape->n; ++i) {
            Pt v = shape->p[i];
            float x = back.a * v.x + back.c * v.y + back.e, y = back.b * v.x + back.d * v.y + back.f;
            x0 = fmin2(x0, x); y0 = fmin2(y0, y); x1 = fmax2(x1, x); y1 = fmax2(y1, y);
        }
        if (x1 <= x0 || y1 <= y0) { k->color = k->col[k->n - 1]; k->kind = 0; return 1; }
        box = (Mat){ x1 - x0, 0, 0, y1 - y0, x0, y0 };
    }
    Mat full = mul(m, mul(box, transform_of(a[5])));
    if (!invert(full, &k->inv)) { k->color = k->col[k->n - 1]; return 1; }
    k->spread = a[6] && ieq(a[6], "reflect") ? 1 : a[6] && ieq(a[6], "repeat") ? 2 : 0;
    if (radial) {
        k->kind = 2;
        k->x1 = length(a[0], bw, bw / 2);
        k->y1 = length(a[1], bh, bh / 2);
        k->r = length(a[2], user ? r->diag : 1, (user ? r->diag : 1) / 2);
        k->fx = length(a[7], bw, k->x1);
        k->fy = length(a[8], bh, k->y1);
        float d = dist(k->fx - k->x1, k->fy - k->y1);
        if (d > k->r * 0.99f && d > 0) { float f = k->r * 0.99f / d; k->fx = k->x1 + (k->fx - k->x1) * f; k->fy = k->y1 + (k->fy - k->y1) * f; }
    } else {
        k->kind = 1;
        k->x1 = length(a[0], bw, 0);
        k->y1 = length(a[1], bh, 0);
        k->dx = length(a[2], bw, bw) - k->x1;
        k->dy = length(a[3], bh, 0) - k->y1;
        k->len2 = k->dx * k->dx + k->dy * k->dy;
    }
    return 1;
}

/* Outline of one basic shape; returns 0 if n is none */
static int shape_path(Ren *r, const Node *n, Path *p)
{
    float vw = r->vw, vh = r->vh;
    if (is(n, "path")) { const char *d = attr(n, "d"); if (d) path_data(p, d); return 1; }
    if (is(n, "rect")) {
        float x = length(attr(n, "x"), vw, 0), y = length(attr(n, "y"), vh, 0), w = length(attr(n, "width"), vw, 0), h = length(attr(n, "height"), vh, 0);
        float rx = length(attr(n, "rx"), vw, -1), ry = length(attr(n, "ry"), vh, -1);
        if (w <= 0 || h <= 0) return 1;
        if (rx < 0) rx = ry;
        if (ry < 0) ry = rx;
        rx = fmin2(fmax2(rx, 0), w / 2);
        ry = fmin2(fmax2(ry, 0), h / 2);
        move_to(p, x + rx, y);
        line_to(p, x + w - rx, y);
        if (rx > 0) arc_to(p, rx, ry, 0, 0, 1, x + w, y + ry);
        line_to(p, x + w, y + h - ry);
        if (rx > 0) arc_to(p, rx, ry, 0, 0, 1, x + w - rx, y + h);
        line_to(p, x + rx, y + h);
        if (rx > 0) arc_to(p, rx, ry, 0, 0, 1, x, y + h - ry);
        line_to(p, x, y + ry);
        if (rx > 0) arc_to(p, rx, ry, 0, 0, 1, x + rx, y);
        close_path(p);
        return 1;
    }
    if (is(n, "circle") || is(n, "ellipse")) {
        float rx, ry;
        if (n->name[0] == 'c') rx = ry = length(attr(n, "r"), r->diag, 0);
        else { rx = length(attr(n, "rx"), vw, 0); ry = length(attr(n, "ry"), vh, 0); }
        if (rx > 0 && ry > 0) ellipse(p, length(attr(n, "cx"), vw, 0), length(attr(n, "cy"), vh, 0), rx, ry);
        return 1;
    }
    if (is(n, "line")) {
        move_to(p, length(attr(n, "x1"), vw, 0), length(attr(n, "y1"), vh, 0));
        line_to(p, length(attr(n, "x2"), vw, 0), length(attr(n, "y2"), vh, 0));
        return 1;
    }
    if (is(n, "polyline") || is(n, "polygon")) {
        const char *s = attr(n, "points");
        float x, y;
        int first = 1;
        while (s && num(&s, &x) && num(&s, &y)) { if (first) move_to(p, x, y); else line_to(p, x, y); first = 0; }
        if (n->name[4] == 'g') close_path(p);
        return 1;
    }
    return 0;
}

static void paint_shape(Ren *r, const Style *st, const Path *p, Mat m, float op)
{
    static const SvgStyle plain = { .fill = { PAINT_COLOR, 0xFF000000u, 0 }, .fill_op = 1, .stroke_op = 1, .stroke_w = 1, .miter = 4 };
    const SvgStyle *s = st->svg ? st->svg : &plain;
    Ink k;
    Style est;
    SvgStyle es;
    if (st->hidden || !p->n) return;
    if (r->to) { /* what the copy did not set itself comes from <use> */
        const SvgStyle *f = r->from && r->from->svg ? r->from->svg : &plain, *t = r->to->svg ? r->to->svg : &plain;
        es = *s;
        est = *st;
#define TAKE(x) if (!memcmp(&es.x, &f->x, sizeof(es.x))) es.x = t->x
        TAKE(fill); TAKE(stroke); TAKE(stroke_w); TAKE(fill_op); TAKE(stroke_op); TAKE(cap); TAKE(join);
        if (r->from && est.color == r->from->color) est.color = r->to->color;
        s = &es;
        st = &est;
    }
    if (make_ink(r, &s->fill, st, s->fill_op * op, m, p, &k)) fill(r->s, p, s->evenodd, &k, 0);
    float w = s->stroke_w + s->stroke_w_pct * r->diag;
    if (w > 0 && make_ink(r, &s->stroke, st, s->stroke_op * op, m, p, &k)) stroke(r->s, p, s, unit_of(m), w, &k);
}

static void clean_text(const Node *t, Buf *b, int *space)
{
    for (uint32_t i = 0; i < t->text_len; ++i) {
        char c = t->text[i];
        if (is_ws(c)) { if (!*space) buf_ch(b, ' '); *space = 1; }
        else { buf_ch(b, c); *space = 0; }
    }
}

static float text_width(const Node *n, const Style *st)
{
    float w = 0;
    int space = 1;
    for (const Node *c = n->first; c; c = c->next) {
        if (!c->is_text) { if (!attr(c, "x") && c->style) w += text_width(c, c->style); else break; continue; }
        Buf b = {0};
        clean_text(c, &b, &space);
        if (b.len) w += font_width(st, b.p, (int)b.len);
        buf_free(&b);
    }
    return w / g_zoom;
}

/* st->font_px is in device pixels of the page: undo the zoom, the matrix has it already */
static void draw_text(Ren *r, const Node *n, Mat m, float op, float *x, float *y, int *space, int depth)
{
    const Style *st = n->style;
    if (!st || st->display == D_NONE || depth > 20) return;
    if (attr(n, "x")) *x = length(attr(n, "x"), r->vw, 0);
    if (attr(n, "y")) *y = length(attr(n, "y"), r->vh, 0);
    *x += length(attr(n, "dx"), st->font_px / g_zoom, 0);
    *y += length(attr(n, "dy"), st->font_px / g_zoom, 0);
    int an = st->svg ? st->svg->anchor : 0;
    if (an && (attr(n, "x") || is(n, "text"))) *x -= text_width(n, st) * (an == 1 ? 0.5f : 1);
    for (const Node *c = n->first; c; c = c->next) {
        if (!c->is_text) { draw_text(r, c, m, op * (c->style ? c->style->opacity : 1), x, y, space, depth + 1); continue; }
        Buf b = {0};
        clean_text(c, &b, space);
        Path p;
        memset(&p, 0, sizeof(p));
        p.m = mul(m, (Mat){ 1 / g_zoom, 0, 0, 1 / g_zoom, 0, 0 });
        TextSink t = { &p, *x * g_zoom, *y * g_zoom };
        const char *s = b.p, *e = b.p + b.len;
        while (s && s < e) { float adv = 0; font_outline(st, utf8_next(&s, e), glyph_piece, &t, &adv); t.x += adv; }
        *x = t.x / g_zoom;
        paint_shape(r, st, &p, m, op);
        path_free(&p);
        buf_free(&b);
    }
}

static void draw(Ren *r, const Node *n, Mat m, float op);

static uint8_t *clip_mask(Ren *r, const Node *cp, Mat m, const Path *shape)
{
    size_t n = (size_t)r->s->w * (size_t)r->s->h;
    uint8_t *mask = (uint8_t *)xmalloc(n);
    memset(mask, 0, n);
    const char *units = attr(cp, "clippathunits");
    if (units && ieq(units, "objectboundingbox")) { (void)shape; memset(mask, 255, n); }
    else for (const Node *c = cp->first; c; c = c->next) {
        if (c->is_text || !c->style || c->style->display == D_NONE) continue;
        const Node *t = c;
        Mat cm = mul(m, mul(transform_of(attr(cp, "transform")), transform_of(attr(c, "transform"))));
        if (is(c, "use")) { const char *h = href(c); t = h && *h == '#' ? by_id(r, h + 1) : 0; if (!t) continue; cm = mul(cm, transform_of(attr(t, "transform"))); }
        Path p;
        memset(&p, 0, sizeof(p));
        p.m = cm;
        if (shape_path(r, t, &p)) fill(r->s, &p, c->style->svg && c->style->svg->clip_evenodd, 0, mask);
        path_free(&p);
    }
    if (r->s->clip) for (size_t i = 0; i < n; ++i) mask[i] = (uint8_t)(mask[i] * r->s->clip[i] / 255);
    return mask;
}

static void draw_children(Ren *r, const Node *n, Mat m, float op)
{
    for (const Node *c = n->first; c; c = c->next) {
        if (c->is_text) continue;
        draw(r, c, m, op);
        if (is(n, "switch")) return;
    }
}

static void draw_viewport(Ren *r, const Node *n, Mat m, float op, float w, float h)
{
    Ren in = *r;
    Mat v = view_map(n, w, h, &in.vw, &in.vh);
    in.diag = dist(in.vw, in.vh) / 1.41421356f;
    draw_children(&in, n, mul(m, v), op);
    r->budget = in.budget;
}

static void draw(Ren *r, const Node *n, Mat m, float op)
{
    const Style *st = n->style;
    if (!st || st->display == D_NONE || r->depth > 60 || --r->budget < 0) return;
    static const char *const skip[] = { "defs", "symbol", "clippath", "mask", "lineargradient", "radialgradient", "pattern", "marker", "filter",
                                        "title", "desc", "metadata", "style", "script", "foreignobject", "image", 0 };
    for (int i = 0; skip[i]; ++i) if (is(n, skip[i])) return;
    op *= st->opacity;
    if (op < 0.004f) return;
    const char *tr = attr(n, "transform");
    if (tr) m = mul(m, transform_of(tr));

    uint8_t *old = r->s->clip, *mine = 0;
    if (st->svg && st->svg->clip) {
        const Node *cp = by_id(r, st->svg->clip);
        if (cp && is(cp, "clippath")) r->s->clip = mine = clip_mask(r, cp, m, 0);
    }
    ++r->depth;
    Path p;
    memset(&p, 0, sizeof(p));
    p.m = m;
    if (is(n, "g") || is(n, "a") || is(n, "switch")) draw_children(r, n, m, op);
    else if (is(n, "svg")) {
        m = mul(m, (Mat){ 1, 0, 0, 1, length(attr(n, "x"), r->vw, 0), length(attr(n, "y"), r->vh, 0) });
        draw_viewport(r, n, m, op, length(attr(n, "width"), r->vw, r->vw), length(attr(n, "height"), r->vh, r->vh));
    } else if (is(n, "use")) {
        const char *h = href(n);
        const Node *t = h && *h == '#' ? by_id(r, h + 1) : 0;
        for (const Node *q = n; q && t; q = q->parent) if (q == t) t = 0; /* no endless nesting */
        if (t) {
            m = mul(m, (Mat){ 1, 0, 0, 1, length(attr(n, "x"), r->vw, 0), length(attr(n, "y"), r->vh, 0) });
            const Style *f0 = r->from, *t0 = r->to;
            if (!t0) { r->from = t->parent ? t->parent->style : 0; r->to = st; }
            if (is(t, "symbol") || is(t, "svg"))
                draw_viewport(r, t, m, op, length(attr(n, "width"), r->vw, r->vw), length(attr(n, "height"), r->vh, r->vh));
            else draw(r, t, m, op);
            r->from = f0;
            r->to = t0;
        }
    } else if (is(n, "text")) {
        float x = 0, y = 0;
        int space = 1;
        draw_text(r, n, m, op, &x, &y, &space, 0);
    } else if (shape_path(r, n, &p)) paint_shape(r, st, &p, m, op);
    path_free(&p);
    --r->depth;
    if (mine) { free(mine); r->s->clip = old; }
}

/* --- Interface --- */
static Node *find_svg(Node *root)
{
    for (Node *n = root; n; n = node_next(n, root)) if (n->tag == T_svg) return n;
    return 0;
}

static void natural_size(Image *im)
{
    const Node *n = im->svg;
    const char *w = attr(n, "width"), *h = attr(n, "height"), *vb = attr(n, "viewbox");
    float v[4] = { 0, 0, 0, 0 }, fw = 0, fh = 0;
    for (int i = 0; vb && i < 4; ++i) if (!num(&vb, &v[i])) break;
    if (w && !strchr(w, '%')) fw = length(w, 0, 0);
    if (h && !strchr(h, '%')) fh = length(h, 0, 0);
    if (v[2] > 0 && v[3] > 0) {
        if (fw <= 0 && fh <= 0) { fw = v[2]; fh = v[3]; }
        else if (fw <= 0) fw = fh * v[2] / v[3];
        else if (fh <= 0) fh = fw * v[3] / v[2];
    }
    if (fw <= 0) fw = 300;
    if (fh <= 0) fh = 150;
    im->w = (int)fmin2(fmax2(fw + 0.5f, 1), 8000);
    im->h = (int)fmin2(fmax2(fh + 0.5f, 1), 8000);
}

int svg_load(Image *im, const char *data, size_t n)
{
    struct SvgDoc *d = (struct SvgDoc *)xmalloc(sizeof(*d));
    memset(d, 0, sizeof(*d));
    size_t un;
    char *u = to_utf8(data, n, "utf-8", &un);
    html_parse(&d->doc, &d->a, u ? u : "", un);
    free(u);
    Node *svg = find_svg(d->doc.root);
    if (!svg) { ar_free(&d->a); free(d); return 0; }
    float keep = g_zoom;
    g_zoom = 1; /* the picture is scaled as a whole */
    Sheet *s = css_new(&d->a, 300, 150, 1, 1);
    for (Node *x = svg; x; x = node_next(x, svg))
        if (x->tag == T_style) {
            Buf b = {0};
            for (Node *t = x->first; t; t = t->next) if (t->is_text) buf_add(&b, t->text, t->text_len);
            const char *(*imp)(const char *, size_t *) = g_css_import;
            g_css_import = 0;
            if (b.p) css_add(s, b.p, b.len, "", 1);
            g_css_import = imp;
            buf_free(&b);
        }
    css_style_tree(s, &d->doc);
    g_zoom = keep;
    im->svg = svg;
    im->own = d;
    natural_size(im);
    im->state = 1;
    return 1;
}

void svg_inline(Image *im, Node *svg)
{
    im->svg = svg;
    im->state = 1;
    free(im->spx);
    im->spx = 0;
    im->sw = im->sh = 0;
    natural_size(im);
}

uint32_t *svg_render(Image *im, int w, int h)
{
    if (w <= 0 || h <= 0 || (int64_t)w * h > 3000 * 3000) return 0;
    size_t n = (size_t)w * (size_t)h;
    uint32_t *px = (uint32_t *)malloc(n * 4u);
    if (!px) return 0;
    memset(px, 0, n * 4u);
    Surf s = { w, h, px, 0 };
    Node *root = im->svg;
    while (root->parent) root = root->parent;
    float keep = g_zoom, k = im->own ? 1 : g_zoom;
    if (im->own) g_zoom = 1;
    Ren r = { root, &s, 0, 0, 0, 0, 60000, 0, 0 };
    if (attr(im->svg, "viewbox")) k = 1;
    else if (im->own) k = 0;
    /* Without a viewBox, one unit is one CSS pixel (a stand-alone file is stretched to the wanted size) */
    float uw = (float)w, uh = (float)h;
    Mat m = UNIT;
    if (k == 0) { m.a = (float)w / (float)im->w; m.d = (float)h / (float)im->h; uw = (float)im->w; uh = (float)im->h; }
    else if (k != 1) { m.a = m.d = k; uw /= k; uh /= k; }
    const Style *st = im->svg->style;
    if (st && st->display != D_NONE) draw_viewport(&r, im->svg, m, im->own ? st->opacity : 1, uw, uh);
    g_zoom = keep;
    for (size_t i = 0; i < n; ++i) { /* undo the premultiplication */
        uint32_t c = px[i], a = c >> 24;
        if (!a || a == 255) continue;
        uint32_t cr = ((c >> 16) & 255u) * 255u / a, cg = ((c >> 8) & 255u) * 255u / a, cb = (c & 255u) * 255u / a;
        px[i] = (a << 24) | ((cr > 255 ? 255 : cr) << 16) | ((cg > 255 ? 255 : cg) << 8) | (cb > 255 ? 255 : cb);
    }
    return px;
}

void svg_free(Image *im)
{
    if (im->own) { ar_free(&im->own->a); free(im->own); }
    im->own = 0;
    im->svg = 0;
}
