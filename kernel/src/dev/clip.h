#ifndef AIOS_CLIP_H
#define AIOS_CLIP_H

#include <stddef.h>

#define CLIP_MAX_BYTES (1024u * 1024u)

int    clip_set(const char *text, size_t len);
int    clip_get(char *out, size_t cap);
char  *clip_dup(size_t *len_out); /* whole content, free with kfree(); NULL if out of memory */
size_t clip_len(void);
void   clip_clear(void);

#endif
