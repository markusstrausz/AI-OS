#ifndef AIOS_UWIN_H
#define AIOS_UWIN_H

#include <stdint.h>

#define MAX_USER_WINS  8
#define UWIN_EV_CAP    32

#define UWIN_EV_NONE   0
#define UWIN_EV_KEY    1
#define UWIN_EV_MOUSE  2
#define UWIN_EV_CLOSE  3
#define UWIN_EV_WHEEL  4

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
    int32_t   x, y, w, h;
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
int  uwin_present(int handle, uint32_t pid);
int  uwin_pop_event(int handle, uint32_t pid, UWinEvent *ev_out);
int  uwin_close(int handle, uint32_t pid);
void uwin_on_proc_exit(uint32_t pid);

void uwin_push_key(int handle, uint32_t key);
void uwin_push_mouse(int handle, int32_t rx, int32_t ry, uint32_t btn);
void uwin_push_wheel(int handle, int32_t dz);
int  uwin_consume_any_dirty(void);
void uwin_reap_closed(void);

UserWinSlot *uwin_get_slot(int handle);

#endif
