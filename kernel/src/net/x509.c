#include "net/x509.h"
#include "net/sha2.h"
#include "cpu/rtc.h"
#include "lib/kstring.h"
#include "mm/heap.h"
#include "fs/vfs.h"

/* =========================================================================
 * X.509 path validation for TLS servers (RFC 5280 / RFC 6125 subset):
 * signatures, validity, basicConstraints, keyUsage, extendedKeyUsage,
 * name constraints (DNS/IP) and subjectAltName. Everything that is critical
 * and not understood is rejected. Local certificate serial revocation is
 * supported through /disk/revoked_serials.txt or /home/revoked_serials.txt.
 * Network CRL/OCSP mechanisms are not implemented.
 * ========================================================================= */

#define MAX_SIG_CHECKS 24 /* bounds the work a hostile chain can cause */

/* --- DER reader --- */
typedef struct { const uint8_t *p, *end; } Der;

/* Reads one element: *tag, content in *body; *whole (optional) includes the header. */
static int der_next(Der *d, uint8_t *tag, Der *body, Der *whole)
{
    const uint8_t *p = d->p;
    if (d->end - p < 2) return 0;
    uint8_t t = p[0];
    if ((t & 0x1Fu) == 0x1Fu) return 0;
    size_t len = p[1];
    p += 2;
    if (len >= 0x80u) {
        size_t nb = len & 0x7Fu;
        if (nb == 0 || nb > 3 || (size_t)(d->end - p) < nb || p[0] == 0) return 0;
        len = 0;
        while (nb--) len = (len << 8) | *p++;
        if (len < 0x80u) return 0;
    }
    if ((size_t)(d->end - p) < len) return 0;
    if (whole) { whole->p = d->p; whole->end = p + len; }
    body->p = p;
    body->end = p + len;
    *tag = t;
    d->p = p + len;
    return 1;
}

static int der_expect(Der *d, uint8_t want, Der *body)
{
    uint8_t t;
    Der save = *d;
    if (der_next(d, &t, body, 0) && t == want) return 1;
    *d = save;
    return 0;
}

static int  der_empty(const Der *d) { return d->p == d->end; }
static size_t der_len(const Der *d) { return (size_t)(d->end - d->p); }

static int der_is(const Der *d, const void *bytes, size_t len)
{
    return der_len(d) == len && kmemcmp(d->p, bytes, len) == 0;
}
#define OID_IS(d, lit) der_is(&(d), lit, sizeof(lit) - 1)

static int der_same(const Der *a, const Der *b)
{
    return der_is(a, b->p, der_len(b));
}

/* --- Parsed certificate --- */
enum {
    EXT_BC = 1, EXT_KU = 2, EXT_EKU = 4, EXT_SAN = 8, EXT_NC = 16
};
#define KU_DIGITAL_SIGNATURE 0x80u
#define KU_CERT_SIGN         0x04u

typedef struct {
    Der      tbs;               /* signed bytes */
    Der      issuer, subject;   /* DER Names, with header */
    Der      serial;
    int64_t  not_before, not_after;
    PubKey   key;
    PkType   sig_type;          /* PK_RSA or PK_EC_P256 (= any ECDSA) */
    size_t   sig_hash;          /* 0: unsupported algorithm */
    Der      sig;
    uint32_t exts;
    int      is_ca;
    int      path_len;          /* -1: unlimited */
    uint8_t  key_usage;
    int      eku_server;
    int      bad_critical;
    Der      san, nc;
    int      used;
} Cert;

static int parse_spki(Der spki, PubKey *k)
{
    Der alg, oid, bits, par;
    kmemset(k, 0, sizeof(*k));
    if (!der_expect(&spki, 0x30, &alg) || !der_expect(&spki, 0x03, &bits) || !der_empty(&spki) ||
        !der_expect(&alg, 0x06, &oid) || der_empty(&bits) || *bits.p++ != 0)
        return 0;

    if (OID_IS(oid, "\x2a\x86\x48\x86\xf7\x0d\x01\x01\x01")) { /* rsaEncryption */
        Der seq, n, e;
        if (!der_expect(&bits, 0x30, &seq) || !der_expect(&seq, 0x02, &n) || !der_expect(&seq, 0x02, &e) ||
            !der_empty(&seq) || !der_empty(&bits) || der_empty(&n) || der_empty(&e))
            return 0;
        if ((n.p[0] | e.p[0]) & 0x80u) return 0;
        while (n.p < n.end && *n.p == 0) ++n.p;
        while (e.p < e.end && *e.p == 0) ++e.p;
        if (der_len(&e) > 8 || der_empty(&n)) return 1; /* well-formed, type stays PK_NONE */
        while (e.p < e.end) k->e = (k->e << 8) | *e.p++;
        k->type  = PK_RSA;
        k->n     = n.p;
        k->n_len = der_len(&n);
        return 1;
    }
    if (OID_IS(oid, "\x2a\x86\x48\xce\x3d\x02\x01")) { /* ecPublicKey */
        if (!der_expect(&alg, 0x06, &par)) return 0;
        PkType t = PK_NONE;
        size_t want = 0;
        if (OID_IS(par, "\x2a\x86\x48\xce\x3d\x03\x01\x07")) { t = PK_EC_P256; want = 64; }
        else if (OID_IS(par, "\x2b\x81\x04\x00\x22"))        { t = PK_EC_P384; want = 96; }
        else return 1;
        if (der_len(&bits) != want + 1 || bits.p[0] != 0x04) return 0;
        k->type      = t;
        k->point     = bits.p + 1;
        k->point_len = want;
        return 1;
    }
    return 1;
}

static int two_digits(const uint8_t *p, uint32_t *v)
{
    if (p[0] < '0' || p[0] > '9' || p[1] < '0' || p[1] > '9') return 0;
    *v = (uint32_t)(p[0] - '0') * 10u + (uint32_t)(p[1] - '0');
    return 1;
}

static int parse_time(Der *d, int64_t *out)
{
    uint8_t tag;
    Der b;
    uint32_t cc = 0, f[6];
    if (!der_next(d, &tag, &b, 0)) return 0;
    if (tag == 0x17 && der_len(&b) == 13) {
        /* UTCTime: 50..99 -> 19xx */
    } else if (tag == 0x18 && der_len(&b) == 15) {
        if (!two_digits(b.p, &cc)) return 0;
        b.p += 2;
    } else {
        return 0;
    }
    for (int i = 0; i < 6; ++i) if (!two_digits(b.p + i * 2, &f[i])) return 0;
    if (b.p[12] != 'Z') return 0;
    if (tag == 0x17) cc = f[0] >= 50 ? 19 : 20;
    if (f[1] < 1 || f[1] > 12 || f[2] < 1 || f[2] > 31 || f[3] > 23 || f[4] > 59 || f[5] > 59) return 0;
    *out = days_from_civil((int64_t)cc * 100 + f[0], f[1], f[2]) * 86400
         + (int64_t)f[3] * 3600 + (int64_t)f[4] * 60 + f[5];
    return 1;
}

static void parse_sig_alg(Der alg, Cert *c)
{
    Der oid;
    c->sig_hash = 0;
    if (!der_expect(&alg, 0x06, &oid)) return;
    if      (OID_IS(oid, "\x2a\x86\x48\x86\xf7\x0d\x01\x01\x0b")) { c->sig_type = PK_RSA; c->sig_hash = 32; }
    else if (OID_IS(oid, "\x2a\x86\x48\x86\xf7\x0d\x01\x01\x0c")) { c->sig_type = PK_RSA; c->sig_hash = 48; }
    else if (OID_IS(oid, "\x2a\x86\x48\x86\xf7\x0d\x01\x01\x0d")) { c->sig_type = PK_RSA; c->sig_hash = 64; }
    else if (OID_IS(oid, "\x2a\x86\x48\xce\x3d\x04\x03\x02"))     { c->sig_type = PK_EC_P256; c->sig_hash = 32; }
    else if (OID_IS(oid, "\x2a\x86\x48\xce\x3d\x04\x03\x03"))     { c->sig_type = PK_EC_P256; c->sig_hash = 48; }
    else if (OID_IS(oid, "\x2a\x86\x48\xce\x3d\x04\x03\x04"))     { c->sig_type = PK_EC_P256; c->sig_hash = 64; }
}

static int parse_extension(Der ext, Cert *c)
{
    Der oid, val, b, seq;
    int critical = 0;
    if (!der_expect(&ext, 0x06, &oid)) return 0;
    if (der_expect(&ext, 0x01, &b)) {
        if (der_len(&b) != 1) return 0;
        critical = (b.p[0] != 0);
    }
    if (!der_expect(&ext, 0x04, &val) || !der_empty(&ext)) return 0;

    uint32_t bit = 0;
    if (der_len(&oid) == 3 && oid.p[0] == 0x55 && oid.p[1] == 0x1D) {
        switch (oid.p[2]) {
            case 19: bit = EXT_BC;  break;
            case 15: bit = EXT_KU;  break;
            case 37: bit = EXT_EKU; break;
            case 17: bit = EXT_SAN; break;
            case 30: bit = EXT_NC;  break;
            case 32: return 1; /* certificatePolicies: informational for TLS */
            default: break;
        }
    }
    if (!bit) {
        if (critical) c->bad_critical = 1;
        return 1;
    }
    if (c->exts & bit) return 0; /* duplicate */
    c->exts |= bit;

    if (bit == EXT_KU) {
        if (!der_expect(&val, 0x03, &b) || der_len(&b) < 2 || !der_empty(&val)) return 0;
        c->key_usage = b.p[1];
        return 1;
    }
    if (!der_expect(&val, 0x30, &seq) || !der_empty(&val)) return 0;
    if (bit == EXT_BC) {
        if (der_expect(&seq, 0x01, &b)) {
            if (der_len(&b) != 1) return 0;
            c->is_ca = (b.p[0] != 0);
        }
        if (der_expect(&seq, 0x02, &b)) {
            if (der_len(&b) != 1 || (b.p[0] & 0x80u)) return 0;
            c->path_len = b.p[0];
        }
        return der_empty(&seq);
    }
    if (bit == EXT_EKU) {
        while (!der_empty(&seq)) {
            if (!der_expect(&seq, 0x06, &b)) return 0;
            if (OID_IS(b, "\x2b\x06\x01\x05\x05\x07\x03\x01") || /* serverAuth */
                OID_IS(b, "\x55\x1d\x25\x00"))                   /* any */
                c->eku_server = 1;
        }
        return 1;
    }
    if (bit == EXT_SAN) c->san = seq;
    else                c->nc  = seq;
    return 1;
}

static int parse_cert(const X509Blob *in, Cert *c)
{
    Der all = { in->der, in->der + in->len }, cert, tbs, alg, alg2, b, val, w;
    uint8_t tag;
    kmemset(c, 0, sizeof(*c));
    c->path_len = -1;

    if (!der_expect(&all, 0x30, &cert) || !der_empty(&all)) return 0;
    if (!der_next(&cert, &tag, &tbs, &c->tbs) || tag != 0x30) return 0;
    if (!der_expect(&cert, 0x30, &alg) || !der_expect(&cert, 0x03, &c->sig) || !der_empty(&cert)) return 0;
    if (der_empty(&c->sig) || *c->sig.p++ != 0) return 0;

    if (!der_expect(&tbs, 0xA0, &b) || !der_expect(&b, 0x02, &w) || !der_is(&w, "\x02", 1)) return 0; /* v3 */
    if (!der_expect(&tbs, 0x02, &c->serial)) return 0; /* serial */
    if (!der_expect(&tbs, 0x30, &alg2) || !der_same(&alg, &alg2)) return 0;
    parse_sig_alg(alg, c);
    if (!der_next(&tbs, &tag, &b, &c->issuer) || tag != 0x30) return 0;
    if (!der_expect(&tbs, 0x30, &val) || !parse_time(&val, &c->not_before) ||
        !parse_time(&val, &c->not_after) || !der_empty(&val)) return 0;
    if (!der_next(&tbs, &tag, &b, &c->subject) || tag != 0x30) return 0;
    if (!der_expect(&tbs, 0x30, &b) || !parse_spki(b, &c->key)) return 0;
    (void)der_expect(&tbs, 0x81, &b); /* unique IDs (obsolete) */
    (void)der_expect(&tbs, 0x82, &b);
    if (der_expect(&tbs, 0xA3, &b)) {
        Der list, ext;
        if (!der_expect(&b, 0x30, &list) || !der_empty(&b)) return 0;
        while (!der_empty(&list))
            if (!der_expect(&list, 0x30, &ext) || !parse_extension(ext, c)) return 0;
    }
    return der_empty(&tbs);
}

static int check_signature(const Cert *c, const PubKey *issuer)
{
    uint8_t h[SHA2_MAX_LEN];
    if (!c->sig_hash || sha2_digest(c->sig_hash, c->tbs.p, der_len(&c->tbs), h) != 0) return 0;
    if (c->sig_type == PK_RSA)
        return rsa_pkcs1_verify(issuer, c->sig_hash, h, c->sig.p, der_len(&c->sig));
    return ecdsa_verify(issuer, c->sig_hash, h, c->sig.p, der_len(&c->sig));
}

/* --- Names --- */
static uint8_t lower(uint8_t ch) { return (ch >= 'A' && ch <= 'Z') ? (uint8_t)(ch + 32) : ch; }

static int same_nocase(const uint8_t *a, const uint8_t *b, size_t n)
{
    for (size_t i = 0; i < n; ++i) if (lower(a[i]) != lower(b[i])) return 0;
    return 1;
}

/* Dotted IPv4 literal -> 4 bytes */
static int parse_ip4(const char *s, uint8_t out[4])
{
    for (int i = 0; i < 4; ++i) {
        uint32_t v = 0;
        int digits = 0;
        while (*s >= '0' && *s <= '9' && digits < 4) { v = v * 10u + (uint32_t)(*s++ - '0'); ++digits; }
        if (digits == 0 || digits > 3 || v > 255) return 0;
        if (i < 3 && *s++ != '.') return 0;
        out[i] = (uint8_t)v;
    }
    return *s == '\0';
}

static int dns_matches(Der pat, const uint8_t *host, size_t hlen)
{
    size_t plen = der_len(&pat);
    if (plen > 2 && pat.p[0] == '*' && pat.p[1] == '.') {
        /* '*' stands for exactly one left-most label, below at least two others */
        size_t dot = 0, dots = 0;
        while (dot < hlen && host[dot] != '.') ++dot;
        if (dot == 0 || dot == hlen) return 0;
        for (size_t i = 1; i < plen; ++i) if (pat.p[i] == '.') ++dots;
        return dots >= 2 && hlen - dot == plen - 1 && same_nocase(pat.p + 1, host + dot, plen - 1);
    }
    return plen == hlen && plen > 0 && same_nocase(pat.p, host, plen);
}

static int host_matches(const Cert *leaf, const char *host, size_t hlen)
{
    uint8_t ip[4], tag;
    int is_ip = parse_ip4(host, ip);
    Der san = leaf->san, name;
    while (!der_empty(&san)) {
        if (!der_next(&san, &tag, &name, 0)) return 0;
        if (is_ip ? (tag == 0x87 && der_is(&name, ip, 4))
                  : (tag == 0x82 && dns_matches(name, (const uint8_t *)host, hlen)))
            return 1;
    }
    return 0;
}

/* Is a DNS name (0x82) or IPv4 address (0x87) inside a constraint of the same type? */
static int in_subtree(uint8_t tag, const Der *name, const Der *base)
{
    if (tag == 0x82) {
        Der b = *base;
        if (!der_empty(&b) && *b.p == '.') ++b.p;
        size_t nl = der_len(name), bl = der_len(&b);
        if (bl == 0) return 1;
        if (nl < bl || !same_nocase(name->end - bl, b.p, bl)) return 0;
        return nl == bl || name->end[-(ptrdiff_t)bl - 1] == '.';
    }
    if (der_len(base) != 2 * der_len(name)) return 0;
    for (size_t i = 0; i < der_len(name); ++i)
        if ((name->p[i] ^ base->p[i]) & base->p[der_len(name) + i]) return 0;
    return 1;
}

static int name_allowed(const Cert *ca, uint8_t tag, const Der *name)
{
    Der nc = ca->nc, list, sub, base;
    uint8_t t;
    for (int excluded = 0; excluded < 2; ++excluded) {
        if (!der_expect(&nc, excluded ? 0xA1 : 0xA0, &list)) continue;
        int seen = 0, hit = 0;
        while (!der_empty(&list)) {
            if (!der_expect(&list, 0x30, &sub) || !der_next(&sub, &t, &base, 0) || !der_empty(&sub)) return 0;
            if (t != 0x82 && t != 0x87) return 0; /* form we cannot enforce */
            if (t != tag) continue;
            seen = 1;
            hit |= in_subtree(tag, name, &base);
        }
        if (excluded ? hit : (seen && !hit)) return 0;
    }
    return der_empty(&nc);
}

static int constraints_ok(const Cert *ca, const Cert *leaf, const char *host, size_t hlen)
{
    if (!(ca->exts & EXT_NC)) return 1;
    uint8_t ip[4], tag;
    Der san = leaf->san, name;
    if (parse_ip4(host, ip)) { name.p = ip; name.end = ip + 4; tag = 0x87; }
    else { name.p = (const uint8_t *)host; name.end = name.p + hlen; tag = 0x82; }
    if (!name_allowed(ca, tag, &name)) return 0;
    while (!der_empty(&san)) {
        if (!der_next(&san, &tag, &name, 0)) return 0;
        if ((tag == 0x82 || tag == 0x87) && !name_allowed(ca, tag, &name)) return 0;
    }
    return 1;
}

/* --- Path building --- */
typedef struct {
    Cert        certs[X509_MAX_CHAIN + X509_HELPERS];
    int         count;
    const char *host;
    size_t      host_len;
    int64_t     now;
    int         sig_checks;
    X509Err     err;            /* most specific failure so far */
    const char *root;
} Path;

static X509Err check_time(const Path *v, const Cert *c)
{
    if (v->now < c->not_before) return X509_ERR_NOT_YET_VALID;
    if (v->now > c->not_after)  return X509_ERR_EXPIRED;
    return X509_OK;
}

/* depth = number of intermediates between cur and the leaf (0 when cur is the leaf) */
static int find_path(Path *v, const Cert *cur, int depth)
{
    for (uint32_t i = 0; i < g_ca_root_count; ++i) {
        const CaRoot *r = &g_ca_roots[i];
        if (!der_is(&cur->issuer, r->subject, r->subject_len)) continue;
        if (v->now > r->not_after) { v->err = X509_ERR_EXPIRED; continue; }
        Der spki = { r->spki, r->spki + r->spki_len }, body;
        PubKey k;
        if (!der_expect(&spki, 0x30, &body) || !parse_spki(body, &k)) continue;
        if (v->sig_checks++ >= MAX_SIG_CHECKS) return 0;
        if (check_signature(cur, &k)) { v->root = r->name; return 1; }
        v->err = cur->sig_hash ? X509_ERR_SIGNATURE : X509_ERR_UNSUPPORTED;
    }

    for (int i = 1; i < v->count; ++i) {
        Cert *ca = &v->certs[i];
        if (ca->used || !der_same(&cur->issuer, &ca->subject)) continue;
        X509Err e = check_time(v, ca);
        if (e == X509_OK && ca->bad_critical) e = X509_ERR_UNSUPPORTED;
        if (e == X509_OK && (!ca->is_ca || ((ca->exts & EXT_KU) && !(ca->key_usage & KU_CERT_SIGN)) ||
                             ((ca->exts & EXT_EKU) && !ca->eku_server)))
            e = X509_ERR_USAGE;
        if (e == X509_OK && ((ca->path_len >= 0 && depth > ca->path_len) ||
                             !constraints_ok(ca, &v->certs[0], v->host, v->host_len)))
            e = X509_ERR_CONSTRAINT;
        if (e == X509_OK) {
            if (v->sig_checks++ >= MAX_SIG_CHECKS) return 0;
            if (!check_signature(cur, &ca->key))
                e = cur->sig_hash ? X509_ERR_SIGNATURE : X509_ERR_UNSUPPORTED;
        }
        if (e != X509_OK) { v->err = e; continue; }
        ca->used = 1;
        if (find_path(v, ca, depth + 1)) return 1;
        ca->used = 0;
    }
    return 0;
}

static int hex_nibble(char c)
{
    if (c >= '0' && c <= '9') return c - '0';
    if (c >= 'a' && c <= 'f') return c - 'a' + 10;
    if (c >= 'A' && c <= 'F') return c - 'A' + 10;
    return -1;
}

static int serial_is_revoked(const Der *serial)
{
    static const char *const paths[] = { "/disk/revoked_serials.txt", "/home/revoked_serials.txt" };
    const uint8_t *sp = serial->p;
    size_t sn = der_len(serial);
    if (sn > 1 && sp[0] == 0) { ++sp; --sn; }

    for (size_t pi = 0; pi < sizeof(paths) / sizeof(paths[0]); ++pi) {
        const void *raw = 0;
        size_t raw_len = 0;
        if (vfs_read_file(paths[pi], &raw, &raw_len) != 0 || !raw)
            continue;
        const char *text = (const char *)raw;
        size_t i = 0;
        while (i < raw_len) {
            size_t line = i;
            while (i < raw_len && text[i] != '\n' && text[i] != '\r') ++i;
            size_t j = line;
            uint8_t out[64];
            size_t bn = 0;
            int hi = -1;
            while (j < i) {
                char c = text[j++];
                if (c == ':' || c == ' ' || c == '\t') continue;
                int h = hex_nibble(c);
                if (h < 0) { bn = (size_t)-1; break; }
                if (hi < 0) hi = h;
                else {
                    if (bn >= sizeof(out)) { bn = (size_t)-1; break; }
                    out[bn++] = (uint8_t)((hi << 4) | h);
                    hi = -1;
                }
            }
            if (hi >= 0) bn = (size_t)-1;
            if (bn != (size_t)-1) {
                const uint8_t *rp = out;
                size_t rn = bn;
                if (rn > 1 && rp[0] == 0) { ++rp; --rn; }
                if (rn == sn && kmemcmp(rp, sp, sn) == 0)
                    return 1;
            }
            while (i < raw_len && (text[i] == '\n' || text[i] == '\r')) ++i;
        }
    }
    return 0;
}

static X509Err verify_path(Path *v, const X509Blob *certs, int count, PubKey *leaf_key)
{
    Cert *leaf = &v->certs[0];
    if (!parse_cert(&certs[0], leaf)) return X509_ERR_PARSE;
    v->count = 1;
    /* Extra certificates that do not parse are ignored; they may not be needed */
    for (int i = 1; i < count && v->count < X509_MAX_CHAIN; ++i)
        if (parse_cert(&certs[i], &v->certs[v->count])) v->count++;
    for (int i = 0; i < X509_HELPERS; ++i)
        if (parse_cert(&g_ca_helpers[i], &v->certs[v->count])) v->count++;

    X509Err e = check_time(v, leaf);
    if (e != X509_OK) return e;
    if (serial_is_revoked(&leaf->serial)) return X509_ERR_REVOKED;
    if (leaf->bad_critical || leaf->key.type == PK_NONE) return X509_ERR_UNSUPPORTED;
    if (((leaf->exts & EXT_KU) && !(leaf->key_usage & KU_DIGITAL_SIGNATURE)) ||
        ((leaf->exts & EXT_EKU) && !leaf->eku_server))
        return X509_ERR_USAGE;
    if (!host_matches(leaf, v->host, v->host_len)) return X509_ERR_HOSTNAME;

    v->err = X509_ERR_UNTRUSTED;
    if (!find_path(v, leaf, 0)) return v->err;
    *leaf_key = leaf->key;
    return X509_OK;
}

X509Err x509_verify(const X509Blob *certs, int count, const char *host, int64_t now,
                    PubKey *leaf_key, const char **root_name)
{
    if (!certs || count < 1) return X509_ERR_PARSE;
    if (!host || !host[0])   return X509_ERR_HOSTNAME;
    if (now < g_ca_roots_built) return X509_ERR_CLOCK;
    Path *v = (Path *)kcalloc(1, sizeof(Path));
    if (!v) return X509_ERR_NOMEM;
    v->host = host;
    v->host_len = kstrlen(host);
    if (v->host[v->host_len - 1] == '.') v->host_len--;
    v->now = now;
    X509Err e = verify_path(v, certs, count, leaf_key);
    if (e == X509_OK && root_name) *root_name = v->root;
    kfree(v);
    return e;
}

void x509_issuer(const X509Blob *cert, char *out, size_t cap)
{
    size_t n = 0;
    out[0] = '\0';
    Cert *c = (Cert *)kcalloc(1, sizeof(Cert));
    if (!c) return;
    if (parse_cert(cert, c)) {
        for (int want = 10; want >= 3; want -= 7) { /* 2.5.4.10 organisation, 2.5.4.3 common name */
            Der name = c->issuer, rdns, set, atv, oid, val;
            uint8_t tag;
            if (!der_expect(&name, 0x30, &rdns)) break;
            while (der_expect(&rdns, 0x31, &set)) {
                if (!der_expect(&set, 0x30, &atv) || !der_expect(&atv, 0x06, &oid) || !der_next(&atv, &tag, &val, 0)) break;
                if (der_len(&oid) != 3 || oid.p[0] != 0x55 || oid.p[1] != 0x04 || oid.p[2] != want) continue;
                if (n && n + 2 < cap) { out[n++] = ','; out[n++] = ' '; }
                for (; val.p < val.end && n + 1 < cap; ++val.p)
                    if (*val.p >= 32 && *val.p != 127) out[n++] = (char)*val.p;
                break;
            }
        }
        out[n] = '\0';
    }
    kfree(c);
}

const char *x509_strerror(X509Err e)
{
    switch (e) {
        case X509_OK:                return "ok";
        case X509_ERR_NOMEM:         return "out of memory";
        case X509_ERR_PARSE:         return "malformed certificate";
        case X509_ERR_UNSUPPORTED:   return "unsupported certificate algorithm or extension";
        case X509_ERR_CLOCK:         return "system clock not set (run 'ntp')";
        case X509_ERR_EXPIRED:       return "certificate expired";
        case X509_ERR_NOT_YET_VALID: return "certificate not yet valid";
        case X509_ERR_HOSTNAME:      return "certificate is for a different host";
        case X509_ERR_USAGE:         return "certificate not allowed for this use";
        case X509_ERR_CONSTRAINT:    return "CA constraint violated";
        case X509_ERR_SIGNATURE:     return "bad certificate signature";
        case X509_ERR_REVOKED:       return "certificate is on the local revocation list";
        case X509_ERR_UNTRUSTED:     return "unknown certificate authority";
    }
    return "certificate error";
}
