#ifndef AIOS_PNG_H
#define AIOS_PNG_H

#include <stddef.h>
#include <stdint.h>

/* Decodes a PNG image buffer into an allocated ARGB8888 pixel buffer (caller frees via kfree). */
int      png_decode(const uint8_t *data, size_t size, uint32_t *w_out, uint32_t *h_out, uint32_t **argb_out);

/* Generates a valid 64x48 RGB PNG image with CRC32 & zlib Adler32 (caller frees via kfree). */
uint8_t *png_make_sample(size_t *len_out);

#endif
