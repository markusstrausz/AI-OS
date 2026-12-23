#ifndef AIOS_TEXTPANE_H
#define AIOS_TEXTPANE_H

#include "lib/kstring.h"
#include "mm/heap.h"
#define TE_ALLOC(n)     kmalloc(n)
#define TE_FREE(p)      kfree(p)
#define TE_MOVE(d, s, n) kmemmove((d), (s), (n))
#include "lib/textedit.h"

/* Mouse phases */
enum { TP_DOWN = 0, TP_DRAG, TP_UP };

typedef struct { int32_t x, y, w, h; int gutter; } TextPane; /* gutter: width of the line numbers, 0 = none */

/* Draws text, line numbers, selection, cursor and scroll bar */
void tp_draw(TextEd *t, const TextPane *p, int focused, int c_colors, uint32_t frame);
/* Returns 1 if the pointer is inside (or a drag is going on) and was handled */
int  tp_mouse(TextEd *t, const TextPane *p, int32_t mx, int32_t my, int phase);
/* Copy/cut/paste with the clipboard of the system; a message for the user goes to msg */
int  tp_clip_key(TextEd *t, char c, char *msg, size_t cap);

#endif
