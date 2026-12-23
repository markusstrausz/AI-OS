#ifndef AIOS_PUBKEY_H
#define AIOS_PUBKEY_H

#include <stddef.h>
#include <stdint.h>

/* Public-key signature *verification* only. Inputs are public, so nothing here
 * is constant-time; do not reuse this code for private-key operations. */

typedef enum { PK_NONE = 0, PK_RSA, PK_EC_P256, PK_EC_P384 } PkType;

typedef struct {
    PkType         type;
    const uint8_t *n;      /* RSA modulus (big endian, no leading zero) */
    size_t         n_len;
    uint64_t       e;      /* RSA public exponent */
    const uint8_t *point;  /* EC: X || Y (big endian) */
    size_t         point_len;
} PubKey;

/* All return 1 if the signature is valid, 0 otherwise.
 * hash_len selects the hash: 32 = SHA-256, 48 = SHA-384, 64 = SHA-512. */
int rsa_pkcs1_verify(const PubKey *k, size_t hash_len, const uint8_t *hash,
                     const uint8_t *sig, size_t sig_len);
int rsa_pss_verify(const PubKey *k, size_t hash_len, const uint8_t *hash,
                   const uint8_t *sig, size_t sig_len);
/* P-256: out = scalar * point (X || Y, big endian); point = NULL means the generator.
 * Returns 0 for points that are not on the curve. Only for one-time ECDHE keys. */
int p256_mul(uint8_t out[64], const uint8_t scalar[32], const uint8_t *point);
/* sig is the DER SEQUENCE { r, s } */
int ecdsa_verify(const PubKey *k, size_t hash_len, const uint8_t *hash,
                 const uint8_t *sig, size_t sig_len);

#endif
