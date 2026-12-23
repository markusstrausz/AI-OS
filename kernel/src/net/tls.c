#include "net/tls.h"
#include "net/net.h"
#include "net/pubkey.h"
#include "net/sha2.h"
#include "net/x509.h"
#include "cpu/rtc.h"
#include "drivers/serial.h"
#include "drivers/timer.h"
#include "lib/kstring.h"
#include "mm/heap.h"

/* =========================================================================
 * AI-OS Freestanding TLS 1.3 / 1.2 Client
 * TLS 1.3 (X25519 only):
 *   - 0x1303: TLS_CHACHA20_POLY1305_SHA256
 *   - 0x1301: TLS_AES_128_GCM_SHA256
 * TLS 1.2 cipher suites:
 *   - 0xCCA8: TLS_ECDHE_RSA_WITH_CHACHA20_POLY1305_SHA256
 *   - 0xCCA9: TLS_ECDHE_ECDSA_WITH_CHACHA20_POLY1305_SHA256
 *   - 0xC02F: TLS_ECDHE_RSA_WITH_AES_128_GCM_SHA256
 *   - 0xC02B: TLS_ECDHE_ECDSA_WITH_AES_128_GCM_SHA256
 * Key exchange curves: X25519 (0x001D), secp256r1 / P-256 (0x0017)
 * ========================================================================= */

#define TLS_CT_CHANGE_CIPHER 20
#define TLS_CT_ALERT         21
#define TLS_CT_HANDSHAKE     22
#define TLS_CT_APPDATA       23

#define TLS_HS_CLIENT_HELLO  1
#define TLS_HS_SERVER_HELLO  2
#define TLS_HS_CERTIFICATE   11
#define TLS_HS_SERVER_KEX    12
#define TLS_HS_CERT_REQUEST  13
#define TLS_HS_SERVER_DONE   14
#define TLS_HS_CLIENT_KEX    16
#define TLS_HS_FINISHED      20
#define TLS_HS_CERT_VERIFY   15
#define TLS_HS_KEY_UPDATE    24

#define CS_ECDHE_ECDSA_AES128_GCM    0xC02Bu
#define CS_ECDHE_RSA_AES128_GCM      0xC02Fu
#define CS_ECDHE_RSA_CHACHA20        0xCCA8u
#define CS_ECDHE_ECDSA_CHACHA20      0xCCA9u

#define CS_TLS13_AES128_GCM          0x1301u
#define CS_TLS13_CHACHA20            0x1303u

#define CURVE_SECP256R1 0x0017u
#define CURVE_X25519    0x001Du

#define TLS_MAX_HANDSHAKE_MSG 65536u
#define TLS_NTP_RETRY_MS      60000u

static const char *g_tls_error = "ok";

/* --- Endian & PRNG helpers --- */
static inline uint32_t get_be32(const uint8_t *p)
{
    return ((uint32_t)p[0] << 24) | ((uint32_t)p[1] << 16) | ((uint32_t)p[2] << 8) | p[3];
}
static inline uint16_t get_be16(const uint8_t *p)
{
    return (uint16_t)(((uint16_t)p[0] << 8) | p[1]);
}
static inline void put_be16(uint8_t *p, uint16_t v)
{
    p[0] = (uint8_t)(v >> 8);
    p[1] = (uint8_t)(v & 0xFF);
}
static inline void put_be24(uint8_t *p, uint32_t v)
{
    p[0] = (uint8_t)((v >> 16) & 0xFF);
    p[1] = (uint8_t)((v >> 8) & 0xFF);
    p[2] = (uint8_t)(v & 0xFF);
}
static inline void put_be32(uint8_t *p, uint32_t v)
{
    p[0] = (uint8_t)(v >> 24);
    p[1] = (uint8_t)((v >> 16) & 0xFF);
    p[2] = (uint8_t)((v >> 8) & 0xFF);
    p[3] = (uint8_t)(v & 0xFF);
}
static inline void put_be64(uint8_t *p, uint64_t v)
{
    put_be32(p, (uint32_t)(v >> 32));
    put_be32(p + 4, (uint32_t)(v & 0xFFFFFFFFu));
}
static inline uint32_t get_le32(const uint8_t *p)
{
    return (uint32_t)p[0] | ((uint32_t)p[1] << 8) | ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24);
}
static inline void put_le32(uint8_t *p, uint32_t v)
{
    p[0] = (uint8_t)(v & 0xFF);
    p[1] = (uint8_t)((v >> 8) & 0xFF);
    p[2] = (uint8_t)((v >> 16) & 0xFF);
    p[3] = (uint8_t)(v >> 24);
}
static inline uint32_t rotl32(uint32_t x, int n) { return (x << n) | (x >> (32 - n)); }

static void hmac_sha256(const uint8_t *key, size_t key_len, const uint8_t *msg, size_t msg_len, uint8_t out[32])
{
    uint8_t k0[64], ipad[64], opad[64];
    kmemset(k0, 0, 64);
    if (key_len > 64) {
        Sha256Ctx c; sha256_init(&c); sha256_update(&c, key, key_len); sha256_final(&c, k0);
    } else {
        kmemcpy(k0, key, key_len);
    }
    for (int i = 0; i < 64; ++i) { ipad[i] = k0[i] ^ 0x36u; opad[i] = k0[i] ^ 0x5cu; }
    uint8_t inner[32];
    Sha256Ctx c;
    sha256_init(&c); sha256_update(&c, ipad, 64); sha256_update(&c, msg, msg_len); sha256_final(&c, inner);
    sha256_init(&c); sha256_update(&c, opad, 64); sha256_update(&c, inner, 32); sha256_final(&c, out);
}

static void tls_prf_sha256(const uint8_t *secret, size_t slen, const char *label,
                           const uint8_t *seed, size_t seed_len, uint8_t *out, size_t out_len)
{
    size_t llen = kstrlen(label);
    size_t tot_seed = llen + seed_len;
    uint8_t *ls = (uint8_t *)kmalloc(tot_seed);
    uint8_t *a_buf = (uint8_t *)kmalloc(32 + tot_seed);
    if (!ls || !a_buf) {
        if (ls) kfree(ls);
        if (a_buf) kfree(a_buf);
        return;
    }
    kmemcpy(ls, label, llen);
    kmemcpy(ls + llen, seed, seed_len);

    uint8_t A[32];
    hmac_sha256(secret, slen, ls, tot_seed, A);

    size_t pos = 0;
    while (pos < out_len) {
        kmemcpy(a_buf, A, 32);
        kmemcpy(a_buf + 32, ls, tot_seed);
        uint8_t block[32];
        hmac_sha256(secret, slen, a_buf, 32 + tot_seed, block);
        size_t cp = (out_len - pos < 32) ? (out_len - pos) : 32;
        kmemcpy(out + pos, block, cp);
        pos += cp;
        hmac_sha256(secret, slen, A, 32, A);
    }
    kfree(ls);
    kfree(a_buf);
}

/* --- CSPRNG (RDRAND + RDTSC + SHA-256 whitening) --- */
static void csprng_bytes(uint8_t *out, size_t len)
{
    uint32_t eax, ebx, ecx, edx;
    __asm__ volatile("cpuid" : "=a"(eax), "=b"(ebx), "=c"(ecx), "=d"(edx) : "a"(1), "c"(0));
    int has_rdrand = (ecx & (1u << 30)) != 0;

    static uint64_t ctr = 1;
    uint8_t seed[40];
    uint8_t digest[32];
    size_t pos = 0;
    while (pos < len) {
        for (int i = 0; i < 4; ++i) {
            uint64_t v = 0;
            if (has_rdrand) {
                uint8_t ok = 0;
                __asm__ volatile("rdrand %0; setc %1" : "=r"(v), "=qm"(ok));
                if (!ok) v = 0;
            }
            if (!v) {
                uint32_t lo = 0, hi = 0;
                __asm__ volatile("rdtsc" : "=a"(lo), "=d"(hi));
                v = (((uint64_t)hi << 32) | lo) ^ (timer_uptime_ms() * 0x9E3779B97F4A7C15ULL);
            }
            kmemcpy(seed + i * 8, &v, 8);
        }
        put_be64(seed + 32, ctr++);
        Sha256Ctx c; sha256_init(&c); sha256_update(&c, seed, sizeof(seed)); sha256_final(&c, digest);
        size_t cp = (len - pos < 32) ? (len - pos) : 32;
        kmemcpy(out + pos, digest, cp);
        pos += cp;
    }
}

/* --- ChaCha20 & Poly1305 (RFC 8439) --- */
#define QR(a, b, c, d) \
    a += b; d ^= a; d = rotl32(d, 16); \
    c += d; b ^= c; b = rotl32(b, 12); \
    a += b; d ^= a; d = rotl32(d, 8);  \
    c += d; b ^= c; b = rotl32(b, 7);

static void chacha20_block(const uint8_t key[32], uint32_t counter, const uint8_t nonce[12], uint8_t out[64])
{
    uint32_t s[16], x[16];
    s[0] = 0x61707865u; s[1] = 0x3320646eu; s[2] = 0x79622d32u; s[3] = 0x6b206574u;
    for (int i = 0; i < 8; ++i) s[4 + i] = get_le32(key + i * 4);
    s[12] = counter;
    for (int i = 0; i < 3; ++i) s[13 + i] = get_le32(nonce + i * 4);
    for (int i = 0; i < 16; ++i) x[i] = s[i];
    for (int i = 0; i < 10; ++i) {
        QR(x[0], x[4], x[8],  x[12]);
        QR(x[1], x[5], x[9],  x[13]);
        QR(x[2], x[6], x[10], x[14]);
        QR(x[3], x[7], x[11], x[15]);
        QR(x[0], x[5], x[10], x[15]);
        QR(x[1], x[6], x[11], x[12]);
        QR(x[2], x[7], x[8],  x[13]);
        QR(x[3], x[4], x[9],  x[14]);
    }
    for (int i = 0; i < 16; ++i) put_le32(out + i * 4, x[i] + s[i]);
}

static void chacha20_xor(const uint8_t key[32], uint32_t counter, const uint8_t nonce[12],
                         const uint8_t *in, uint8_t *out, size_t len)
{
    uint8_t blk[64];
    size_t off = 0;
    while (off < len) {
        chacha20_block(key, counter++, nonce, blk);
        size_t chunk = (len - off < 64) ? (len - off) : 64;
        for (size_t i = 0; i < chunk; ++i) out[off + i] = in[off + i] ^ blk[i];
        off += chunk;
    }
}

typedef struct {
    uint32_t r[5];
    uint32_t h[5];
    uint32_t pad[4];
    uint8_t  buf[16];
    size_t   buf_len;
} Poly1305Ctx;

static void poly1305_init(Poly1305Ctx *st, const uint8_t key[32])
{
    uint32_t t0 = get_le32(key + 0)  & 0x0fffffffu;
    uint32_t t1 = get_le32(key + 4)  & 0x0ffffffcu;
    uint32_t t2 = get_le32(key + 8)  & 0x0ffffffcu;
    uint32_t t3 = get_le32(key + 12) & 0x0ffffffcu;
    st->r[0] =  t0                        & 0x3ffffffu;
    st->r[1] = ((t0 >> 26) | (t1 << 6))   & 0x3ffffffu;
    st->r[2] = ((t1 >> 20) | (t2 << 12))  & 0x3ffffffu;
    st->r[3] = ((t2 >> 14) | (t3 << 18))  & 0x3ffffffu;
    st->r[4] =  (t3 >> 8)                 & 0x3ffffffu;
    for (int i = 0; i < 5; ++i) st->h[i] = 0;
    for (int i = 0; i < 4; ++i) st->pad[i] = get_le32(key + 16 + i * 4);
    st->buf_len = 0;
}

static void poly1305_blocks(Poly1305Ctx *st, const uint8_t *m, size_t bytes, int is_final)
{
    uint32_t hibit = is_final ? 0u : (1u << 24);
    uint32_t r0 = st->r[0], r1 = st->r[1], r2 = st->r[2], r3 = st->r[3], r4 = st->r[4];
    uint32_t s1 = r1 * 5, s2 = r2 * 5, s3 = r3 * 5, s4 = r4 * 5;
    uint32_t h0 = st->h[0], h1 = st->h[1], h2 = st->h[2], h3 = st->h[3], h4 = st->h[4];

    while (bytes >= 16) {
        uint32_t t0 = get_le32(m + 0), t1 = get_le32(m + 4), t2 = get_le32(m + 8), t3 = get_le32(m + 12);
        h0 +=  t0                        & 0x3ffffffu;
        h1 += ((t0 >> 26) | (t1 << 6))   & 0x3ffffffu;
        h2 += ((t1 >> 20) | (t2 << 12))  & 0x3ffffffu;
        h3 += ((t2 >> 14) | (t3 << 18))  & 0x3ffffffu;
        h4 +=  (t3 >> 8) | hibit;

        uint64_t d0 = (uint64_t)h0*r0 + (uint64_t)h1*s4 + (uint64_t)h2*s3 + (uint64_t)h3*s2 + (uint64_t)h4*s1;
        uint64_t d1 = (uint64_t)h0*r1 + (uint64_t)h1*r0 + (uint64_t)h2*s4 + (uint64_t)h3*s3 + (uint64_t)h4*s2;
        uint64_t d2 = (uint64_t)h0*r2 + (uint64_t)h1*r1 + (uint64_t)h2*r0 + (uint64_t)h3*s4 + (uint64_t)h4*s3;
        uint64_t d3 = (uint64_t)h0*r3 + (uint64_t)h1*r2 + (uint64_t)h2*r1 + (uint64_t)h3*r0 + (uint64_t)h4*s4;
        uint64_t d4 = (uint64_t)h0*r4 + (uint64_t)h1*r3 + (uint64_t)h2*r2 + (uint64_t)h3*r1 + (uint64_t)h4*r0;

        uint32_t c;
        c = (uint32_t)(d0 >> 26); h0 = (uint32_t)d0 & 0x3ffffffu; d1 += c;
        c = (uint32_t)(d1 >> 26); h1 = (uint32_t)d1 & 0x3ffffffu; d2 += c;
        c = (uint32_t)(d2 >> 26); h2 = (uint32_t)d2 & 0x3ffffffu; d3 += c;
        c = (uint32_t)(d3 >> 26); h3 = (uint32_t)d3 & 0x3ffffffu; d4 += c;
        c = (uint32_t)(d4 >> 26); h4 = (uint32_t)d4 & 0x3ffffffu; h0 += c * 5;
        c = h0 >> 26; h0 &= 0x3ffffffu; h1 += c;

        m += 16; bytes -= 16;
    }
    st->h[0] = h0; st->h[1] = h1; st->h[2] = h2; st->h[3] = h3; st->h[4] = h4;
}

static void poly1305_update(Poly1305Ctx *st, const uint8_t *m, size_t len)
{
    if (st->buf_len > 0) {
        size_t take = (16 - st->buf_len < len) ? (16 - st->buf_len) : len;
        kmemcpy(st->buf + st->buf_len, m, take);
        st->buf_len += take; m += take; len -= take;
        if (st->buf_len == 16) { poly1305_blocks(st, st->buf, 16, 0); st->buf_len = 0; }
    }
    if (len >= 16) {
        size_t full = len & ~(size_t)15u;
        poly1305_blocks(st, m, full, 0);
        m += full; len -= full;
    }
    if (len > 0) {
        kmemcpy(st->buf, m, len);
        st->buf_len = len;
    }
}

static void poly1305_final(Poly1305Ctx *st, uint8_t tag[16])
{
    if (st->buf_len > 0) {
        size_t i = st->buf_len;
        st->buf[i++] = 1;
        while (i < 16) st->buf[i++] = 0;
        poly1305_blocks(st, st->buf, 16, 1);
    }
    uint32_t h0 = st->h[0], h1 = st->h[1], h2 = st->h[2], h3 = st->h[3], h4 = st->h[4];
    uint32_t c;
    c = h1 >> 26; h1 &= 0x3ffffffu; h2 += c;
    c = h2 >> 26; h2 &= 0x3ffffffu; h3 += c;
    c = h3 >> 26; h3 &= 0x3ffffffu; h4 += c;
    c = h4 >> 26; h4 &= 0x3ffffffu; h0 += c * 5;
    c = h0 >> 26; h0 &= 0x3ffffffu; h1 += c;

    uint32_t g0 = h0 + 5; c = g0 >> 26; g0 &= 0x3ffffffu;
    uint32_t g1 = h1 + c; c = g1 >> 26; g1 &= 0x3ffffffu;
    uint32_t g2 = h2 + c; c = g2 >> 26; g2 &= 0x3ffffffu;
    uint32_t g3 = h3 + c; c = g3 >> 26; g3 &= 0x3ffffffu;
    uint32_t g4 = h4 + c - (1u << 26);

    uint32_t mask = (g4 >> 31) - 1u;
    h0 = (h0 & ~mask) | (g0 & mask);
    h1 = (h1 & ~mask) | (g1 & mask);
    h2 = (h2 & ~mask) | (g2 & mask);
    h3 = (h3 & ~mask) | (g3 & mask);
    h4 = (h4 & ~mask) | (g4 & mask);

    uint32_t f0 = (h0) | (h1 << 26);
    uint32_t f1 = (h1 >> 6) | (h2 << 20);
    uint32_t f2 = (h2 >> 12) | (h3 << 14);
    uint32_t f3 = (h3 >> 18) | (h4 << 8);

    uint64_t s;
    s = (uint64_t)f0 + st->pad[0]; f0 = (uint32_t)s;
    s = (uint64_t)f1 + st->pad[1] + (s >> 32); f1 = (uint32_t)s;
    s = (uint64_t)f2 + st->pad[2] + (s >> 32); f2 = (uint32_t)s;
    s = (uint64_t)f3 + st->pad[3] + (s >> 32); f3 = (uint32_t)s;
    put_le32(tag + 0, f0); put_le32(tag + 4, f1); put_le32(tag + 8, f2); put_le32(tag + 12, f3);
}

static void chacha20_poly1305_aead(const uint8_t key[32], const uint8_t nonce[12],
                                   const uint8_t *aad, size_t aad_len,
                                   const uint8_t *in, uint8_t *out, size_t len,
                                   uint8_t tag_out[16], int encrypt)
{
    uint8_t poly_key[64];
    chacha20_block(key, 0, nonce, poly_key);

    if (encrypt)
        chacha20_xor(key, 1, nonce, in, out, len);

    Poly1305Ctx p;
    poly1305_init(&p, poly_key);
    poly1305_update(&p, aad, aad_len);
    static const uint8_t z16[16] = {0};
    if (aad_len % 16) poly1305_update(&p, z16, 16 - (aad_len % 16));
    const uint8_t *ct = encrypt ? out : in;
    poly1305_update(&p, ct, len);
    if (len % 16) poly1305_update(&p, z16, 16 - (len % 16));
    uint8_t lens[16];
    put_le32(lens + 0, (uint32_t)aad_len); put_le32(lens + 4, 0);
    put_le32(lens + 8, (uint32_t)len);     put_le32(lens + 12, 0);
    poly1305_update(&p, lens, 16);
    poly1305_final(&p, tag_out);

    if (!encrypt)
        chacha20_xor(key, 1, nonce, in, out, len);
}

/* --- AES-128 & GCM --- */
static const uint8_t aes_sbox[256] = {
    0x63,0x7c,0x77,0x7b,0xf2,0x6b,0x6f,0xc5,0x30,0x01,0x67,0x2b,0xfe,0xd7,0xab,0x76,
    0xca,0x82,0xc9,0x7d,0xfa,0x59,0x47,0xf0,0xad,0xd4,0xa2,0xaf,0x9c,0xa4,0x72,0xc0,
    0xb7,0xfd,0x93,0x26,0x36,0x3f,0xf7,0xcc,0x34,0xa5,0xe5,0xf1,0x71,0xd8,0x31,0x15,
    0x04,0xc7,0x23,0xc3,0x18,0x96,0x05,0x9a,0x07,0x12,0x80,0xe2,0xeb,0x27,0xb2,0x75,
    0x09,0x83,0x2c,0x1a,0x1b,0x6e,0x5a,0xa0,0x52,0x3b,0xd6,0xb3,0x29,0xe3,0x2f,0x84,
    0x53,0xd1,0x00,0xed,0x20,0xfc,0xb1,0x5b,0x6a,0xcb,0xbe,0x39,0x4a,0x4c,0x58,0xcf,
    0xd0,0xef,0xaa,0xfb,0x43,0x4d,0x33,0x85,0x45,0xf9,0x02,0x7f,0x50,0x3c,0x9f,0xa8,
    0x51,0xa3,0x40,0x8f,0x92,0x9d,0x38,0xf5,0xbc,0xb6,0xda,0x21,0x10,0xff,0xf3,0xd2,
    0xcd,0x0c,0x13,0xec,0x5f,0x97,0x44,0x17,0xc4,0xa7,0x7e,0x3d,0x64,0x5d,0x19,0x73,
    0x60,0x81,0x4f,0xdc,0x22,0x2a,0x90,0x88,0x46,0xee,0xb8,0x14,0xde,0x5e,0x0b,0xdb,
    0xe0,0x32,0x3a,0x0a,0x49,0x06,0x24,0x5c,0xc2,0xd3,0xac,0x62,0x91,0x95,0xe4,0x79,
    0xe7,0xc8,0x37,0x6d,0x8d,0xd5,0x4e,0xa9,0x6c,0x56,0xf4,0xea,0x65,0x7a,0xae,0x08,
    0xba,0x78,0x25,0x2e,0x1c,0xa6,0xb4,0xc6,0xe8,0xdd,0x74,0x1f,0x4b,0xbd,0x8b,0x8a,
    0x70,0x3e,0xb5,0x66,0x48,0x03,0xf6,0x0e,0x61,0x35,0x57,0xb9,0x86,0xc1,0x1d,0x9e,
    0xe1,0xf8,0x98,0x11,0x69,0xd9,0x8e,0x94,0x9b,0x1e,0x87,0xe9,0xce,0x55,0x28,0xdf,
    0x8c,0xa1,0x89,0x0d,0xbf,0xe6,0x42,0x68,0x41,0x99,0x2d,0x0f,0xb0,0x54,0xbb,0x16
};

static uint8_t xtime(uint8_t x) { return (uint8_t)((x << 1) ^ ((x & 0x80) ? 0x1bu : 0x00u)); }

static void aes128_key_expand(const uint8_t key[16], uint8_t rk[176])
{
    static const uint8_t rcon[10] = {0x01,0x02,0x04,0x08,0x10,0x20,0x40,0x80,0x1b,0x36};
    kmemcpy(rk, key, 16);
    for (int i = 4; i < 44; ++i) {
        uint8_t t[4];
        kmemcpy(t, rk + (i - 1) * 4, 4);
        if (i % 4 == 0) {
            uint8_t tmp = t[0];
            t[0] = aes_sbox[t[1]] ^ rcon[i / 4 - 1];
            t[1] = aes_sbox[t[2]];
            t[2] = aes_sbox[t[3]];
            t[3] = aes_sbox[tmp];
        }
        for (int k = 0; k < 4; ++k) rk[i * 4 + k] = rk[(i - 4) * 4 + k] ^ t[k];
    }
}

static void aes128_encrypt_block(const uint8_t rk[176], const uint8_t in[16], uint8_t out[16])
{
    uint8_t s[16];
    for (int i = 0; i < 16; ++i) s[i] = in[i] ^ rk[i];
    for (int r = 1; r <= 10; ++r) {
        for (int i = 0; i < 16; ++i) s[i] = aes_sbox[s[i]];
        uint8_t t;
        t = s[1]; s[1] = s[5]; s[5] = s[9];  s[9]  = s[13]; s[13] = t;
        t = s[2]; s[2] = s[10]; s[10] = t;   t = s[6]; s[6] = s[14]; s[14] = t;
        t = s[15]; s[15] = s[11]; s[11] = s[7]; s[7] = s[3]; s[3] = t;
        if (r < 10) {
            for (int c = 0; c < 4; ++c) {
                uint8_t *col = s + c * 4;
                uint8_t a = col[0], b = col[1], c0 = col[2], d = col[3];
                uint8_t all = a ^ b ^ c0 ^ d;
                col[0] ^= all ^ xtime(a ^ b);
                col[1] ^= all ^ xtime(b ^ c0);
                col[2] ^= all ^ xtime(c0 ^ d);
                col[3] ^= all ^ xtime(d ^ a);
            }
        }
        for (int i = 0; i < 16; ++i) s[i] ^= rk[r * 16 + i];
    }
    kmemcpy(out, s, 16);
}

static uint64_t get_be64(const uint8_t *p) { return ((uint64_t)get_be32(p) << 32) | get_be32(p + 4); }

/* 4-bit tables: m[i] = i * H, computed once per record */
typedef struct { uint64_t hi[16], lo[16]; } GhashKey;

static void ghash_init(GhashKey *k, const uint8_t h[16])
{
    uint64_t vh = get_be64(h), vl = get_be64(h + 8);
    k->hi[0] = k->lo[0] = 0;
    k->hi[8] = vh; k->lo[8] = vl;
    for (int i = 4; i > 0; i >>= 1) {
        uint64_t t = (vl & 1u) ? 0xE100000000000000ULL : 0;
        vl = (vh << 63) | (vl >> 1);
        vh = (vh >> 1) ^ t;
        k->hi[i] = vh; k->lo[i] = vl;
    }
    for (int i = 2; i < 16; i <<= 1)
        for (int j = 1; j < i; ++j) {
            k->hi[i + j] = k->hi[i] ^ k->hi[j];
            k->lo[i + j] = k->lo[i] ^ k->lo[j];
        }
}

static void ghash_mul(uint8_t x[16], const GhashKey *k)
{
    static const uint16_t red[16] = {
        0x0000, 0x1c20, 0x3840, 0x2460, 0x7080, 0x6ca0, 0x48c0, 0x54e0,
        0xe100, 0xfd20, 0xd940, 0xc560, 0x9180, 0x8da0, 0xa9c0, 0xb5e0
    };
    uint64_t zh = 0, zl = 0;
    for (int i = 31; i >= 0; --i) {
        int nib = (i & 1) ? (x[i >> 1] & 0x0F) : (x[i >> 1] >> 4);
        if (i != 31) {
            int rem = (int)(zl & 0x0F);
            zl = (zh << 60) | (zl >> 4);
            zh = (zh >> 4) ^ ((uint64_t)red[rem] << 48);
        }
        zh ^= k->hi[nib];
        zl ^= k->lo[nib];
    }
    put_be64(x, zh);
    put_be64(x + 8, zl);
}

static void ghash_update(uint8_t y[16], const GhashKey *h, const uint8_t *data, size_t len)
{
    while (len > 0) {
        size_t chunk = (len < 16) ? len : 16;
        for (size_t i = 0; i < chunk; ++i) y[i] ^= data[i];
        ghash_mul(y, h);
        data += chunk; len -= chunk;
    }
}

static void aes128_gcm_aead(const uint8_t key[16], const uint8_t nonce[12],
                            const uint8_t *aad, size_t aad_len,
                            const uint8_t *in, uint8_t *out, size_t len,
                            uint8_t tag_out[16], int encrypt)
{
    uint8_t rk[176], h[16], j0[16], e0[16], ctr[16], ks[16];
    aes128_key_expand(key, rk);
    kmemset(h, 0, 16);
    aes128_encrypt_block(rk, h, h);
    GhashKey hk;
    ghash_init(&hk, h);

    kmemcpy(j0, nonce, 12);
    put_be32(j0 + 12, 1);
    aes128_encrypt_block(rk, j0, e0);

    kmemcpy(ctr, j0, 16);
    uint8_t y[16];
    kmemset(y, 0, 16);
    ghash_update(y, &hk, aad, aad_len);

    if (!encrypt) ghash_update(y, &hk, in, len);

    for (size_t off = 0; off < len; off += 16) {
        uint32_t c = get_be32(ctr + 12) + 1u;
        put_be32(ctr + 12, c);
        aes128_encrypt_block(rk, ctr, ks);
        size_t chunk = (len - off < 16) ? (len - off) : 16;
        for (size_t i = 0; i < chunk; ++i) out[off + i] = in[off + i] ^ ks[i];
    }

    if (encrypt) ghash_update(y, &hk, out, len);

    uint8_t len_blk[16];
    put_be64(len_blk, (uint64_t)aad_len * 8ULL);
    put_be64(len_blk + 8, (uint64_t)len * 8ULL);
    ghash_update(y, &hk, len_blk, 16);
    for (int i = 0; i < 16; ++i) tag_out[i] = y[i] ^ e0[i];
}

/* --- X25519 (RFC 7748) --- */
typedef int64_t Fe25519[16];

static void fe_unpack(Fe25519 o, const uint8_t in[32])
{
    for (int i = 0; i < 16; ++i) o[i] = (int64_t)in[2 * i] + ((int64_t)in[2 * i + 1] << 8);
    o[15] &= 0x7fff;
}

static void fe_carry(Fe25519 o)
{
    for (int i = 0; i < 16; ++i) {
        o[i] += (1LL << 16);
        int64_t c = o[i] >> 16;
        o[(i + 1) * (i < 15)] += c - 1 + 37 * (c - 1) * (i == 15);
        o[i] -= c << 16;
    }
}

static void fe_pack(uint8_t o[32], const Fe25519 n)
{
    Fe25519 t, m;
    for (int i = 0; i < 16; ++i) t[i] = n[i];
    fe_carry(t); fe_carry(t); fe_carry(t);
    for (int j = 0; j < 2; ++j) {
        m[0] = t[0] - 0xffed;
        for (int i = 1; i < 15; ++i) {
            m[i] = t[i] - 0xffff - ((m[i - 1] >> 16) & 1);
            m[i - 1] &= 0xffff;
        }
        m[15] = t[15] - 0x7fff - ((m[14] >> 16) & 1);
        int64_t b = (m[15] >> 16) & 1;
        m[14] &= 0xffff;
        for (int i = 0; i < 16; ++i) t[i] ^= (1 - b) * (t[i] ^ m[i]);
    }
    for (int i = 0; i < 16; ++i) {
        o[2 * i]     = (uint8_t)(t[i] & 0xff);
        o[2 * i + 1] = (uint8_t)(t[i] >> 8);
    }
}

static void fe_add(Fe25519 o, const Fe25519 a, const Fe25519 b) { for (int i = 0; i < 16; ++i) o[i] = a[i] + b[i]; }
static void fe_sub(Fe25519 o, const Fe25519 a, const Fe25519 b) { for (int i = 0; i < 16; ++i) o[i] = a[i] - b[i]; }
static void fe_mul(Fe25519 o, const Fe25519 a, const Fe25519 b)
{
    int64_t t[31];
    for (int i = 0; i < 31; ++i) t[i] = 0;
    for (int i = 0; i < 16; ++i)
        for (int j = 0; j < 16; ++j)
            t[i + j] += a[i] * b[j];
    for (int i = 0; i < 15; ++i) t[i] += 38 * t[i + 16];
    for (int i = 0; i < 16; ++i) o[i] = t[i];
    fe_carry(o); fe_carry(o);
}
static void fe_sq(Fe25519 o, const Fe25519 a) { fe_mul(o, a, a); }
static void fe_inv(Fe25519 o, const Fe25519 i)
{
    Fe25519 c;
    for (int a = 0; a < 16; ++a) c[a] = i[a];
    for (int a = 253; a >= 0; --a) {
        fe_sq(c, c);
        if (a != 2 && a != 4) fe_mul(c, c, i);
    }
    for (int a = 0; a < 16; ++a) o[a] = c[a];
}

static void x25519_scalarmult(uint8_t out[32], const uint8_t scalar[32], const uint8_t point[32])
{
    uint8_t z[32];
    kmemcpy(z, scalar, 32);
    z[0] &= 248; z[31] = (uint8_t)((z[31] & 127) | 64);

    Fe25519 x, a, b, c, d, e, f;
    fe_unpack(x, point);
    kmemset(a, 0, sizeof(a)); kmemset(b, 0, sizeof(b));
    kmemset(c, 0, sizeof(c)); kmemset(d, 0, sizeof(d));
    for (int i = 0; i < 16; ++i) b[i] = x[i];
    a[0] = 1; d[0] = 1;

    static const Fe25519 C121665 = {0xdb41, 1, 0};
    for (int i = 254; i >= 0; --i) {
        int64_t r = (z[i >> 3] >> (i & 7)) & 1;
        for (int k = 0; k < 16; ++k) {
            int64_t t = r * (a[k] ^ b[k]); a[k] ^= t; b[k] ^= t;
            t = r * (c[k] ^ d[k]); c[k] ^= t; d[k] ^= t;
        }
        fe_add(e, a, c); fe_sub(a, a, c); fe_add(c, b, d); fe_sub(b, b, d);
        fe_sq(d, e); fe_sq(f, a); fe_mul(a, c, a); fe_mul(c, b, e);
        fe_add(e, a, c); fe_sub(a, a, c); fe_sq(b, a); fe_sub(c, d, f);
        fe_mul(a, c, C121665); fe_add(a, a, d); fe_mul(c, c, a);
        fe_mul(a, d, f); fe_mul(d, b, x); fe_sq(b, e);
        for (int k = 0; k < 16; ++k) {
            int64_t t = r * (a[k] ^ b[k]); a[k] ^= t; b[k] ^= t;
            t = r * (c[k] ^ d[k]); c[k] ^= t; d[k] ^= t;
        }
    }
    fe_inv(c, c); fe_mul(a, a, c); fe_pack(out, a);
}

/* --- TLS Connection Structure --- */
struct TlsConn {
    int      sock;
    uint16_t cipher;
    int      encrypted_rx;
    int      encrypted_tx;
    uint64_t seq_tx;
    uint64_t seq_rx;

    uint8_t  client_write_key[32];
    uint8_t  server_write_key[32];
    uint8_t  client_write_iv[12];
    uint8_t  server_write_iv[12];
    size_t   key_len;
    size_t   iv_len;

    uint8_t *rx_plain;
    size_t   rx_plain_len;
    size_t   rx_plain_off;

    uint8_t *hs_buf;
    size_t   hs_len;
    size_t   hs_cap;

    Sha256Ctx hs_hash;
    char     peer_cn[64];

    int      v13;
    uint8_t  rx_secret[32];     /* TLS 1.3 traffic secrets, for KeyUpdate */
    uint8_t  tx_secret[32];
};

static int suite_is_chacha(uint16_t cs)
{
    return cs == CS_ECDHE_RSA_CHACHA20 || cs == CS_ECDHE_ECDSA_CHACHA20 || cs == CS_TLS13_CHACHA20;
}

static int tcp_read_exact(int sock, uint8_t *buf, size_t len)
{
    size_t got = 0;
    uint64_t t0 = timer_uptime_ms();
    while (got < len) {
        int r = net_tcp_recv(sock, buf + got, len - got, 200);
        if (r > 0) {
            got += (size_t)r;
            t0 = timer_uptime_ms();
        } else if (r == 0 || (r < 0 && timer_uptime_ms() - t0 > 6000)) {
            return -1;
        }
    }
    return 0;
}

static void hs_hash_append(TlsConn *c, const uint8_t *data, size_t len)
{
    sha256_update(&c->hs_hash, data, len);
}

static int tls_send_raw_record(TlsConn *c, uint8_t ct, const uint8_t *data, size_t len)
{
    uint8_t hdr[5];
    hdr[0] = ct; hdr[1] = 0x03; hdr[2] = 0x03;
    put_be16(hdr + 3, (uint16_t)len);

    if (!c->encrypted_tx) {
        uint8_t *pkt = (uint8_t *)kmalloc(5 + len);
        if (!pkt) return -1;
        kmemcpy(pkt, hdr, 5);
        if (len > 0) kmemcpy(pkt + 5, data, len);
        int rc = net_tcp_send(c->sock, pkt, 5 + len);
        kfree(pkt);
        return (rc == (int)(5 + len)) ? 0 : -1;
    }

    int is_chacha = suite_is_chacha(c->cipher);
    if (c->v13) {
        size_t in_len = len + 1;
        uint8_t *rec = (uint8_t *)kmalloc(5 + in_len + 16 + in_len);
        if (!rec) return -1;
        uint8_t *in = rec + 5 + in_len + 16, nonce[12], seq[8];
        if (len > 0) kmemcpy(in, data, len);
        in[len] = ct;
        rec[0] = TLS_CT_APPDATA; rec[1] = 0x03; rec[2] = 0x03;
        put_be16(rec + 3, (uint16_t)(in_len + 16));
        put_be64(seq, c->seq_tx++);
        kmemcpy(nonce, c->client_write_iv, 12);
        for (int i = 0; i < 8; ++i) nonce[4 + i] ^= seq[i];
        if (is_chacha)
            chacha20_poly1305_aead(c->client_write_key, nonce, rec, 5, in, rec + 5, in_len, rec + 5 + in_len, 1);
        else
            aes128_gcm_aead(c->client_write_key, nonce, rec, 5, in, rec + 5, in_len, rec + 5 + in_len, 1);
        int rc = net_tcp_send(c->sock, rec, 5 + in_len + 16);
        int want = (int)(5 + in_len + 16);
        kfree(rec);
        return rc == want ? 0 : -1;
    }
    uint8_t aad[13];
    put_be64(aad, c->seq_tx);
    aad[8] = ct; aad[9] = 0x03; aad[10] = 0x03;
    put_be16(aad + 11, (uint16_t)len);

    size_t enc_len = is_chacha ? (len + 16) : (8 + len + 16);
    uint8_t *rec = (uint8_t *)kmalloc(5 + enc_len);
    if (!rec) return -1;
    rec[0] = ct; rec[1] = 0x03; rec[2] = 0x03;
    put_be16(rec + 3, (uint16_t)enc_len);

    if (is_chacha) {
        uint8_t nonce[12];
        kmemcpy(nonce, c->client_write_iv, 12);
        for (int i = 0; i < 8; ++i) nonce[4 + i] ^= aad[i];
        chacha20_poly1305_aead(c->client_write_key, nonce, aad, 13,
                               data, rec + 5, len, rec + 5 + len, 1);
    } else {
        uint8_t nonce[12];
        kmemcpy(nonce, c->client_write_iv, 4);
        put_be64(nonce + 4, c->seq_tx);
        kmemcpy(rec + 5, nonce + 4, 8);
        aes128_gcm_aead(c->client_write_key, nonce, aad, 13,
                        data, rec + 5 + 8, len, rec + 5 + 8 + len, 1);
    }

    c->seq_tx++;
    int rc = net_tcp_send(c->sock, rec, 5 + enc_len);
    kfree(rec);
    return (rc == (int)(5 + enc_len)) ? 0 : -1;
}

static int tls_recv_record(TlsConn *c, uint8_t *ct_out, uint8_t **payload_out, size_t *len_out)
{
    uint8_t hdr[5];
    int skipped = 0;
again:
    if (tcp_read_exact(c->sock, hdr, 5) != 0)
        return -1;
    uint8_t ct = hdr[0];
    uint16_t rlen = get_be16(hdr + 3);
    if (rlen > 18432)
        return -1;

    uint8_t *raw = (uint8_t *)kmalloc(rlen ? rlen : 1);
    if (!raw) return -1;
    if (rlen > 0 && tcp_read_exact(c->sock, raw, rlen) != 0) {
        kfree(raw);
        return -1;
    }

    if (!c->encrypted_rx) {
        *ct_out = ct;
        *payload_out = raw;
        *len_out = rlen;
        return 0;
    }

    int is_chacha = suite_is_chacha(c->cipher);
    if (c->v13) {
        if (ct == TLS_CT_CHANGE_CIPHER && skipped++ < 2) { /* middlebox compatibility, no meaning */
            kfree(raw);
            goto again;
        }
        if (ct != TLS_CT_APPDATA || rlen < 17) { kfree(raw); return -1; }
        size_t n = rlen - 16u;
        uint8_t *plain = (uint8_t *)kmalloc(n);
        if (!plain) { kfree(raw); return -1; }
        uint8_t nonce[12], seq[8], tag[16];
        put_be64(seq, c->seq_rx);
        kmemcpy(nonce, c->server_write_iv, 12);
        for (int i = 0; i < 8; ++i) nonce[4 + i] ^= seq[i];
        if (is_chacha) chacha20_poly1305_aead(c->server_write_key, nonce, hdr, 5, raw, plain, n, tag, 0);
        else           aes128_gcm_aead(c->server_write_key, nonce, hdr, 5, raw, plain, n, tag, 0);
        int bad = 0;
        for (int i = 0; i < 16; ++i) bad |= tag[i] ^ raw[n + i];
        kfree(raw);
        while (n > 0 && plain[n - 1] == 0) --n;     /* padding */
        if (bad || n == 0) { kfree(plain); return -2; }
        c->seq_rx++;
        *ct_out = plain[n - 1];
        *payload_out = plain;
        *len_out = n - 1;
        return 0;
    }
    size_t overhead = is_chacha ? 16u : 24u;
    if (rlen < overhead) { kfree(raw); return -1; }
    size_t plen = rlen - overhead;

    uint8_t aad[13];
    put_be64(aad, c->seq_rx);
    aad[8] = ct; aad[9] = hdr[1]; aad[10] = hdr[2];
    put_be16(aad + 11, (uint16_t)plen);

    uint8_t *plain = (uint8_t *)kmalloc(plen ? plen : 1);
    if (!plain) { kfree(raw); return -1; }
    uint8_t tag[16];
    const uint8_t *got_tag;

    if (is_chacha) {
        uint8_t nonce[12];
        kmemcpy(nonce, c->server_write_iv, 12);
        for (int i = 0; i < 8; ++i) nonce[4 + i] ^= aad[i];
        got_tag = raw + plen;
        chacha20_poly1305_aead(c->server_write_key, nonce, aad, 13,
                               raw, plain, plen, tag, 0);
    } else {
        uint8_t nonce[12];
        kmemcpy(nonce, c->server_write_iv, 4);
        kmemcpy(nonce + 4, raw, 8);
        got_tag = raw + 8 + plen;
        aes128_gcm_aead(c->server_write_key, nonce, aad, 13,
                        raw + 8, plain, plen, tag, 0);
    }

    int diff = 0;
    for (int i = 0; i < 16; ++i) diff |= (tag[i] ^ got_tag[i]);
    kfree(raw);
    if (diff != 0) {
        kfree(plain);
        return -2;
    }
    c->seq_rx++;
    *ct_out = ct;
    *payload_out = plain;
    *len_out = plen;
    return 0;
}

static int tls_next_handshake_msg(TlsConn *c, uint8_t *type_out, uint8_t **body_out, size_t *len_out)
{
    for (;;) {
        if (c->hs_len >= 4) {
            uint32_t mlen = ((uint32_t)c->hs_buf[1] << 16) | ((uint32_t)c->hs_buf[2] << 8) | c->hs_buf[3];
            if (mlen > TLS_MAX_HANDSHAKE_MSG)
                return -1;
            if (c->hs_len >= 4 + mlen) {
                uint8_t *msg = (uint8_t *)kmalloc(4 + mlen);
                if (!msg) return -1;
                kmemcpy(msg, c->hs_buf, 4 + mlen);
                size_t rem = c->hs_len - (4 + mlen);
                if (rem > 0) kmemcpy(c->hs_buf, c->hs_buf + 4 + mlen, rem);
                c->hs_len = rem;

                hs_hash_append(c, msg, 4 + mlen);
                *type_out = msg[0];
                *body_out = msg;
                *len_out  = 4 + mlen;
                return 0;
            }
        }
        uint8_t ct = 0, *rec = 0;
        size_t rlen = 0;
        if (tls_recv_record(c, &ct, &rec, &rlen) != 0)
            return -1;
        if (ct == TLS_CT_ALERT) {
            kfree(rec);
            return -1;
        }
        if (ct != TLS_CT_HANDSHAKE) {
            kfree(rec);
            continue;
        }
        if (c->hs_len + rlen > c->hs_cap) {
            size_t ncap = (c->hs_len + rlen) * 2;
            uint8_t *nb = (uint8_t *)krealloc(c->hs_buf, ncap);
            if (!nb) { kfree(rec); return -1; }
            c->hs_buf = nb;
            c->hs_cap = ncap;
        }
        kmemcpy(c->hs_buf + c->hs_len, rec, rlen);
        c->hs_len += rlen;
        kfree(rec);
    }
}

/* Extract CN / ASCII hint from first X.509 DER certificate */
static void extract_cert_cn(const uint8_t *cert, size_t len, char *cn_out, size_t cap)
{
    cn_out[0] = '\0';
    /* Look for OID 2.5.4.3 (CommonName): 06 03 55 04 03 */
    for (size_t i = 0; i + 8 < len; ++i) {
        if (cert[i] == 0x06 && cert[i+1] == 0x03 && cert[i+2] == 0x55 &&
            cert[i+3] == 0x04 && cert[i+4] == 0x03) {
            uint8_t tag = cert[i+5];
            uint8_t slen = cert[i+6];
            if ((tag == 0x0C || tag == 0x13 || tag == 0x16) && i + 7 + slen <= len) {
                size_t cp = (slen < cap - 1) ? slen : (cap - 1);
                kmemcpy(cn_out, cert + i + 7, cp);
                cn_out[cp] = '\0';
                /* Keep scanning so leaf subject CN (later in cert than issuer) wins if single cert, wait:
                 * Actually in X.509 TBSCertificate, Issuer comes BEFORE Subject! So keep overwriting! */
            }
        }
    }
}

/* Unix time for certificate checks: require a synchronized network clock. */
static int64_t tls_now(void)
{
    static uint64_t next_try = 0;
    uint32_t y, mo, d, h, mi, s;
    if (net_get_utc_time(&y, &mo, &d, &h, &mi, &s) != 0 && timer_uptime_ms() >= next_try) {
        next_try = timer_uptime_ms() + TLS_NTP_RETRY_MS;
        (void)net_ntp_sync(0);
    }
    if (net_get_utc_time(&y, &mo, &d, &h, &mi, &s) == 0) {
        int64_t t = days_from_civil(y, mo, d) * 86400 + (int64_t)h * 3600 + mi * 60 + s;
        if (t >= g_ca_roots_built)
            return t;
    }
    int64_t rtc = rtc_read_unix();
    if (rtc >= g_ca_roots_built && rtc <= 4102444800LL)
        return rtc;
    return g_ca_roots_built - 1;
}

/* Certificate message body: 24-bit list length, then 24-bit length + DER each */
static int tls_check_certificate(TlsConn *c, const uint8_t *p, size_t blen, const char *host, PubKey *leaf_key)
{
    /* TLS 1.3 puts a request context in front and extensions behind every certificate */
    if (c->v13) {
        g_tls_error = "malformed certificate message";
        if (blen < 1 || p[0] != 0) return -1;
        ++p; --blen;
    }
    X509Blob certs[X509_MAX_CHAIN];
    int n = 0;
    size_t off = 3;
    g_tls_error = "malformed certificate message";
    if (blen < 3 || (((size_t)p[0] << 16) | ((size_t)p[1] << 8) | p[2]) != blen - 3)
        return -1;
    while (off < blen) {
        if (blen - off < 3) return -1;
        size_t len = ((size_t)p[off] << 16) | ((size_t)p[off + 1] << 8) | p[off + 2];
        off += 3;
        if (len == 0 || len > blen - off) return -1;
        if (n < X509_MAX_CHAIN) {
            certs[n].der = p + off;
            certs[n].len = len;
            ++n;
        }
        off += len;
        if (c->v13) {
            if (blen - off < 2) return -1;
            size_t ext = get_be16(p + off);
            off += 2;
            if (ext > blen - off) return -1;
            off += ext;
        }
    }
    if (n == 0) return -1;
    extract_cert_cn(certs[0].der, certs[0].len, c->peer_cn, sizeof(c->peer_cn));

    const char *root = "";
    X509Err e = x509_verify(certs, n, host, tls_now(), leaf_key, &root);
    g_tls_error = x509_strerror(e);
    if (e != X509_OK) {
        static char detail[200];
        char issuer[120];
        x509_issuer(&certs[0], issuer, sizeof(issuer));
        if (issuer[0]) {
            ksnprintf(detail, sizeof(detail), "%s [issuer: %s]", g_tls_error, issuer);
            g_tls_error = detail;
        }
        return -1;
    }

    if (c->v13) {
        serial_printf("[TLS ] Certificate OK for %s (root '%s')\n", host, root);
        return 0;
    }
    int ec_suite = (c->cipher == CS_ECDHE_ECDSA_CHACHA20 || c->cipher == CS_ECDHE_ECDSA_AES128_GCM);
    if (ec_suite != (leaf_key->type != PK_RSA)) {
        g_tls_error = "certificate key does not fit the cipher suite";
        return -1;
    }
    serial_printf("[TLS ] Certificate OK for %s (root '%s')\n", host, root);
    return 0;
}

/* ServerKeyExchange: signature over client_random || server_random || ECDH params */
static int tls_check_ske_signature(const uint8_t client_random[32], const uint8_t server_random[32],
                                   const uint8_t *p, size_t params_len, size_t blen, const PubKey *key)
{
    if (blen < params_len + 4) return 0;
    uint16_t alg = get_be16(p + params_len);
    size_t sig_len = get_be16(p + params_len + 2);
    const uint8_t *sig = p + params_len + 4;
    if (params_len + 4 + sig_len != blen || params_len > 4 + 65) return 0;

    uint8_t msg[64 + 4 + 65], h[SHA2_MAX_LEN];
    kmemcpy(msg, client_random, 32);
    kmemcpy(msg + 32, server_random, 32);
    kmemcpy(msg + 64, p, params_len);

    static const uint8_t hash_len[3] = { 32, 48, 64 };
    uint8_t hi = (uint8_t)(alg >> 8), lo = (uint8_t)alg;
    if (hi == 0x08 && lo >= 4 && lo <= 6) {             /* rsa_pss_rsae_sha256/384/512 */
        size_t hl = hash_len[lo - 4];
        return sha2_digest(hl, msg, 64 + params_len, h) == 0 && rsa_pss_verify(key, hl, h, sig, sig_len);
    }
    if (hi >= 4 && hi <= 6 && (lo == 1 || lo == 3)) {   /* sha256/384/512 with rsa / ecdsa */
        size_t hl = hash_len[hi - 4];
        if (sha2_digest(hl, msg, 64 + params_len, h) != 0) return 0;
        return lo == 1 ? rsa_pkcs1_verify(key, hl, h, sig, sig_len)
                       : ecdsa_verify(key, hl, h, sig, sig_len);
    }
    return 0;
}

/* --- TLS 1.3 (RFC 8446), SHA-256 suites --- */
static void hkdf_expand_label(const uint8_t secret[32], const char *label, const uint8_t *ctx, size_t ctx_len,
                              uint8_t *out, size_t out_len)
{
    uint8_t info[2 + 1 + 6 + 16 + 1 + 32 + 1];
    size_t n = 0, ll = kstrlen(label);
    put_be16(info, (uint16_t)out_len); n = 2;
    info[n++] = (uint8_t)(6 + ll);
    kmemcpy(info + n, "tls13 ", 6); n += 6;
    kmemcpy(info + n, label, ll); n += ll;
    info[n++] = (uint8_t)ctx_len;
    if (ctx_len) kmemcpy(info + n, ctx, ctx_len);
    n += ctx_len;
    info[n++] = 1; /* one block is enough: out_len <= 32 */
    uint8_t t[32];
    hmac_sha256(secret, 32, info, n, t);
    kmemcpy(out, t, out_len);
}

static void transcript(const TlsConn *c, uint8_t out[32])
{
    Sha256Ctx h = c->hs_hash;
    sha256_final(&h, out);
}

static void set_keys_13(TlsConn *c, int tx, const uint8_t secret[32])
{
    size_t kl = suite_is_chacha(c->cipher) ? 32 : 16;
    hkdf_expand_label(secret, "key", 0, 0, tx ? c->client_write_key : c->server_write_key, kl);
    hkdf_expand_label(secret, "iv", 0, 0, tx ? c->client_write_iv : c->server_write_iv, 12);
    kmemcpy(tx ? c->tx_secret : c->rx_secret, secret, 32);
    if (tx) { c->seq_tx = 0; c->encrypted_tx = 1; }
    else    { c->seq_rx = 0; c->encrypted_rx = 1; }
}

/* 0: TLS 1.2 ServerHello, 1: TLS 1.3 with an X25519 share, 2: HelloRetryRequest, -1: malformed */
static int tls_server_hello_13(const uint8_t *p, size_t blen, uint8_t peer[32])
{
    static const uint8_t hrr[32] = {
        0xCF,0x21,0xAD,0x74,0xE5,0x9A,0x61,0x11,0xBE,0x1D,0x8C,0x02,0x1E,0x65,0xB8,0x91,
        0xC2,0xA2,0x11,0x16,0x7A,0xBB,0x8C,0x5E,0x07,0x9E,0x09,0xE2,0xC8,0xA8,0x33,0x9C
    };
    size_t off = 35u + p[34] + 3u;
    int v13 = 0, share = 0;
    if (off == blen) return 0;
    if (blen - off < 2 || get_be16(p + off) != blen - off - 2) return -1;
    off += 2;
    while (off < blen) {
        if (blen - off < 4) return -1;
        uint16_t type = get_be16(p + off);
        size_t len = get_be16(p + off + 2);
        off += 4;
        if (len > blen - off) return -1;
        if (type == 0x002B) {
            if (len != 2 || get_be16(p + off) != 0x0304) return -1;
            v13 = 1;
        } else if (type == 0x0033 && len == 36 && get_be16(p + off) == CURVE_X25519 && get_be16(p + off + 2) == 32) {
            kmemcpy(peer, p + off + 4, 32);
            share = 1;
        }
        off += len;
    }
    uint16_t cs = get_be16(p + 35 + p[34]);
    int suite13 = (cs == CS_TLS13_CHACHA20 || cs == CS_TLS13_AES128_GCM);
    if (kmemcmp(p + 2, hrr, 32) == 0) return v13 ? 2 : -1;
    if (!v13) return suite13 ? -1 : 0;
    return (share && suite13) ? 1 : -1;
}

static int tls_check_cert_verify(const uint8_t *p, size_t blen, const uint8_t th[32], const PubKey *key)
{
    static const char ctx[] = "TLS 1.3, server CertificateVerify"; /* includes the 0 separator */
    if (blen < 4 || (size_t)get_be16(p + 2) + 4u != blen) return 0;
    uint16_t alg = get_be16(p);
    const uint8_t *sig = p + 4;
    size_t sig_len = blen - 4;
    uint8_t msg[64 + sizeof(ctx) + 32], h[SHA2_MAX_LEN];
    kmemset(msg, 0x20, 64);
    kmemcpy(msg + 64, ctx, sizeof(ctx));
    kmemcpy(msg + 64 + sizeof(ctx), th, 32);

    size_t hl = 0;
    if (alg == 0x0804 || (alg == 0x0403 && key->type == PK_EC_P256)) hl = 32;
    else if (alg == 0x0805 || (alg == 0x0503 && key->type == PK_EC_P384)) hl = 48;
    else if (alg == 0x0806) hl = 64;
    if (!hl || sha2_digest(hl, msg, sizeof(msg), h) != 0) return 0;
    return (alg >> 8) == 0x08 ? rsa_pss_verify(key, hl, h, sig, sig_len) : ecdsa_verify(key, hl, h, sig, sig_len);
}

/* Everything after ServerHello. Takes ownership of c. */
static TlsConn *tls_finish_13(TlsConn *c, const char *host, const uint8_t x_priv[32],
                              const uint8_t peer[32], int *err_out)
{
    static const uint8_t zero[32] = {0};
    uint8_t shared[32], empty[32], sec[32], tmp[32], c_hs[32], s_hs[32], th[32], fk[32];
    uint8_t *cert_msg = 0, *mbody = 0, acc = 0, req_ctx[1 + 255];
    size_t mlen = 0;
    int err = -13, cert_req = 0;
    PubKey key;

    c->v13 = 1;
    x25519_scalarmult(shared, x_priv, peer);
    for (int i = 0; i < 32; ++i) acc |= shared[i];
    if (!acc || c->hs_len != 0) goto fail;

    sha2_digest(32, "", 0, empty);
    hmac_sha256(zero, 32, zero, 32, sec);                       /* early secret */
    hkdf_expand_label(sec, "derived", empty, 32, tmp, 32);
    hmac_sha256(tmp, 32, shared, 32, sec);                      /* handshake secret */
    transcript(c, th);
    hkdf_expand_label(sec, "c hs traffic", th, 32, c_hs, 32);
    hkdf_expand_label(sec, "s hs traffic", th, 32, s_hs, 32);
    hkdf_expand_label(sec, "derived", empty, 32, tmp, 32);
    hmac_sha256(tmp, 32, zero, 32, sec);                        /* master secret */
    set_keys_13(c, 0, s_hs);
    set_keys_13(c, 1, c_hs);

    /* EncryptedExtensions, [CertificateRequest], Certificate, CertificateVerify, Finished */
    for (int stage = 0; stage < 4; ) {
        uint8_t type = 0;
        transcript(c, th);                                      /* up to, not including, the next message */
        if (tls_next_handshake_msg(c, &type, &mbody, &mlen) != 0) { err = -3; goto fail; }
        const uint8_t *p = mbody + 4;
        size_t blen = mlen - 4;
        if (type == 8 && stage == 0) {
            stage = 1;
        } else if (type == TLS_HS_CERT_REQUEST && stage == 1 && !cert_req) {
            if (blen < 1 || 1u + p[0] > blen) goto fail;
            kmemcpy(req_ctx, p, 1u + p[0]);
            cert_req = 1;
        } else if (type == TLS_HS_CERTIFICATE && stage == 1) {
            cert_msg = mbody;                                   /* key points into it */
            mbody = 0;
            if (tls_check_certificate(c, p, blen, host, &key) != 0) { err = TLS_ERR_CERT; goto fail; }
            stage = 2;
        } else if (type == TLS_HS_CERT_VERIFY && stage == 2) {
            if (!tls_check_cert_verify(p, blen, th, &key)) {
                g_tls_error = "server failed to prove ownership of its certificate";
                err = TLS_ERR_CERT;
                goto fail;
            }
            stage = 3;
        } else if (type == TLS_HS_FINISHED && stage == 3) {
            hkdf_expand_label(s_hs, "finished", 0, 0, fk, 32);
            hmac_sha256(fk, 32, th, 32, tmp);
            int diff = (blen != 32);
            for (size_t i = 0; i < 32 && !diff; ++i) diff |= p[i] ^ tmp[i];
            if (diff || c->hs_len != 0) {
                g_tls_error = "handshake was tampered with (bad Finished)";
                err = -12;
                goto fail;
            }
            stage = 4;
        } else {
            goto fail;
        }
        if (mbody) { kfree(mbody); mbody = 0; }
    }

    uint8_t c_ap[32], s_ap[32];
    transcript(c, th);
    hkdf_expand_label(sec, "c ap traffic", th, 32, c_ap, 32);
    hkdf_expand_label(sec, "s ap traffic", th, 32, s_ap, 32);
    set_keys_13(c, 0, s_ap);

    /* Dummy ChangeCipherSpec, then our (empty) certificate if asked for, then Finished */
    static const uint8_t ccs[6] = { TLS_CT_CHANGE_CIPHER, 3, 3, 0, 1, 1 };
    if (net_tcp_send(c->sock, ccs, 6) != 6) goto fail;
    if (cert_req) {
        uint8_t *m = (uint8_t *)kmalloc(4 + 256 + 3);
        if (!m) goto fail;
        size_t n = 1u + req_ctx[0];
        m[0] = TLS_HS_CERTIFICATE;
        put_be24(m + 1, (uint32_t)(n + 3));
        kmemcpy(m + 4, req_ctx, n);
        put_be24(m + 4 + n, 0);
        hs_hash_append(c, m, 4 + n + 3);
        int rc = tls_send_raw_record(c, TLS_CT_HANDSHAKE, m, 4 + n + 3);
        kfree(m);
        if (rc != 0) goto fail;
    }
    uint8_t fin[36];
    fin[0] = TLS_HS_FINISHED;
    put_be24(fin + 1, 32);
    hkdf_expand_label(c_hs, "finished", 0, 0, fk, 32);
    transcript(c, th);
    hmac_sha256(fk, 32, th, 32, fin + 4);
    if (tls_send_raw_record(c, TLS_CT_HANDSHAKE, fin, 36) != 0) goto fail;
    set_keys_13(c, 1, c_ap);

    kfree(cert_msg);
    serial_printf("[TLS ] Handshake OK (%s, CN='%s')\n", tls_cipher_name(c), c->peer_cn[0] ? c->peer_cn : host);
    g_tls_error = "ok";
    if (err_out) *err_out = 0;
    return c;

fail:
    if (mbody) kfree(mbody);
    if (cert_msg) kfree(cert_msg);
    if (err == TLS_ERR_CERT || err == -12) {
        uint8_t alert[2] = { 2, (uint8_t)(err == -12 ? 51 : 42) };
        serial_printf("[TLS ] REJECTED %s: %s\n", host, g_tls_error);
        if (c->encrypted_tx) (void)tls_send_raw_record(c, TLS_CT_ALERT, alert, 2);
    }
    tls_close(c);
    if (err_out) *err_out = err;
    return 0;
}

/* NewSessionTicket is ignored, KeyUpdate handled; both arrive between application data */
static int tls_post_handshake_13(TlsConn *c, const uint8_t *p, size_t len)
{
    while (len >= 4) {
        size_t n = ((size_t)p[1] << 16) | ((size_t)p[2] << 8) | p[3];
        if (n > len - 4) return p[0] == TLS_HS_KEY_UPDATE; /* a split ticket: skip this part */
        if (p[0] == TLS_HS_KEY_UPDATE) {
            uint8_t next[32];
            if (n != 1 || p[4] > 1 || len != 5) return 1;
            hkdf_expand_label(c->rx_secret, "traffic upd", 0, 0, next, 32);
            set_keys_13(c, 0, next);
            if (p[4] == 1) {
                static const uint8_t ku[5] = { TLS_HS_KEY_UPDATE, 0, 0, 1, 0 };
                if (tls_send_raw_record(c, TLS_CT_HANDSHAKE, ku, 5) != 0) return 1;
                hkdf_expand_label(c->tx_secret, "traffic upd", 0, 0, next, 32);
                set_keys_13(c, 1, next);
            }
            return 0;
        }
        p += 4 + n;
        len -= 4 + n;
    }
    return 0;
}

TlsConn *tls_connect_ex(int tcp_sock, const char *sni_host, int allow_tls13, int *err_out)
{
    g_tls_error = "handshake failed";
    TlsConn *c = (TlsConn *)kcalloc(1, sizeof(TlsConn));
    if (!c) { if (err_out) *err_out = -1; return 0; }
    c->sock = tcp_sock;
    c->hs_cap = 8192;
    c->hs_buf = (uint8_t *)kmalloc(c->hs_cap);
    if (!c->hs_buf) { kfree(c); if (err_out) *err_out = -1; return 0; }
    sha256_init(&c->hs_hash);

    uint8_t client_random[32], server_random[32], x_priv[32];
    csprng_bytes(client_random, 32);
    csprng_bytes(x_priv, 32);

    /* Build ClientHello */
    uint8_t ch[640];
    size_t pos = 4;
    ch[pos++] = 0x03; ch[pos++] = 0x03; /* TLS 1.2 */
    kmemcpy(ch + pos, client_random, 32); pos += 32;
    if (allow_tls13) { /* random session id: middlebox compatibility mode */
        ch[pos++] = 32;
        csprng_bytes(ch + pos, 32); pos += 32;
    } else {
        ch[pos++] = 0;
    }

    /* Cipher suites */
    put_be16(ch + pos, allow_tls13 ? 12 : 8); pos += 2;
    if (allow_tls13) {
        put_be16(ch + pos, CS_TLS13_CHACHA20);   pos += 2;
        put_be16(ch + pos, CS_TLS13_AES128_GCM); pos += 2;
    }
    put_be16(ch + pos, CS_ECDHE_RSA_CHACHA20);   pos += 2;
    put_be16(ch + pos, CS_ECDHE_ECDSA_CHACHA20); pos += 2;
    put_be16(ch + pos, CS_ECDHE_RSA_AES128_GCM); pos += 2;
    put_be16(ch + pos, CS_ECDHE_ECDSA_AES128_GCM); pos += 2;

    ch[pos++] = 1; ch[pos++] = 0; /* Compression: null */

    /* Extensions */
    size_t ext_len_pos = pos;
    pos += 2;
    if (sni_host && sni_host[0]) {
        size_t hlen = kstrlen(sni_host);
        if (hlen > 253) hlen = 253;
        put_be16(ch + pos, 0x0000); pos += 2; /* SNI */
        put_be16(ch + pos, (uint16_t)(hlen + 5)); pos += 2;
        put_be16(ch + pos, (uint16_t)(hlen + 3)); pos += 2;
        ch[pos++] = 0;
        put_be16(ch + pos, (uint16_t)hlen); pos += 2;
        kmemcpy(ch + pos, sni_host, hlen); pos += hlen;
    }
    /* Supported groups: X25519 (0x001D), secp256r1 (0x0017) */
    put_be16(ch + pos, 0x000A); pos += 2;
    put_be16(ch + pos, 6); pos += 2;
    put_be16(ch + pos, 4); pos += 2;
    put_be16(ch + pos, CURVE_X25519); pos += 2;
    put_be16(ch + pos, CURVE_SECP256R1); pos += 2;
    /* EC point formats: uncompressed (0) */
    put_be16(ch + pos, 0x000B); pos += 2;
    put_be16(ch + pos, 2); pos += 2;
    ch[pos++] = 1; ch[pos++] = 0;
    /* Signature algorithms */
    put_be16(ch + pos, 0x000D); pos += 2;
    static const uint16_t sig_algs[] = {
        0x0403, 0x0503, 0x0603, /* ecdsa_sha256 / 384 / 512 */
        0x0804, 0x0805, 0x0806, /* rsa_pss_rsae_sha256 / 384 / 512 */
        0x0401, 0x0501, 0x0601  /* rsa_pkcs1_sha256 / 384 / 512 */
    };
    put_be16(ch + pos, sizeof(sig_algs) + 2); pos += 2;
    put_be16(ch + pos, sizeof(sig_algs)); pos += 2;
    for (size_t i = 0; i < sizeof(sig_algs) / sizeof(sig_algs[0]); ++i) {
        put_be16(ch + pos, sig_algs[i]); pos += 2;
    }

    if (allow_tls13) {
        static const uint8_t base9[32] = {9};
        put_be16(ch + pos, 0x002B); pos += 2; /* supported_versions */
        put_be16(ch + pos, 5); pos += 2;
        ch[pos++] = 4;
        put_be16(ch + pos, 0x0304); pos += 2;
        put_be16(ch + pos, 0x0303); pos += 2;
        put_be16(ch + pos, 0x0033); pos += 2; /* key_share: X25519 */
        put_be16(ch + pos, 38); pos += 2;
        put_be16(ch + pos, 36); pos += 2;
        put_be16(ch + pos, CURVE_X25519); pos += 2;
        put_be16(ch + pos, 32); pos += 2;
        x25519_scalarmult(ch + pos, x_priv, base9); pos += 32;
    }
    put_be16(ch + ext_len_pos, (uint16_t)(pos - ext_len_pos - 2));
    ch[0] = TLS_HS_CLIENT_HELLO;
    put_be24(ch + 1, (uint32_t)(pos - 4));

    hs_hash_append(c, ch, pos);
    if (tls_send_raw_record(c, TLS_CT_HANDSHAKE, ch, pos) != 0) {
        tls_close(c); if (err_out) *err_out = -2; return 0;
    }

    /* Receive ServerHello, Certificate, ServerKeyExchange, ServerHelloDone - in this order */
    uint16_t curve_id = 0;
    uint8_t server_pub[65];
    size_t server_pub_len = 0;
    int stage = 0, cert_err = 0;
    PubKey leaf_key;            /* points into cert_msg */
    uint8_t *cert_msg = 0;

    while (stage < 4) {
        uint8_t mtype = 0, *mbody = 0;
        size_t mlen = 0;
        if (tls_next_handshake_msg(c, &mtype, &mbody, &mlen) != 0) {
            if (cert_msg) kfree(cert_msg);
            tls_close(c); if (err_out) *err_out = -3; return 0;
        }
        const uint8_t *p = mbody + 4;
        size_t blen = mlen - 4;
        int ok = 0;

        if (mtype == TLS_HS_SERVER_HELLO && stage == 0) {
            if (blen >= 38 && get_be16(p) == 0x0303 && 35u + p[34] + 3u <= blen) {
                kmemcpy(server_random, p + 2, 32);
                c->cipher = get_be16(p + 35 + p[34]);
                ok = (c->cipher == CS_ECDHE_RSA_CHACHA20 || c->cipher == CS_ECDHE_ECDSA_CHACHA20 ||
                      c->cipher == CS_ECDHE_RSA_AES128_GCM || c->cipher == CS_ECDHE_ECDSA_AES128_GCM);
                stage = 1;
                uint8_t peer[32];
                int v = tls_server_hello_13(p, blen, peer);
                if (v == 1 && allow_tls13) {
                    kfree(mbody);
                    return tls_finish_13(c, sni_host, x_priv, peer, err_out);
                }
                if (v == 2 && allow_tls13) {    /* HelloRetryRequest: caller reconnects with 1.2 */
                    kfree(mbody);
                    tls_close(c); if (err_out) *err_out = TLS_ERR_RETRY12; return 0;
                }
                if (v != 0) ok = 0;
                /* RFC 8446 4.1.3: a 1.3 server marks a forced downgrade in its random */
                if (allow_tls13 && kmemcmp(server_random + 24, "DOWNGRD", 7) == 0) ok = 0;
            }
        } else if (mtype == TLS_HS_CERTIFICATE && stage == 1) {
            cert_msg = mbody;
            mbody = 0;
            ok = (tls_check_certificate(c, p, blen, sni_host, &leaf_key) == 0);
            cert_err = !ok;
            stage = 2;
        } else if (mtype == TLS_HS_SERVER_KEX && stage == 2) {
            if (blen >= 4 && p[0] == 3 && 4u + p[3] <= blen && p[3] <= sizeof(server_pub)) {
                curve_id = get_be16(p + 1);
                server_pub_len = p[3];
                kmemcpy(server_pub, p + 4, server_pub_len);
                ok = tls_check_ske_signature(client_random, server_random, p, 4 + server_pub_len, blen, &leaf_key);
                if (!ok) {
                    g_tls_error = "server failed to prove ownership of its certificate";
                    cert_err = 1;
                }
                stage = 3;
            }
        } else if (mtype == TLS_HS_SERVER_DONE && stage == 3) {
            ok = 1;
            stage = 4;
        } else if (mtype == TLS_HS_CERT_REQUEST && stage == 3) {
            ok = 1;             /* no client certificate: ignored as before */
        }
        if (mbody) kfree(mbody);
        if (!ok) {
            if (cert_msg) kfree(cert_msg);
            uint8_t alert[2] = { 2, (uint8_t)(cert_err ? 42 : 47) }; /* bad_certificate / illegal_parameter */
            (void)tls_send_raw_record(c, TLS_CT_ALERT, alert, 2);
            if (cert_err)
                serial_printf("[TLS ] REJECTED %s: %s\n", sni_host ? sni_host : "?", g_tls_error);
            tls_close(c); if (err_out) *err_out = cert_err ? TLS_ERR_CERT : -4; return 0;
        }
    }
    kfree(cert_msg);

    /* ECDHE Key Exchange */
    uint8_t pre_master[32];
    uint8_t cke[80];
    size_t cke_len = 0;

    if (curve_id == CURVE_X25519 && server_pub_len == 32) {
        uint8_t priv[32], pub[32];
        static const uint8_t base9[32] = {9};
        csprng_bytes(priv, 32);
        x25519_scalarmult(pub, priv, base9);
        x25519_scalarmult(pre_master, priv, server_pub);

        cke[0] = TLS_HS_CLIENT_KEX;
        put_be24(cke + 1, 33);
        cke[4] = 32;
        kmemcpy(cke + 5, pub, 32);
        cke_len = 37;
    } else if (curve_id == CURVE_SECP256R1 && server_pub_len == 65 && server_pub[0] == 0x04) {
        uint8_t priv[32];
        csprng_bytes(priv, 32);
        priv[0] &= 0x7Fu; priv[31] |= 0x01u;

        uint8_t pub[64], shared[64];
        if (!p256_mul(pub, priv, 0) || !p256_mul(shared, priv, server_pub + 1)) {
            tls_close(c); if (err_out) *err_out = -5; return 0;
        }
        kmemcpy(pre_master, shared, 32);

        cke[0] = TLS_HS_CLIENT_KEX;
        put_be24(cke + 1, 66);
        cke[4] = 65;
        cke[5] = 0x04;
        kmemcpy(cke + 6, pub, 64);
        cke_len = 70;
    } else {
        tls_close(c); if (err_out) *err_out = -5; return 0;
    }

    hs_hash_append(c, cke, cke_len);
    if (tls_send_raw_record(c, TLS_CT_HANDSHAKE, cke, cke_len) != 0) {
        tls_close(c); if (err_out) *err_out = -6; return 0;
    }

    /* Derive master_secret and key_block */
    uint8_t seed64[64];
    kmemcpy(seed64, client_random, 32);
    kmemcpy(seed64 + 32, server_random, 32);
    uint8_t master[48];
    tls_prf_sha256(pre_master, 32, "master secret", seed64, 64, master, 48);

    kmemcpy(seed64, server_random, 32);
    kmemcpy(seed64 + 32, client_random, 32);

    int is_chacha = suite_is_chacha(c->cipher);
    c->key_len = is_chacha ? 32 : 16;
    c->iv_len  = is_chacha ? 12 : 4;
    size_t kb_len = 2 * c->key_len + 2 * c->iv_len;
    uint8_t kb[128];
    tls_prf_sha256(master, 48, "key expansion", seed64, 64, kb, kb_len);

    size_t ko = 0;
    kmemcpy(c->client_write_key, kb + ko, c->key_len); ko += c->key_len;
    kmemcpy(c->server_write_key, kb + ko, c->key_len); ko += c->key_len;
    kmemcpy(c->client_write_iv,  kb + ko, c->iv_len);  ko += c->iv_len;
    kmemcpy(c->server_write_iv,  kb + ko, c->iv_len);

    /* Send ChangeCipherSpec */
    uint8_t ccs = 1;
    if (tls_send_raw_record(c, TLS_CT_CHANGE_CIPHER, &ccs, 1) != 0) {
        tls_close(c); if (err_out) *err_out = -7; return 0;
    }
    c->encrypted_tx = 1;
    c->seq_tx = 0;

    /* Send encrypted Client Finished */
    Sha256Ctx hcopy = c->hs_hash;
    uint8_t hsum[32], verify[12], fin[16];
    sha256_final(&hcopy, hsum);
    tls_prf_sha256(master, 48, "client finished", hsum, 32, verify, 12);
    fin[0] = TLS_HS_FINISHED;
    put_be24(fin + 1, 12);
    kmemcpy(fin + 4, verify, 12);
    hs_hash_append(c, fin, 16);
    if (tls_send_raw_record(c, TLS_CT_HANDSHAKE, fin, 16) != 0) {
        tls_close(c); if (err_out) *err_out = -8; return 0;
    }

    /* Expect Server ChangeCipherSpec + Encrypted Finished */
    int got_ccs = 0, got_sfin = 0;
    while (!got_sfin) {
        if (!got_ccs) {
            uint8_t ct = 0, *rec = 0;
            size_t rlen = 0;
            if (tls_recv_record(c, &ct, &rec, &rlen) != 0) {
                tls_close(c); if (err_out) *err_out = -9; return 0;
            }
            kfree(rec);
            if (ct == TLS_CT_CHANGE_CIPHER) {
                if (c->hs_len != 0) { /* plaintext must not run into the encrypted phase */
                    tls_close(c); if (err_out) *err_out = -9; return 0;
                }
                got_ccs = 1;
                c->encrypted_rx = 1;
                c->seq_rx = 0;
            } else if (ct == TLS_CT_ALERT) {
                tls_close(c); if (err_out) *err_out = -10; return 0;
            }
        } else {
            uint8_t mtype = 0, *mbody = 0;
            size_t mlen = 0;
            hcopy = c->hs_hash;   /* transcript up to, not including, this message */
            if (tls_next_handshake_msg(c, &mtype, &mbody, &mlen) != 0) {
                tls_close(c); if (err_out) *err_out = -11; return 0;
            }
            if (mtype == TLS_HS_FINISHED) {
                sha256_final(&hcopy, hsum);
                tls_prf_sha256(master, 48, "server finished", hsum, 32, verify, 12);
                int diff = (mlen != 16);
                for (size_t i = 0; i < 12 && !diff; ++i) diff |= mbody[4 + i] ^ verify[i];
                if (diff) {
                    kfree(mbody);
                    g_tls_error = "handshake was tampered with (bad Finished)";
                    serial_printf("[TLS ] REJECTED %s: %s\n", sni_host ? sni_host : "?", g_tls_error);
                    tls_close(c); if (err_out) *err_out = -12; return 0;
                }
                got_sfin = 1;
            }
            kfree(mbody);
        }
    }

    serial_printf("[TLS ] Handshake OK (%s, CN='%s')\n",
                  tls_cipher_name(c), c->peer_cn[0] ? c->peer_cn : sni_host);
    g_tls_error = "ok";
    if (err_out) *err_out = 0;
    return c;
}

TlsConn *tls_connect(int tcp_sock, const char *sni_host, int *err_out)
{
    return tls_connect_ex(tcp_sock, sni_host, 1, err_out);
}

int tls_readable(TlsConn *c, uint32_t timeout_ms)
{
    if (c->rx_plain && c->rx_plain_off < c->rx_plain_len) return 1;
    return net_tcp_readable(c->sock, timeout_ms);
}

int tls_send(TlsConn *c, const void *data, size_t len)
{
    if (!c || !data) return -1;
    const uint8_t *p = (const uint8_t *)data;
    size_t sent = 0;
    while (sent < len) {
        size_t chunk = (len - sent > 4096) ? 4096 : (len - sent);
        if (tls_send_raw_record(c, TLS_CT_APPDATA, p + sent, chunk) != 0)
            return sent ? (int)sent : -1;
        sent += chunk;
    }
    return (int)sent;
}

int tls_recv(TlsConn *c, void *buf, size_t cap)
{
    if (!c || !buf || cap == 0) return -1;
    if (c->rx_plain && c->rx_plain_off < c->rx_plain_len) {
        size_t avail = c->rx_plain_len - c->rx_plain_off;
        size_t cp = (cap < avail) ? cap : avail;
        kmemcpy(buf, c->rx_plain + c->rx_plain_off, cp);
        c->rx_plain_off += cp;
        if (c->rx_plain_off >= c->rx_plain_len) {
            kfree(c->rx_plain);
            c->rx_plain = 0;
            c->rx_plain_len = 0;
            c->rx_plain_off = 0;
        }
        return (int)cp;
    }

    for (;;) {
        uint8_t ct = 0, *rec = 0;
        size_t rlen = 0;
        int rc = tls_recv_record(c, &ct, &rec, &rlen);
        if (rc != 0) return -1;
        if (ct == TLS_CT_ALERT) {
            int close_notify = (rlen >= 2 && rec[1] == 0);
            kfree(rec);
            return close_notify ? 0 : -1;
        }
        if (ct == TLS_CT_HANDSHAKE && c->v13) {
            int bad = tls_post_handshake_13(c, rec, rlen);
            kfree(rec);
            if (bad) return -1;
            continue;
        }
        if (ct != TLS_CT_APPDATA || rlen == 0) {
            kfree(rec);
            continue;
        }
        size_t cp = (cap < rlen) ? cap : rlen;
        kmemcpy(buf, rec, cp);
        if (cp < rlen) {
            c->rx_plain = rec;
            c->rx_plain_len = rlen;
            c->rx_plain_off = cp;
        } else {
            kfree(rec);
        }
        return (int)cp;
    }
}

void tls_close(TlsConn *c)
{
    if (!c) return;
    if (c->encrypted_tx) {
        uint8_t alert[2] = { 1, 0 }; /* close_notify */
        (void)tls_send_raw_record(c, TLS_CT_ALERT, alert, 2);
    }
    if (c->rx_plain) kfree(c->rx_plain);
    if (c->hs_buf) kfree(c->hs_buf);
    kfree(c);
}

const char *tls_cipher_name(const TlsConn *c)
{
    if (!c) return "none";
    switch (c->cipher) {
        case CS_ECDHE_RSA_CHACHA20:   return "ECDHE-RSA-CHACHA20-POLY1305";
        case CS_ECDHE_ECDSA_CHACHA20: return "ECDHE-ECDSA-CHACHA20-POLY1305";
        case CS_ECDHE_RSA_AES128_GCM: return "ECDHE-RSA-AES128-GCM-SHA256";
        case CS_ECDHE_ECDSA_AES128_GCM: return "ECDHE-ECDSA-AES128-GCM-SHA256";
        case CS_TLS13_CHACHA20:   return "TLS1.3-CHACHA20-POLY1305";
        case CS_TLS13_AES128_GCM: return "TLS1.3-AES128-GCM-SHA256";
        default: return "TLS1.2";
    }
}

const char *tls_peer_cn(const TlsConn *c)
{
    return (c && c->peer_cn[0]) ? c->peer_cn : "";
}

const char *tls_last_error(void)
{
    return g_tls_error;
}
