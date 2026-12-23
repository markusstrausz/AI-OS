#ifndef AIOS_DESKICONS_H
#define AIOS_DESKICONS_H

#include <stddef.h>
#include <stdint.h>

/* The icons on the desktop: where they are and what they open */
#define DESK_MAX    64
#define DESK_CELL_W 88
#define DESK_CELL_H 78

typedef struct {
    int     used;
    int32_t x, y;
    char    label[40];
    char    target[200];   /* "app:name", a path or a web address */
} DeskIcon;

void      desk_set_area(int32_t x, int32_t y, int32_t w, int32_t h); /* where icons may be */
DeskIcon *desk_get(int i);
int       desk_add(const char *label, const char *target, int32_t x, int32_t y); /* x < 0: next free place; -1 = full */
void      desk_remove(int i);
void      desk_clear(void);
int       desk_hit(int32_t mx, int32_t my);
void      desk_drop(int i, int32_t x, int32_t y, int snap);
void      desk_arrange(void);
size_t    desk_write(char *out, size_t cap);
int       desk_read(const char *text);  /* number of icons */

#endif
