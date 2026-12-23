#ifndef AIOS_MENUBAR_H
#define AIOS_MENUBAR_H

/* Pull-down menus, shared by the desktop (kernel) and the programs (user space).
 * The includer supplies the drawing first:
 *   MB_RECT(ctx, x, y, w, h, rgb)   MB_TEXT(ctx, x, y, rgb, str)
 * Usage: mb_draw() and, on top of everything else, mb_draw_popup(). Mouse and keys go
 * to mb_down/mb_move/mb_up/mb_key; they return a command (> 0), MB_USED or MB_NONE. */

#include <stdint.h>

#define MB_H      24     /* height of the bar */
#define MB_ROW    22
#define MB_NONE   0      /* not for the menu */
#define MB_USED   (-1)   /* handled, nothing chosen */

#define MB_OFF    1      /* state: cannot be chosen */
#define MB_CHECK  2      /* state: has a check mark */

#define MB_K_F10  0x98

typedef struct { const char *label; const char *keys; int cmd; } MbItem;   /* label "-" = line, NULL = end */
typedef struct { const char *title; const MbItem *items; } MbMenu;         /* title NULL = end */

typedef struct {
    const MbMenu *menus;
    int (*state)(int cmd);  /* MB_OFF | MB_CHECK, or NULL */
    int32_t x, y, w;        /* place of the bar */
    int32_t max_y;          /* pop-ups end here at the latest */
    int32_t max_x;
    int open;               /* open menu + 1, 0 = closed */
    int hot;                /* item under the pointer + 1 */
    int slid;               /* opened by moving over the bar: the next click on the title keeps it open */
    int moved;              /* pointer was moved to an item with the button held */
} MenuBar;

static inline int mb_len(const char *s) { int n = 0; if (s) while (s[n]) ++n; return n; }
static inline int mb_is_line(const MbItem *it) { return it->label[0] == '-' && !it->label[1]; }
static inline int32_t mb_title_w(const MbMenu *m) { return mb_len(m->title) * 8 + 18; }
static inline int32_t mb_item_h(const MbItem *it) { return mb_is_line(it) ? 9 : MB_ROW; }

static inline int mb_title_at(const MenuBar *b, int32_t mx, int32_t my)
{
    int32_t x = b->x + 4;
    if (my < b->y || my >= b->y + MB_H) return 0;
    for (int i = 0; b->menus[i].title; ++i) {
        int32_t w = mb_title_w(&b->menus[i]);
        if (mx >= x && mx < x + w && x + w <= b->x + b->w) return i + 1;
        x += w;
    }
    return 0;
}

static inline void mb_popup_rect(const MenuBar *b, int32_t *x, int32_t *y, int32_t *w, int32_t *h)
{
    int32_t px = b->x + 4;
    const MbMenu *m = b->menus;
    for (int i = 1; i < b->open; ++i, ++m) px += mb_title_w(m);
    int32_t lw = 0, kw = 0, hh = 6;
    for (const MbItem *it = m->items; it->label; ++it) {
        if (mb_len(it->label) > lw) lw = mb_len(it->label);
        if (mb_len(it->keys) > kw) kw = mb_len(it->keys);
        hh += mb_item_h(it);
    }
    *w = 26 + lw * 8 + (kw ? 24 + kw * 8 : 0) + 12;
    *h = hh;
    if (px + *w > b->max_x) px = b->max_x - *w;
    if (px < 0) px = 0;
    *x = px;
    *y = b->y + MB_H;
    if (*y + hh > b->max_y) *y = b->max_y - hh > 0 ? b->max_y - hh : 0;
}

static inline int mb_item_at(const MenuBar *b, int32_t mx, int32_t my)
{
    int32_t x, y, w, h;
    if (!b->open) return 0;
    mb_popup_rect(b, &x, &y, &w, &h);
    if (mx < x || mx >= x + w || my < y + 3) return 0;
    y += 3;
    const MbItem *it = b->menus[b->open - 1].items;
    for (int i = 0; it[i].label; ++i) {
        int32_t ih = mb_item_h(&it[i]);
        if (my >= y && my < y + ih) return mb_is_line(&it[i]) ? 0 : i + 1;
        y += ih;
    }
    return 0;
}

static inline void mb_draw(const MenuBar *b, void *ctx, uint32_t bg, uint32_t fg, uint32_t hot)
{
    (void)ctx;
    MB_RECT(ctx, b->x, b->y, b->w, MB_H, bg);
    int32_t x = b->x + 4;
    for (int i = 0; b->menus[i].title; ++i) {
        int32_t w = mb_title_w(&b->menus[i]);
        if (x + w > b->x + b->w) break;
        if (b->open == i + 1) MB_RECT(ctx, x, b->y + 1, w, MB_H - 2, hot);
        MB_TEXT(ctx, x + 9, b->y + 8, fg, b->menus[i].title);
        x += w;
    }
}

static inline void mb_draw_popup(const MenuBar *b, void *ctx)
{
    (void)ctx;
    if (!b->open) return;
    int32_t x, y, w, h;
    mb_popup_rect(b, &x, &y, &w, &h);
    MB_RECT(ctx, x + 4, y + 4, w, h, 0x02050E);
    MB_RECT(ctx, x, y, w, h, 0x38BDF8);
    MB_RECT(ctx, x + 1, y + 1, w - 2, h - 2, 0x101B30);
    const MbItem *it = b->menus[b->open - 1].items;
    int32_t iy = y + 3;
    for (int i = 0; it[i].label; ++i) {
        int32_t ih = mb_item_h(&it[i]);
        if (mb_is_line(&it[i])) {
            MB_RECT(ctx, x + 8, iy + 4, w - 16, 1, 0x2A3F5F);
        } else {
            int st = b->state ? b->state(it[i].cmd) : 0;
            if (b->hot == i + 1 && !(st & MB_OFF)) MB_RECT(ctx, x + 2, iy, w - 4, ih, 0x2563EB);
            uint32_t fg = (st & MB_OFF) ? 0x5B6B82 : 0xE2E8F0;
            if (st & MB_CHECK) { /* check mark */
                for (int k = 0; k < 3; ++k) MB_RECT(ctx, x + 9 + k, iy + 11 + k, 2, 2, 0x34D399);
                for (int k = 0; k < 6; ++k) MB_RECT(ctx, x + 11 + k, iy + 13 - k, 2, 2, 0x34D399);
            }
            MB_TEXT(ctx, x + 26, iy + 7, fg, it[i].label);
            if (it[i].keys) MB_TEXT(ctx, x + w - 12 - mb_len(it[i].keys) * 8, iy + 7, 0x7A8AA5, it[i].keys);
        }
        iy += ih;
    }
}

static inline int mb_choose(MenuBar *b, int item)
{
    if (!item) return MB_USED;
    int cmd = b->menus[b->open - 1].items[item - 1].cmd;
    if (b->state && (b->state(cmd) & MB_OFF)) return MB_USED;
    b->open = b->hot = b->slid = 0;
    return cmd;
}

static inline int mb_down(MenuBar *b, int32_t mx, int32_t my)
{
    int t = mb_title_at(b, mx, my);
    b->moved = 0;
    if (t) { b->open = b->open == t && !b->slid ? 0 : t; b->hot = b->slid = 0; return MB_USED; }
    if (!b->open) return my >= b->y && my < b->y + MB_H && mx >= b->x && mx < b->x + b->w ? MB_USED : MB_NONE;
    int32_t x, y, w, h;
    mb_popup_rect(b, &x, &y, &w, &h);
    if (mx >= x && mx < x + w && my >= y && my < y + h) return mb_choose(b, mb_item_at(b, mx, my));
    b->open = b->hot = b->slid = 0; /* a click elsewhere only closes the menu */
    return MB_USED;
}

/* Returns 1 if something has to be drawn again */
static inline int mb_move(MenuBar *b, int32_t mx, int32_t my, int held)
{
    if (!b->open) return 0;
    int o = b->open, h = b->hot, t = mb_title_at(b, mx, my);
    if (t) { if (t != b->open) b->slid = 1; b->open = t; b->hot = 0; }
    else b->hot = mb_item_at(b, mx, my);
    if (held && b->hot) b->moved = 1;
    return o != b->open || h != b->hot;
}

/* Pressing on the title, pulling down and letting go on an item works, too */
static inline int mb_up(MenuBar *b, int32_t mx, int32_t my)
{
    if (!b->open || !b->moved) return b->open ? MB_USED : MB_NONE;
    b->moved = 0;
    return mb_choose(b, mb_item_at(b, mx, my));
}

static inline int mb_key(MenuBar *b, uint32_t k)
{
    if (!b->open) {
        if (k != MB_K_F10) return MB_NONE;
        b->open = 1;
        b->hot = 1;
        return MB_USED;
    }
    const MbItem *it = b->menus[b->open - 1].items;
    int n = 0, menus = 0;
    while (it[n].label) ++n;
    while (b->menus[menus].title) ++menus;
    if (k == 27 || k == MB_K_F10) b->open = b->hot = 0;
    else if (k == 0x13) { b->open = b->open > 1 ? b->open - 1 : menus; b->hot = 1; }
    else if (k == 0x14) { b->open = b->open < menus ? b->open + 1 : 1; b->hot = 1; }
    else if (k == 0x11 || k == 0x12) {
        int d = k == 0x12 ? 1 : -1;
        do { b->hot += d; if (b->hot > n) b->hot = 1; if (b->hot < 1) b->hot = n; } while (mb_is_line(&it[b->hot - 1]));
    } else if (k == '\n' && b->hot) return mb_choose(b, b->hot);
    return MB_USED;
}

#endif
