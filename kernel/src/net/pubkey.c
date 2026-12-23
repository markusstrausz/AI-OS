#include "net/pubkey.h"
#include "net/sha2.h"
#include "lib/kstring.h"
#include "mm/heap.h"

/* =========================================================================
 * RSA (2048..4096 bit) and ECDSA (P-256 / P-384) signature verification.
 * Numbers are little-endian arrays of 64-bit limbs in Montgomery arithmetic.
 * ========================================================================= */

typedef unsigned __int128 u128;

#define RSA_MIN_BYTES 256u
#define RSA_MAX_BYTES 512u
#define BN_MAX        (RSA_MAX_BYTES / 8u)
#define EC_MAX        6

/* --- Multi-precision helpers --- */
static uint64_t bn_add(uint64_t *r, const uint64_t *a, const uint64_t *b, int n)
{
    uint64_t c = 0;
    for (int i = 0; i < n; ++i) {
        u128 t = (u128)a[i] + b[i] + c;
        r[i] = (uint64_t)t;
        c = (uint64_t)(t >> 64);
    }
    return c;
}

static uint64_t bn_sub(uint64_t *r, const uint64_t *a, const uint64_t *b, int n)
{
    uint64_t bw = 0;
    for (int i = 0; i < n; ++i) {
        u128 t = (u128)a[i] - b[i] - bw;
        r[i] = (uint64_t)t;
        bw = (uint64_t)(t >> 64) & 1u;
    }
    return bw;
}

static int bn_cmp(const uint64_t *a, const uint64_t *b, int n)
{
    for (int i = n - 1; i >= 0; --i) {
        if (a[i] != b[i]) return a[i] > b[i] ? 1 : -1;
    }
    return 0;
}

static int bn_is_zero(const uint64_t *a, int n)
{
    for (int i = 0; i < n; ++i) if (a[i]) return 0;
    return 1;
}

static void bn_copy(uint64_t *r, const uint64_t *a, int n)
{
    for (int i = 0; i < n; ++i) r[i] = a[i];
}

/* Big-endian bytes -> n limbs; len must be <= n * 8 */
static void bn_from_be(uint64_t *r, int n, const uint8_t *be, size_t len)
{
    for (int i = 0; i < n; ++i) r[i] = 0;
    for (size_t i = 0; i < len; ++i)
        r[i / 8] |= (uint64_t)be[len - 1 - i] << ((i % 8) * 8);
}

static void bn_to_be(uint8_t *be, size_t len, const uint64_t *a)
{
    for (size_t i = 0; i < len; ++i)
        be[len - 1 - i] = (uint8_t)(a[i / 8] >> ((i % 8) * 8));
}

static void mod_add(uint64_t *r, const uint64_t *a, const uint64_t *b, const uint64_t *m, int n)
{
    uint64_t c = bn_add(r, a, b, n);
    if (c || bn_cmp(r, m, n) >= 0) bn_sub(r, r, m, n);
}

static void mod_sub(uint64_t *r, const uint64_t *a, const uint64_t *b, const uint64_t *m, int n)
{
    if (bn_sub(r, a, b, n)) bn_add(r, r, m, n);
}

/* -m^-1 mod 2^64 for odd m (Newton iteration) */
static uint64_t mont_m0inv(uint64_t m0)
{
    uint64_t x = 1;
    for (int i = 0; i < 6; ++i) x *= 2u - m0 * x;
    return (uint64_t)0 - x;
}

/* R^2 mod m with R = 2^(64n); the top bit of m must be set */
static void mont_rr(uint64_t *rr, const uint64_t *m, int n)
{
    for (int i = 0; i < n; ++i) rr[i] = 0;
    rr[0] = 1;
    for (int i = 0; i < 128 * n; ++i) mod_add(rr, rr, rr, m, n);
}

/* r = a * b / R mod m (CIOS); r may alias a or b */
static void mont_mul(uint64_t *r, const uint64_t *a, const uint64_t *b,
                     const uint64_t *m, uint64_t m0inv, int n)
{
    uint64_t t[BN_MAX + 2];
    for (int i = 0; i < n + 2; ++i) t[i] = 0;
    for (int i = 0; i < n; ++i) {
        uint64_t c = 0;
        for (int j = 0; j < n; ++j) {
            u128 v = (u128)a[j] * b[i] + t[j] + c;
            t[j] = (uint64_t)v;
            c = (uint64_t)(v >> 64);
        }
        u128 v = (u128)t[n] + c;
        t[n] = (uint64_t)v;
        t[n + 1] = (uint64_t)(v >> 64);

        uint64_t q = t[0] * m0inv;
        v = (u128)q * m[0] + t[0];
        c = (uint64_t)(v >> 64);
        for (int j = 1; j < n; ++j) {
            v = (u128)q * m[j] + t[j] + c;
            t[j - 1] = (uint64_t)v;
            c = (uint64_t)(v >> 64);
        }
        v = (u128)t[n] + c;
        t[n - 1] = (uint64_t)v;
        t[n] = t[n + 1] + (uint64_t)(v >> 64);
    }
    if (t[n] || bn_cmp(t, m, n) >= 0) bn_sub(r, t, m, n);
    else bn_copy(r, t, n);
}

/* --- RSA --- */
typedef struct {
    uint64_t m[BN_MAX], rr[BN_MAX], base[BN_MAX], acc[BN_MAX];
    uint8_t  em[RSA_MAX_BYTES];
    uint8_t  db[RSA_MAX_BYTES];
} RsaWork;

/* w->em = sig^e mod n, k->n_len bytes. Returns 1 on success. */
static int rsa_public(RsaWork *w, const PubKey *k, const uint8_t *sig, size_t sig_len)
{
    size_t len = k->n_len;
    if (k->type != PK_RSA || len < RSA_MIN_BYTES || len > RSA_MAX_BYTES || (len % 8u) != 0)
        return 0;
    if (!(k->n[0] & 0x80u) || !(k->n[len - 1] & 1u) || k->e < 3 || !(k->e & 1u) || sig_len != len)
        return 0;

    int n = (int)(len / 8u);
    bn_from_be(w->m, n, k->n, len);
    bn_from_be(w->base, n, sig, len);
    if (bn_cmp(w->base, w->m, n) >= 0)
        return 0;

    uint64_t m0 = mont_m0inv(w->m[0]);
    mont_rr(w->rr, w->m, n);
    mont_mul(w->base, w->base, w->rr, w->m, m0, n);
    bn_copy(w->acc, w->base, n);
    int bit = 63;
    while (!((k->e >> bit) & 1u)) --bit;
    for (--bit; bit >= 0; --bit) {
        mont_mul(w->acc, w->acc, w->acc, w->m, m0, n);
        if ((k->e >> bit) & 1u) mont_mul(w->acc, w->acc, w->base, w->m, m0, n);
    }
    for (int i = 0; i < n; ++i) w->rr[i] = 0;
    w->rr[0] = 1;
    mont_mul(w->acc, w->acc, w->rr, w->m, m0, n);
    bn_to_be(w->em, len, w->acc);
    return 1;
}

int rsa_pkcs1_verify(const PubKey *k, size_t hash_len, const uint8_t *hash,
                     const uint8_t *sig, size_t sig_len)
{
    /* DigestInfo prefix; bytes 1, 14 and 18 depend on the hash */
    uint8_t di[19] = { 0x30, 0, 0x30, 0x0d, 0x06, 0x09, 0x60, 0x86, 0x48, 0x01,
                       0x65, 0x03, 0x04, 0x02, 0, 0x05, 0x00, 0x04, 0 };
    if (hash_len != 32 && hash_len != 48 && hash_len != 64)
        return 0;
    di[1]  = (uint8_t)(17u + hash_len);
    di[14] = (hash_len == 32) ? 1 : (hash_len == 48) ? 2 : 3;
    di[18] = (uint8_t)hash_len;

    RsaWork *w = (RsaWork *)kmalloc(sizeof(RsaWork));
    if (!w) return 0;
    int ok = rsa_public(w, k, sig, sig_len);
    if (ok) {
        /* Rebuild the one valid encoding and compare all of it */
        size_t len = k->n_len, ps_end = len - hash_len - sizeof(di) - 1;
        w->db[0] = 0x00;
        w->db[1] = 0x01;
        kmemset(w->db + 2, 0xFF, ps_end - 2);
        w->db[ps_end] = 0x00;
        kmemcpy(w->db + ps_end + 1, di, sizeof(di));
        kmemcpy(w->db + ps_end + 1 + sizeof(di), hash, hash_len);
        ok = (kmemcmp(w->em, w->db, len) == 0);
    }
    kfree(w);
    return ok;
}

/* RSASSA-PSS with MGF1 = same hash and salt length = hash length (RFC 8446 4.2.3) */
int rsa_pss_verify(const PubKey *k, size_t hash_len, const uint8_t *hash,
                   const uint8_t *sig, size_t sig_len)
{
    if (hash_len != 32 && hash_len != 48 && hash_len != 64)
        return 0;
    RsaWork *w = (RsaWork *)kmalloc(sizeof(RsaWork));
    if (!w) return 0;
    int ok = rsa_public(w, k, sig, sig_len);
    if (ok) {
        size_t len = k->n_len, db_len = len - hash_len - 1;
        const uint8_t *h = w->em + db_len;
        uint8_t buf[8 + 2 * SHA2_MAX_LEN], dig[SHA2_MAX_LEN];

        ok = (w->em[len - 1] == 0xBC) && !(w->em[0] & 0x80u);
        kmemcpy(buf, h, hash_len);
        for (size_t off = 0, ctr = 0; off < db_len; off += hash_len, ++ctr) {
            buf[hash_len] = 0;
            buf[hash_len + 1] = 0;
            buf[hash_len + 2] = 0;
            buf[hash_len + 3] = (uint8_t)ctr;
            sha2_digest(hash_len, buf, hash_len + 4, dig);
            for (size_t i = 0; i < hash_len && off + i < db_len; ++i)
                w->db[off + i] = w->em[off + i] ^ dig[i];
        }
        w->db[0] &= 0x7Fu;
        size_t one = db_len - hash_len - 1;
        for (size_t i = 0; i < one; ++i) if (w->db[i]) ok = 0;
        if (w->db[one] != 0x01) ok = 0;

        kmemset(buf, 0, 8);
        kmemcpy(buf + 8, hash, hash_len);
        kmemcpy(buf + 8 + hash_len, w->db + one + 1, hash_len);
        sha2_digest(hash_len, buf, 8 + 2 * hash_len, dig);
        if (kmemcmp(dig, h, hash_len) != 0) ok = 0;
    }
    kfree(w);
    return ok;
}

/* --- ECDSA over y^2 = x^3 - 3x + b --- */
typedef struct {
    int      n;
    uint64_t p[EC_MAX], order[EC_MAX], b[EC_MAX], gx[EC_MAX], gy[EC_MAX];
} Curve;

static const Curve CURVES[2] = {
    { /* P-256 */
        4,
        { 0xffffffffffffffffULL, 0x00000000ffffffffULL, 0x0000000000000000ULL, 0xffffffff00000001ULL },
        { 0xf3b9cac2fc632551ULL, 0xbce6faada7179e84ULL, 0xffffffffffffffffULL, 0xffffffff00000000ULL },
        { 0x3bce3c3e27d2604bULL, 0x651d06b0cc53b0f6ULL, 0xb3ebbd55769886bcULL, 0x5ac635d8aa3a93e7ULL },
        { 0xf4a13945d898c296ULL, 0x77037d812deb33a0ULL, 0xf8bce6e563a440f2ULL, 0x6b17d1f2e12c4247ULL },
        { 0xcbb6406837bf51f5ULL, 0x2bce33576b315eceULL, 0x8ee7eb4a7c0f9e16ULL, 0x4fe342e2fe1a7f9bULL }
    },
    { /* P-384 */
        6,
        { 0x00000000ffffffffULL, 0xffffffff00000000ULL, 0xfffffffffffffffeULL, 0xffffffffffffffffULL, 0xffffffffffffffffULL, 0xffffffffffffffffULL },
        { 0xecec196accc52973ULL, 0x581a0db248b0a77aULL, 0xc7634d81f4372ddfULL, 0xffffffffffffffffULL, 0xffffffffffffffffULL, 0xffffffffffffffffULL },
        { 0x2a85c8edd3ec2aefULL, 0xc656398d8a2ed19dULL, 0x0314088f5013875aULL, 0x181d9c6efe814112ULL, 0x988e056be3f82d19ULL, 0xb3312fa7e23ee7e4ULL },
        { 0x3a545e3872760ab7ULL, 0x5502f25dbf55296cULL, 0x59f741e082542a38ULL, 0x6e1d3b628ba79b98ULL, 0x8eb1c71ef320ad74ULL, 0xaa87ca22be8b0537ULL },
        { 0x7a431d7c90ea0e5fULL, 0x0a60b1ce1d7e819dULL, 0xe9da3113b5f0b8c0ULL, 0xf8f41dbd289a147cULL, 0x5d9e98bf9292dc29ULL, 0x3617de4a96262c6fULL }
    },
};

typedef struct { uint64_t x[EC_MAX], y[EC_MAX], z[EC_MAX]; } EcPt; /* Jacobian, z = 0: infinity */

typedef struct {
    const Curve *c;
    int      n;
    uint64_t m0, rr[EC_MAX], one[EC_MAX];
    EcPt     g, q, gq, acc;
} EcWork;

#define FM(r, a, b) mont_mul(r, a, b, w->c->p, w->m0, w->n)
#define FA(r, a, b) mod_add(r, a, b, w->c->p, w->n)
#define FS(r, a, b) mod_sub(r, a, b, w->c->p, w->n)

static void ec_double(const EcWork *w, EcPt *r, const EcPt *p)
{
    if (bn_is_zero(p->z, w->n)) { *r = *p; return; }
    uint64_t delta[EC_MAX], gamma[EC_MAX], beta[EC_MAX], alpha[EC_MAX], t[EC_MAX], u[EC_MAX];
    FM(delta, p->z, p->z);
    FM(gamma, p->y, p->y);
    FM(beta, p->x, gamma);
    FS(t, p->x, delta);
    FA(u, p->x, delta);
    FM(alpha, t, u);
    FA(t, alpha, alpha);
    FA(alpha, alpha, t);                 /* 3 (x - z^2)(x + z^2) */
    FA(t, p->y, p->z);
    FM(t, t, t);
    FS(t, t, gamma);
    FS(r->z, t, delta);                  /* 2yz */
    FA(beta, beta, beta);
    FA(beta, beta, beta);                /* 4 beta */
    FM(t, alpha, alpha);
    FS(t, t, beta);
    FS(r->x, t, beta);
    FS(t, beta, r->x);
    FM(t, alpha, t);
    FM(gamma, gamma, gamma);
    FA(gamma, gamma, gamma);
    FA(gamma, gamma, gamma);
    FA(gamma, gamma, gamma);             /* 8 gamma^2 */
    FS(r->y, t, gamma);
}

static void ec_add(const EcWork *w, EcPt *r, const EcPt *p, const EcPt *q)
{
    if (bn_is_zero(p->z, w->n)) { *r = *q; return; }
    if (bn_is_zero(q->z, w->n)) { *r = *p; return; }
    uint64_t z1[EC_MAX], z2[EC_MAX], u1[EC_MAX], h[EC_MAX], s1[EC_MAX], rr[EC_MAX], t[EC_MAX], hh[EC_MAX];
    FM(z1, p->z, p->z);
    FM(z2, q->z, q->z);
    FM(u1, p->x, z2);
    FM(h, q->x, z1);
    FM(s1, p->y, z2);
    FM(s1, s1, q->z);
    FM(rr, q->y, z1);
    FM(rr, rr, p->z);
    FS(h, h, u1);
    FS(rr, rr, s1);
    if (bn_is_zero(h, w->n)) {
        if (bn_is_zero(rr, w->n)) { ec_double(w, r, p); return; }
        kmemset(r, 0, sizeof(*r));
        return;
    }
    FM(t, p->z, q->z);
    FM(r->z, t, h);
    FM(hh, h, h);
    FM(u1, u1, hh);                      /* u1 h^2 */
    FM(hh, hh, h);                       /* h^3 */
    FM(t, rr, rr);
    FS(t, t, hh);
    FS(t, t, u1);
    FS(r->x, t, u1);
    FS(t, u1, r->x);
    FM(t, rr, t);
    FM(s1, s1, hh);
    FS(r->y, t, s1);
}

/* Field setup, then X || Y -> Montgomery form; returns 0 if not on the curve */
static int ec_load(EcWork *w, EcPt *q, const uint8_t *xy)
{
    const Curve *c = w->c;
    int n = w->n;
    size_t bytes = (size_t)n * 8u;
    uint64_t t[EC_MAX], v[EC_MAX];
    w->m0 = mont_m0inv(c->p[0]);
    mont_rr(w->rr, c->p, n);
    kmemset(t, 0, sizeof(t));
    t[0] = 1;
    FM(w->one, t, w->rr);
    bn_from_be(q->x, n, xy, bytes);
    bn_from_be(q->y, n, xy + bytes, bytes);
    if (bn_cmp(q->x, c->p, n) >= 0 || bn_cmp(q->y, c->p, n) >= 0) return 0;
    FM(q->x, q->x, w->rr);
    FM(q->y, q->y, w->rr);
    bn_copy(q->z, w->one, n);
    FM(t, q->x, q->x);
    FS(t, t, w->one);
    FS(t, t, w->one);
    FS(t, t, w->one);
    FM(t, t, q->x);
    FM(v, c->b, w->rr);
    FA(t, t, v);
    FM(v, q->y, q->y);
    if (bn_cmp(t, v, n) != 0) return 0;
    return 1;
}

/* r = a^(m-2) in Montgomery form, m prime */
static void mont_inv(uint64_t *r, const uint64_t *a, const uint64_t *m, uint64_t m0, int n)
{
    uint64_t e[EC_MAX], two[EC_MAX] = { 2 }, base[EC_MAX];
    bn_sub(e, m, two, n);
    bn_copy(base, a, n);
    bn_copy(r, a, n);
    for (int i = 64 * n - 2; i >= 0; --i) { /* top bit of m (and of m-2) is set */
        mont_mul(r, r, r, m, m0, n);
        if ((e[i / 64] >> (i % 64)) & 1u) mont_mul(r, r, base, m, m0, n);
    }
}

/* Strict DER INTEGER, positive, at most n limbs. Advances *p. */
static int der_uint(const uint8_t **p, const uint8_t *end, uint64_t *out, int n)
{
    const uint8_t *q = *p;
    if (end - q < 3 || q[0] != 0x02 || q[1] == 0 || q[1] >= 0x80) return 0;
    size_t len = q[1];
    q += 2;
    if ((size_t)(end - q) < len || (q[0] & 0x80u)) return 0;
    *p = q + len;
    if (q[0] == 0 && len > 1) {
        if (!(q[1] & 0x80u)) return 0;
        ++q; --len;
    }
    if (len > (size_t)n * 8u) return 0;
    bn_from_be(out, n, q, len);
    return 1;
}

static int ecdsa_verify_work(EcWork *w, const PubKey *k, size_t hash_len, const uint8_t *hash,
                             const uint8_t *sig, size_t sig_len)
{
    const Curve *c = w->c;
    int n = w->n;
    size_t bytes = (size_t)n * 8u;
    if (k->point_len != 2 * bytes) return 0;

    /* SEQUENCE { INTEGER r, INTEGER s } - always < 128 bytes for these curves */
    uint64_t r[EC_MAX], s[EC_MAX], e[EC_MAX];
    if (sig_len < 8 || sig[0] != 0x30 || sig[1] >= 0x80 || (size_t)sig[1] + 2u != sig_len) return 0;
    const uint8_t *p = sig + 2, *end = sig + sig_len;
    if (!der_uint(&p, end, r, n) || !der_uint(&p, end, s, n) || p != end) return 0;
    if (bn_is_zero(r, n) || bn_is_zero(s, n) ||
        bn_cmp(r, c->order, n) >= 0 || bn_cmp(s, c->order, n) >= 0) return 0;

    /* u1 = e/s, u2 = r/s mod order */
    size_t hl = hash_len < bytes ? hash_len : bytes;
    bn_from_be(e, n, hash, hl);
    if (bn_cmp(e, c->order, n) >= 0) bn_sub(e, e, c->order, n);
    uint64_t u1[EC_MAX], u2[EC_MAX], t[EC_MAX], v[EC_MAX];
    uint64_t n0 = mont_m0inv(c->order[0]);
    mont_rr(t, c->order, n);
    mont_mul(s, s, t, c->order, n0, n);
    mont_inv(v, s, c->order, n0, n);     /* s^-1 * R */
    mont_mul(u1, e, v, c->order, n0, n);
    mont_mul(u2, r, v, c->order, n0, n);

    if (!ec_load(w, &w->q, k->point)) return 0;

    FM(w->g.x, c->gx, w->rr);
    FM(w->g.y, c->gy, w->rr);
    bn_copy(w->g.z, w->one, n);
    ec_add(w, &w->gq, &w->g, &w->q);

    /* acc = u1 G + u2 Q */
    kmemset(&w->acc, 0, sizeof(w->acc));
    for (int i = 64 * n - 1; i >= 0; --i) {
        ec_double(w, &w->acc, &w->acc);
        int b1 = (int)((u1[i / 64] >> (i % 64)) & 1u);
        int b2 = (int)((u2[i / 64] >> (i % 64)) & 1u);
        if (b1 | b2) {
            const EcPt *a = (b1 && b2) ? &w->gq : b1 ? &w->g : &w->q;
            ec_add(w, &w->acc, &w->acc, a);
        }
    }
    if (bn_is_zero(w->acc.z, n)) return 0;

    /* affine x mod order == r ? */
    mont_inv(t, w->acc.z, c->p, w->m0, n);
    FM(t, t, t);
    FM(t, t, w->acc.x);
    kmemset(v, 0, sizeof(v));
    v[0] = 1;
    FM(t, t, v);
    if (bn_cmp(t, c->order, n) >= 0) bn_sub(t, t, c->order, n);
    return bn_cmp(t, r, n) == 0;
}

int ecdsa_verify(const PubKey *k, size_t hash_len, const uint8_t *hash,
                 const uint8_t *sig, size_t sig_len)
{
    if (k->type != PK_EC_P256 && k->type != PK_EC_P384)
        return 0;
    EcWork *w = (EcWork *)kcalloc(1, sizeof(EcWork));
    if (!w) return 0;
    w->c = &CURVES[k->type == PK_EC_P384];
    w->n = w->c->n;
    int ok = ecdsa_verify_work(w, k, hash_len, hash, sig, sig_len);
    kfree(w);
    return ok;
}

int p256_mul(uint8_t out[64], const uint8_t scalar[32], const uint8_t *point)
{
    EcWork *w = (EcWork *)kcalloc(1, sizeof(EcWork));
    if (!w) return 0;
    w->c = &CURVES[0];
    w->n = 4;
    uint8_t g[64];
    if (!point) {
        bn_to_be(g, 32, w->c->gx);
        bn_to_be(g + 32, 32, w->c->gy);
        point = g;
    }
    int ok = ec_load(w, &w->q, point);
    if (ok) {
        for (int i = 0; i < 256; ++i) {
            ec_double(w, &w->acc, &w->acc);
            if ((scalar[i / 8] >> (7 - i % 8)) & 1) ec_add(w, &w->acc, &w->acc, &w->q);
        }
        ok = !bn_is_zero(w->acc.z, 4);
    }
    if (ok) {
        uint64_t zi[EC_MAX], z2[EC_MAX], one[EC_MAX] = { 1 }, t[EC_MAX];
        mont_inv(zi, w->acc.z, w->c->p, w->m0, 4);
        FM(z2, zi, zi);
        FM(t, w->acc.x, z2);
        FM(t, t, one);
        bn_to_be(out, 32, t);
        FM(t, w->acc.y, z2);
        FM(t, t, zi);
        FM(t, t, one);
        bn_to_be(out + 32, 32, t);
    }
    kmemset(w, 0, sizeof(*w));
    kfree(w);
    return ok;
}
