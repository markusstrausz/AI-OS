#ifndef AIOS_UMENU_H
#define AIOS_UMENU_H

/* Pull-down menu at the top of a program window. Programs describe their menus in a
 * MbMenu table, call um_event() for every event first and um_draw() as the last step. */

#include "libc.h"
#define MB_RECT(ctx, x, y, w, h, c) uwin_rect((UWindow *)(ctx), (x), (y), (w), (h), (c))
#define MB_TEXT(ctx, x, y, c, s)    uwin_text((UWindow *)(ctx), (x), (y), (c), 1, (s))
#include "../kernel/src/lib/menubar.h"

static MenuBar g_menu;

static inline void um_init(const MbMenu *menus, int (*state)(int cmd))
{
    g_menu.menus = menus;
    g_menu.state = state;
}

static inline void um_place(const UWindow *w)
{
    g_menu.x = g_menu.y = 0;
    g_menu.w = g_menu.max_x = w->w;
    g_menu.max_y = w->h;
}

static inline void um_draw(UWindow *w)
{
    um_place(w);
    mb_draw(&g_menu, w, 0x131F36, 0xE2E8F0, 0x2563EB);
    uwin_rect(w, 0, MB_H, w->w, 1, 0x2A3F5F);
    mb_draw_popup(&g_menu, w);
}

/* > 0: command chosen, MB_USED: only draw again, MB_NONE: the event is for the program */
static inline int um_event(UWindow *w, const WinEvent *ev)
{
    um_place(w);
    if (ev->type == EV_KEY) return mb_key(&g_menu, ev->key);
    if (ev->type == EV_MOUSE && ev->btn) return mb_down(&g_menu, ev->x, ev->y);
    if (ev->type == EV_UP) return mb_up(&g_menu, ev->x, ev->y);
    if (ev->type == EV_MOVE && g_menu.open) return mb_move(&g_menu, ev->x, ev->y, (int)(ev->btn & 1)) ? MB_USED : MB_NONE;
    return MB_NONE;
}

#endif
