#ifndef AIOS_SHA2_H
#define AIOS_SHA2_H

#include <stddef.h>
#include <stdint.h>

/* --- SHA-256 --- */
typedef struct {
    uint32_t state[8];
    uint64_t bitlen;
    uint8_t  data[64];
    size_t   datalen;
} Sha256Ctx;

void sha256_init(Sha256Ctx *ctx);
void sha256_update(Sha256Ctx *ctx, const void *data, size_t len);
void sha256_final(Sha256Ctx *ctx, uint8_t out[32]);

/* --- SHA-384 / SHA-512 --- */
typedef struct {
    uint64_t state[8];
    uint64_t total;
    uint8_t  data[128];
    size_t   datalen;
    size_t   outlen; /* 48 or 64 */
} Sha512Ctx;

void sha384_init(Sha512Ctx *ctx);
void sha512_init(Sha512Ctx *ctx);
void sha512_update(Sha512Ctx *ctx, const void *data, size_t len);
void sha512_final(Sha512Ctx *ctx, uint8_t *out); /* writes ctx->outlen bytes */

/* Digest size in bytes doubles as the hash identifier: 32, 48 or 64. */
#define SHA2_MAX_LEN 64
int sha2_digest(size_t hash_len, const void *data, size_t len, uint8_t *out);

#endif
