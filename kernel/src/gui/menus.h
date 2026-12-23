#ifndef AIOS_MENUS_H
#define AIOS_MENUS_H

#include "drivers/fb.h"
#define MB_RECT(ctx, x, y, w, h, c) fb_fill_rect((uint32_t)(x), (uint32_t)(y), (uint32_t)(w), (uint32_t)(h), (c))
#define MB_TEXT(ctx, x, y, c, s)    fb_draw_text_scaled((uint32_t)(x), (uint32_t)(y), (c), 0, 1, 1, (s))
#include "lib/menubar.h"

/* Commands of all menus of the desktop */
enum {
    C_NEW = 1, C_OPEN, C_SAVE, C_SAVEAS, C_CLOSE,
    C_UNDO, C_REDO, C_CUT, C_COPY, C_PASTE, C_ALL,
    C_BUILD, C_RUN, C_BUILDRUN, C_ASKAI,
    C_FOPEN, C_FEDIT, C_FMKDIR, C_FREN, C_FDEL, C_FDESK, C_FEJECT, C_GOUP,
    C_GO,                      /* + 0..8: folders */
    C_GSEND = C_GO + 9, C_GGEN, C_GIDE, C_GSAVE,
    C_TKILL, C_TFORCE, C_TREFRESH, C_TREAP, C_TCOUNTER, C_THELLO,
    C_PING, C_SYNC, C_CHIME, C_KEYUS, C_KEYDE,
    C_THEME,                   /* + 0..2 */
    C_RES = C_THEME + 3,       /* + 0..5 */
    C_XPF = C_RES + 6, C_XDE, C_XSAVE, C_XASK, C_XCLEAR,
    C_TCLEAR,
    C_SETTINGS, C_ABOUT, C_REBOOT, C_POWEROFF,
    C_DNEW, C_DGRID, C_DSNAP, C_DDEFAULT, C_IOPEN, C_IREN, C_IDEL,
    C_SNOW, C_SAUTO, C_SLOAD,
    C_SUNLOCK,
    C_SPLACE                   /* + 0..4: /disk, /usb, /usb2, /usb3, /intern */
};

/* Commands of the windows in apps.c; MB_OFF | MB_CHECK for the state */
void apps_command(int win, int cmd);
int  apps_command_state(int win, int cmd);

/* Editor content that is not saved in its file, kept with the state of the system */
const char *apps_ide_path(void);
const char *apps_ide_unsaved(size_t *len);   /* NULL = nothing unsaved */
void apps_ide_restore(const char *path, const char *unsaved, size_t len);

#endif
