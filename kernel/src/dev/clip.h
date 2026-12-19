#ifndef AIOS_CLIP_H
#define AIOS_CLIP_H

#include <stddef.h>

#define CLIP_MAX_BYTES 4096

int    clip_set(const char *text, size_t len);
int    clip_get(char *out, size_t cap);
size_t clip_len(void);
void   clip_clear(void);

#endif
