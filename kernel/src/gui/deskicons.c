#include "gui/deskicons.h"

#include "lib/kstring.h"

static DeskIcon g_ic[DESK_MAX];
static int32_t  g_ax = 8, g_ay = 40, g_aw = 1200, g_ah = 640;

static void clamp(DeskIcon *d)
{
    if (d->x > g_ax + g_aw - DESK_CELL_W) d->x = g_ax + g_aw - DESK_CELL_W;
    if (d->y > g_ay + g_ah - DESK_CELL_H) d->y = g_ay + g_ah - DESK_CELL_H;
    if (d->x < g_ax) d->x = g_ax;
    if (d->y < g_ay) d->y = g_ay;
}

void desk_set_area(int32_t x, int32_t y, int32_t w, int32_t h)
{
    g_ax = x; g_ay = y; g_aw = w; g_ah = h;
    for (int i = 0; i < DESK_MAX; ++i) if (g_ic[i].used) clamp(&g_ic[i]);
}

DeskIcon *desk_get(int i) { return i >= 0 && i < DESK_MAX && g_ic[i].used ? &g_ic[i] : 0; }

/* Another icon in the way? */
static int taken(int32_t x, int32_t y, int self)
{
    for (int i = 0; i < DESK_MAX; ++i) {
        if (i == self || !g_ic[i].used) continue;
        int32_t dx = g_ic[i].x - x, dy = g_ic[i].y - y;
        if (dx > -DESK_CELL_W / 2 && dx < DESK_CELL_W / 2 && dy > -DESK_CELL_H / 2 && dy < DESK_CELL_H / 2) return 1;
    }
    return 0;
}

/* Free grid place closest to (x, y); without a wish the first one, column by column */
static void place(DeskIcon *d, int self, int32_t x, int32_t y, int anywhere)
{
    int cols = g_aw / DESK_CELL_W, rows = g_ah / DESK_CELL_H;
    int64_t best = -1;
    for (int c = 0; c < cols; ++c)
        for (int r = 0; r < rows; ++r) {
            int32_t px = g_ax + c * DESK_CELL_W, py = g_ay + r * DESK_CELL_H;
            if (taken(px, py, self)) continue;
            int64_t dist = anywhere ? 0 : (int64_t)(px - x) * (px - x) + (int64_t)(py - y) * (py - y);
            if (best < 0 || dist < best) { best = dist; d->x = px; d->y = py; }
        }
    if (best < 0) { d->x = x; d->y = y; }
    clamp(d);
}

int desk_add(const char *label, const char *target, int32_t x, int32_t y)
{
    for (int i = 0; i < DESK_MAX; ++i) {
        if (g_ic[i].used) continue;
        DeskIcon *d = &g_ic[i];
        kmemset(d, 0, sizeof(*d));
        kstrncpy(d->label, label, sizeof(d->label));
        kstrncpy(d->target, target, sizeof(d->target));
        for (char *p = d->label; *p; ++p) if (*p == '|' || (uint8_t)*p < 32) *p = ' ';
        place(d, i, x, y, x < 0);
        d->used = 1;
        return i;
    }
    return -1;
}

void desk_remove(int i) { if (desk_get(i)) g_ic[i].used = 0; }
void desk_clear(void) { kmemset(g_ic, 0, sizeof(g_ic)); }

int desk_hit(int32_t mx, int32_t my)
{
    for (int i = DESK_MAX - 1; i >= 0; --i) {
        const DeskIcon *d = &g_ic[i];
        if (d->used && mx >= d->x + 6 && mx < d->x + DESK_CELL_W - 6 && my >= d->y && my < d->y + DESK_CELL_H - 6) return i;
    }
    return -1;
}

void desk_drop(int i, int32_t x, int32_t y, int snap)
{
    DeskIcon *d = desk_get(i);
    if (!d) return;
    if (snap) place(d, i, x, y, 0);
    else { d->x = x; d->y = y; clamp(d); }
}

void desk_arrange(void)
{
    for (int i = 0; i < DESK_MAX; ++i) if (g_ic[i].used) g_ic[i].used = 2;
    for (int i = 0; i < DESK_MAX; ++i) {
        if (g_ic[i].used != 2) continue;
        /* icons not placed yet must not block a place */
        int cols = g_aw / DESK_CELL_W, rows = g_ah / DESK_CELL_H, done = 0;
        for (int k = 0; k < cols * rows && !done; ++k) {
            int32_t px = g_ax + (k / rows) * DESK_CELL_W, py = g_ay + (k % rows) * DESK_CELL_H;
            int busy = 0;
            for (int j = 0; j < DESK_MAX; ++j) if (g_ic[j].used == 1 && g_ic[j].x == px && g_ic[j].y == py) busy = 1;
            if (!busy) { g_ic[i].x = px; g_ic[i].y = py; done = 1; }
        }
        g_ic[i].used = 1;
    }
}

size_t desk_write(char *out, size_t cap)
{
    size_t n = 0;
    if (cap) out[0] = '\0';
    for (int i = 0; i < DESK_MAX; ++i) {
        const DeskIcon *d = &g_ic[i];
        if (!d->used || n + sizeof(DeskIcon) + 32 > cap) continue;
        ksnprintf(out + n, cap - n, "%d|%d|%s|%s\n", d->x, d->y, d->label, d->target);
        n += kstrlen(out + n);
    }
    return n;
}

static int32_t number(const char **p)
{
    int32_t v = 0, neg = **p == '-';
    if (neg) ++*p;
    while (**p >= '0' && **p <= '9' && v < 100000) v = v * 10 + (*(*p)++ - '0');
    return neg ? -v : v;
}

int desk_read(const char *t)
{
    int n = 0;
    desk_clear();
    while (*t && n < DESK_MAX) {
        DeskIcon *d = &g_ic[n];
        const char *p = t;
        kmemset(d, 0, sizeof(*d));
        d->x = number(&p);
        int ok = *p == '|';
        if (ok) { ++p; d->y = number(&p); ok = *p == '|'; }
        if (ok) {
            size_t k = 0;
            for (++p; *p && *p != '|' && *p != '\n'; ++p) if (k + 1 < sizeof(d->label)) d->label[k++] = *p;
            ok = *p == '|';
        }
        if (ok) {
            size_t k = 0;
            for (++p; *p && *p != '\n' && *p != '\r'; ++p) if (k + 1 < sizeof(d->target)) d->target[k++] = *p;
            ok = d->target[0] != '\0';
        }
        if (ok) { d->used = 1; clamp(d); ++n; } else kmemset(d, 0, sizeof(*d));
        while (*t && *t != '\n') ++t;
        if (*t) ++t;
    }
    return n;
}
