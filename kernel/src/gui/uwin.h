#ifndef AIOS_UWIN_H
#define AIOS_UWIN_H

#include <stdint.h>

#define MAX_USER_WINS  8
#define UWIN_EV_CAP    64
#define UWIN_MAX_W     1920  /* a slot has 16 MiB of address space */
#define UWIN_MAX_H     1080

#define UWIN_EV_NONE   0
#define UWIN_EV_KEY    1
#define UWIN_EV_MOUSE  2
#define UWIN_EV_CLOSE  3
#define UWIN_EV_WHEEL  4
#define UWIN_EV_MOVE   5   /* btn = held buttons */
#define UWIN_EV_UP     6
#define UWIN_EV_RESIZE 7   /* x, y = new size wanted by the user */

typedef struct {
    uint32_t type;
    int32_t  x;
    int32_t  y;
    uint32_t key;
    uint32_t btn;
} UWinEvent;

typedef struct {
    int       active;
    int       minimized;
    int       zombie_free;
    uint32_t  owner_pid;
    int32_t   x, y;
    int32_t   w, h;        /* size of the picture the program draws */
    int32_t   vw, vh;      /* size of the area on the screen */
    int       resizable;   /* program draws in any size; others are scaled */
    int32_t   min_w, min_h;
    int       maximized;
    int32_t   rx, ry, rw, rh; /* place before maximizing */
    uint64_t  old_phys[4], old_pages[4]; /* pictures of the previous sizes, freed by the desktop */
    char      title[48];
    uint64_t  phys_base;
    uint64_t  n_pages;
    uint32_t *fb_kernel;
    uint64_t  user_va;
    volatile int dirty;
    UWinEvent ev_q[UWIN_EV_CAP];
    uint32_t  ev_head;
    uint32_t  ev_tail;
} UserWinSlot;

void uwin_init(void);
int  uwin_create(uint32_t pid, uint64_t cr3, const char *title, int32_t w, int32_t h, uint64_t *user_va_out);
void uwin_announce_resizable(int handle, uint32_t pid, int32_t min_w, int32_t min_h);
int  uwin_resize_buffer(int handle, uint32_t pid, uint64_t cr3, int32_t w, int32_t h, uint64_t *user_va_out);
void uwin_set_view(int handle, int32_t w, int32_t h);
/* Picture area inside the window (scaled programs keep their proportions) */
void uwin_picture_rect(const UserWinSlot *uw, int32_t *ox, int32_t *oy, int32_t *pw, int32_t *ph);
int  uwin_present(int handle, uint32_t pid);
int  uwin_pop_event(int handle, uint32_t pid, UWinEvent *ev_out);
int  uwin_close(int handle, uint32_t pid);
void uwin_on_proc_exit(uint32_t pid);

void uwin_push_key(int handle, uint32_t key);
void uwin_push_mouse(int handle, int32_t rx, int32_t ry, uint32_t btn);
void uwin_push_wheel(int handle, int32_t dz);
void uwin_push_move(int handle, int32_t rx, int32_t ry, uint32_t btn);
void uwin_push_up(int handle, int32_t rx, int32_t ry);
int  uwin_consume_any_dirty(void);
void uwin_reap_closed(void);

UserWinSlot *uwin_get_slot(int handle);

#endif
