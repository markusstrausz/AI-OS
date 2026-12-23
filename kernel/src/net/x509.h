#ifndef AIOS_X509_H
#define AIOS_X509_H

#include <stddef.h>
#include <stdint.h>
#include "net/pubkey.h"

#define X509_MAX_CHAIN 10

typedef enum {
    X509_OK = 0,
    X509_ERR_NOMEM,
    X509_ERR_PARSE,
    X509_ERR_UNSUPPORTED,
    X509_ERR_CLOCK,
    X509_ERR_EXPIRED,
    X509_ERR_NOT_YET_VALID,
    X509_ERR_HOSTNAME,
    X509_ERR_USAGE,
    X509_ERR_CONSTRAINT,
    X509_ERR_SIGNATURE,
    X509_ERR_REVOKED,
    X509_ERR_UNTRUSTED
} X509Err;

typedef struct {
    const uint8_t *der;
    size_t         len;
} X509Blob;

#define X509_HELPERS 3
extern const X509Blob g_ca_helpers[X509_HELPERS]; /* extra intermediates, untrusted (ca_helpers.c) */

/* Embedded trust anchor (generated: net/ca_roots.c) */
typedef struct {
    const char    *name;
    const uint8_t *subject;     /* DER Name */
    const uint8_t *spki;        /* DER SubjectPublicKeyInfo */
    uint16_t       subject_len;
    uint16_t       spki_len;
    int64_t        not_after;
} CaRoot;

extern const CaRoot   g_ca_roots[];
extern const uint32_t g_ca_root_count;
extern const int64_t  g_ca_roots_built; /* no plausible clock is earlier than this */

/* Verify certs[0] (leaf) for host at Unix time now, using certs[1..] as possible
 * intermediates and the embedded roots as trust anchors. On success *leaf_key
 * points into certs[0].der and *root_name names the anchor. */
X509Err x509_verify(const X509Blob *certs, int count, const char *host, int64_t now,
                    PubKey *leaf_key, const char **root_name);

/* Readable issuer (organisation, common name) of a certificate; empty if malformed */
void x509_issuer(const X509Blob *cert, char *out, size_t cap);

const char *x509_strerror(X509Err e);

#endif
