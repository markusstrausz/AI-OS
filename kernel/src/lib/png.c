#include "lib/png.h"
#include "lib/kstring.h"
#include "mm/heap.h"

typedef struct {
    const uint8_t *src;
    size_t         len;
    size_t         byte_pos;
    uint32_t       bit_buf;
    int            bit_cnt;
} BitStream;

typedef struct {
    uint16_t counts[16];
    uint16_t syms[288];
} HuffTable;

static uint32_t rd_be32(const uint8_t *p)
{
    return ((uint32_t)p[0] << 24) | ((uint32_t)p[1] << 16) | ((uint32_t)p[2] << 8) | (uint32_t)p[3];
}

static void wr_be32(uint8_t *p, uint32_t v)
{
    p[0] = (uint8_t)((v >> 24) & 0xFFu);
    p[1] = (uint8_t)((v >> 16) & 0xFFu);
    p[2] = (uint8_t)((v >> 8) & 0xFFu);
    p[3] = (uint8_t)(v & 0xFFu);
}

static uint32_t bs_bits(BitStream *bs, int n)
{
    while (bs->bit_cnt < n) {
        if (bs->byte_pos >= bs->len) return 0;
        bs->bit_buf |= ((uint32_t)bs->src[bs->byte_pos++]) << bs->bit_cnt;
        bs->bit_cnt += 8;
    }
    uint32_t v = bs->bit_buf & ((1u << n) - 1u);
    bs->bit_buf >>= n;
    bs->bit_cnt -= n;
    return v;
}

static void bs_align(BitStream *bs)
{
    bs->bit_buf = 0;
    bs->bit_cnt = 0;
}

static void huff_build(HuffTable *ht, const uint8_t *lengths, int num_syms)
{
    uint16_t offs[16];
    for (int i = 0; i < 16; ++i) ht->counts[i] = 0;
    for (int i = 0; i < num_syms; ++i) {
        if (lengths[i] < 16) ht->counts[lengths[i]]++;
    }
    ht->counts[0] = 0;
    uint16_t total = 0;
    for (int i = 1; i < 16; ++i) {
        offs[i] = total;
        total = (uint16_t)(total + ht->counts[i]);
    }
    for (int i = 0; i < num_syms; ++i) {
        uint8_t l = lengths[i];
        if (l > 0 && l < 16) ht->syms[offs[l]++] = (uint16_t)i;
    }
}

static int huff_decode(BitStream *bs, const HuffTable *ht)
{
    int code = 0, first = 0, idx = 0;
    for (int len = 1; len <= 15; ++len) {
        code |= (int)bs_bits(bs, 1);
        int cnt = (int)ht->counts[len];
        if (code - cnt < first)
            return (int)ht->syms[idx + (code - first)];
        idx += cnt;
        first = (first + cnt) << 1;
        code <<= 1;
    }
    return -1;
}

static int inflate_zlib(const uint8_t *src, size_t src_len, uint8_t *dst, size_t dst_cap, size_t *out_len)
{
    if (src_len < 6u) return -1;
    if ((src[0] & 0x0Fu) != 8u) return -1; /* Not DEFLATE */
    size_t pos = 2u;
    if (src[1] & 0x20u) pos += 4u; /* FDICT */
    if (pos >= src_len) return -1;

    BitStream bs = { src, src_len, pos, 0u, 0 };
    size_t out = 0;

    static const uint16_t len_base[29] = {
        3,4,5,6,7,8,9,10,11,13,15,17,19,23,27,31,35,43,51,59,67,83,99,115,131,163,195,227,258
    };
    static const uint8_t len_ext[29] = {
        0,0,0,0,0,0,0,0,1,1,1,1,2,2,2,2,3,3,3,3,4,4,4,4,5,5,5,5,0
    };
    static const uint16_t dist_base[30] = {
        1,2,3,4,5,7,9,13,17,25,33,49,65,97,129,193,257,385,513,769,
        1025,1537,2049,3073,4097,6145,8193,12289,16385,24577
    };
    static const uint8_t dist_ext[30] = {
        0,0,0,0,1,1,2,2,3,3,4,4,5,5,6,6,7,7,8,8,9,9,10,10,11,11,12,12,13,13
    };
    static const uint8_t cl_ord[19] = {
        16,17,18,0,8,7,9,6,10,5,11,4,12,3,13,2,14,1,15
    };

    HuffTable *lit_ht = (HuffTable *)kmalloc(sizeof(HuffTable));
    HuffTable *dst_ht = (HuffTable *)kmalloc(sizeof(HuffTable));
    if (!lit_ht || !dst_ht) {
        if (lit_ht) kfree(lit_ht);
        if (dst_ht) kfree(dst_ht);
        return -1;
    }

    int bfinal = 0;
    do {
        bfinal = (int)bs_bits(&bs, 1);
        int btype = (int)bs_bits(&bs, 2);
        if (btype == 0) {
            bs_align(&bs);
            if (bs.byte_pos + 4u > bs.len) { kfree(lit_ht); kfree(dst_ht); return -1; }
            uint16_t blen = (uint16_t)(src[bs.byte_pos] | ((uint16_t)src[bs.byte_pos + 1] << 8));
            bs.byte_pos += 4u;
            if (bs.byte_pos + blen > bs.len || out + blen > dst_cap) {
                kfree(lit_ht); kfree(dst_ht); return -1;
            }
            kmemcpy(dst + out, src + bs.byte_pos, blen);
            bs.byte_pos += blen;
            out += blen;
        } else if (btype == 1 || btype == 2) {
            uint8_t lens[288 + 32];
            if (btype == 1) {
                for (int i = 0; i <= 143; ++i) lens[i] = 8;
                for (int i = 144; i <= 255; ++i) lens[i] = 9;
                for (int i = 256; i <= 279; ++i) lens[i] = 7;
                for (int i = 280; i <= 287; ++i) lens[i] = 8;
                huff_build(lit_ht, lens, 288);
                for (int i = 0; i < 32; ++i) lens[i] = 5;
                huff_build(dst_ht, lens, 32);
            } else {
                int hlit  = (int)bs_bits(&bs, 5) + 257;
                int hdist = (int)bs_bits(&bs, 5) + 1;
                int hclen = (int)bs_bits(&bs, 4) + 4;
                if (hlit > 288 || hdist > 32) { kfree(lit_ht); kfree(dst_ht); return -1; }
                uint8_t cl_lens[19];
                kmemset(cl_lens, 0, sizeof(cl_lens));
                for (int i = 0; i < hclen; ++i) cl_lens[cl_ord[i]] = (uint8_t)bs_bits(&bs, 3);
                huff_build(lit_ht, cl_lens, 19);
                kmemset(lens, 0, sizeof(lens));
                int idx = 0;
                while (idx < hlit + hdist) {
                    int sym = huff_decode(&bs, lit_ht);
                    if (sym < 0) { kfree(lit_ht); kfree(dst_ht); return -1; }
                    if (sym < 16) {
                        lens[idx++] = (uint8_t)sym;
                    } else {
                        int rep = 0;
                        uint8_t val = 0;
                        if (sym == 16) {
                            rep = 3 + (int)bs_bits(&bs, 2);
                            if (idx > 0) val = lens[idx - 1];
                        } else if (sym == 17) {
                            rep = 3 + (int)bs_bits(&bs, 3);
                        } else {
                            rep = 11 + (int)bs_bits(&bs, 7);
                        }
                        while (rep-- > 0 && idx < hlit + hdist) lens[idx++] = val;
                    }
                }
                huff_build(lit_ht, lens, hlit);
                huff_build(dst_ht, lens + hlit, hdist);
            }
            for (;;) {
                int sym = huff_decode(&bs, lit_ht);
                if (sym < 0) { kfree(lit_ht); kfree(dst_ht); return -1; }
                if (sym == 256) break;
                if (sym < 256) {
                    if (out >= dst_cap) { kfree(lit_ht); kfree(dst_ht); return -1; }
                    dst[out++] = (uint8_t)sym;
                } else {
                    int li = sym - 257;
                    if (li < 0 || li >= 29) { kfree(lit_ht); kfree(dst_ht); return -1; }
                    uint32_t length = len_base[li] + bs_bits(&bs, len_ext[li]);
                    int di = huff_decode(&bs, dst_ht);
                    if (di < 0 || di >= 30) { kfree(lit_ht); kfree(dst_ht); return -1; }
                    uint32_t dist = dist_base[di] + bs_bits(&bs, dist_ext[di]);
                    if (dist == 0 || dist > out || out + length > dst_cap) {
                        kfree(lit_ht); kfree(dst_ht); return -1;
                    }
                    for (uint32_t k = 0; k < length; ++k) {
                        dst[out] = dst[out - dist];
                        out++;
                    }
                }
            }
        } else {
            kfree(lit_ht); kfree(dst_ht); return -1;
        }
    } while (!bfinal);

    kfree(lit_ht);
    kfree(dst_ht);
    if (out_len) *out_len = out;
    return 0;
}

static uint8_t paeth_pred(uint8_t a, uint8_t b, uint8_t c)
{
    int p = (int)a + (int)b - (int)c;
    int pa = p - (int)a; if (pa < 0) pa = -pa;
    int pb = p - (int)b; if (pb < 0) pb = -pb;
    int pc = p - (int)c; if (pc < 0) pc = -pc;
    if (pa <= pb && pa <= pc) return a;
    if (pb <= pc) return b;
    return c;
}

int png_decode(const uint8_t *data, size_t size, uint32_t *w_out, uint32_t *h_out, uint32_t **argb_out)
{
    static const uint8_t sig[8] = { 0x89, 'P', 'N', 'G', '\r', '\n', 0x1A, '\n' };
    if (!data || size < 33u || kmemcmp(data, sig, 8) != 0)
        return -1;

    uint32_t w = 0, h = 0;
    uint8_t depth = 0, ctype = 0;
    int have_ihdr = 0;

    uint8_t *idat = (uint8_t *)kmalloc(size);
    if (!idat) return -1;
    size_t idat_len = 0;

    size_t pos = 8u;
    while (pos + 12u <= size) {
        uint32_t clen = rd_be32(data + pos);
        const uint8_t *tag = data + pos + 4u;
        const uint8_t *cptr = data + pos + 8u;
        if (pos + 12u + clen > size) break;

        if (kmemcmp(tag, "IHDR", 4) == 0 && clen >= 13u) {
            w = rd_be32(cptr + 0);
            h = rd_be32(cptr + 4);
            depth = cptr[8];
            ctype = cptr[9];
            have_ihdr = 1;
        } else if (kmemcmp(tag, "IDAT", 4) == 0) {
            kmemcpy(idat + idat_len, cptr, clen);
            idat_len += clen;
        } else if (kmemcmp(tag, "IEND", 4) == 0) {
            break;
        }
        pos += 12u + clen;
    }

    if (!have_ihdr || w == 0 || h == 0 || w > 1024u || h > 1024u || depth != 8u ||
        (ctype != 2u && ctype != 6u && ctype != 0u && ctype != 4u)) {
        kfree(idat);
        return -1;
    }

    uint32_t bpp = (ctype == 6u) ? 4u : ((ctype == 2u) ? 3u : ((ctype == 4u) ? 2u : 1u));
    size_t row_bytes = (size_t)w * bpp;
    size_t raw_cap = (size_t)h * (row_bytes + 1u);
    uint8_t *raw = (uint8_t *)kmalloc(raw_cap);
    if (!raw) { kfree(idat); return -1; }

    size_t raw_len = 0;
    int rc = inflate_zlib(idat, idat_len, raw, raw_cap, &raw_len);
    kfree(idat);
    if (rc != 0 || raw_len < raw_cap) {
        kfree(raw);
        return -1;
    }

    uint32_t *argb = (uint32_t *)kmalloc((size_t)w * (size_t)h * 4u);
    if (!argb) { kfree(raw); return -1; }

    /* Unfilter scanlines in-place */
    uint8_t *prev_row = 0;
    for (uint32_t y = 0; y < h; ++y) {
        uint8_t *row = raw + (size_t)y * (row_bytes + 1u);
        uint8_t filt = row[0];
        uint8_t *pix = row + 1u;
        for (size_t x = 0; x < row_bytes; ++x) {
            uint8_t a = (x >= bpp) ? pix[x - bpp] : 0u;
            uint8_t b = prev_row ? prev_row[x] : 0u;
            uint8_t c = (prev_row && x >= bpp) ? prev_row[x - bpp] : 0u;
            if (filt == 1u)      pix[x] = (uint8_t)(pix[x] + a);
            else if (filt == 2u) pix[x] = (uint8_t)(pix[x] + b);
            else if (filt == 3u) pix[x] = (uint8_t)(pix[x] + (uint8_t)(((uint32_t)a + (uint32_t)b) >> 1));
            else if (filt == 4u) pix[x] = (uint8_t)(pix[x] + paeth_pred(a, b, c));
        }
        prev_row = pix;

        for (uint32_t x = 0; x < w; ++x) {
            uint32_t col = 0xFF000000u;
            if (ctype == 2u) {
                col |= ((uint32_t)pix[x * 3u] << 16) | ((uint32_t)pix[x * 3u + 1u] << 8) | pix[x * 3u + 2u];
            } else if (ctype == 6u) {
                col = ((uint32_t)pix[x * 4u + 3u] << 24) | ((uint32_t)pix[x * 4u] << 16) |
                      ((uint32_t)pix[x * 4u + 1u] << 8) | pix[x * 4u + 2u];
            } else if (ctype == 0u) {
                uint8_t v = pix[x];
                col |= ((uint32_t)v << 16) | ((uint32_t)v << 8) | v;
            } else {
                uint8_t v = pix[x * 2u];
                col = ((uint32_t)pix[x * 2u + 1u] << 24) | ((uint32_t)v << 16) | ((uint32_t)v << 8) | v;
            }
            argb[(size_t)y * w + x] = col;
        }
    }

    kfree(raw);
    if (w_out) *w_out = w;
    if (h_out) *h_out = h;
    if (argb_out) *argb_out = argb;
    else kfree(argb);
    return 0;
}

static uint32_t crc32_calc(const uint8_t *buf, size_t len)
{
    uint32_t c = 0xFFFFFFFFu;
    for (size_t i = 0; i < len; ++i) {
        c ^= buf[i];
        for (int k = 0; k < 8; ++k)
            c = (c >> 1) ^ ((c & 1u) ? 0xEDB88320u : 0u);
    }
    return ~c;
}

static uint32_t adler32_calc(const uint8_t *buf, size_t len)
{
    uint32_t s1 = 1u, s2 = 0u;
    for (size_t i = 0; i < len; ++i) {
        s1 = (s1 + buf[i]) % 65521u;
        s2 = (s2 + s1) % 65521u;
    }
    return (s2 << 16) | s1;
}

uint8_t *png_make_sample(size_t *len_out)
{
    uint32_t w = 64u, h = 48u;
    size_t raw_len = (size_t)h * ((size_t)w * 3u + 1u); /* 9264 B */
    size_t zlen = 2u + 5u + raw_len + 4u;
    size_t tot = 8u + (12u + 13u) + (12u + zlen) + 12u;

    uint8_t *out = (uint8_t *)kmalloc(tot);
    uint8_t *raw = (uint8_t *)kmalloc(raw_len);
    if (!out || !raw) {
        if (out) kfree(out);
        if (raw) kfree(raw);
        return 0;
    }

    for (uint32_t y = 0; y < h; ++y) {
        uint8_t *row = raw + (size_t)y * ((size_t)w * 3u + 1u);
        row[0] = 0u;
        for (uint32_t x = 0; x < w; ++x) {
            uint8_t r = (uint8_t)(24u + (x * 160u) / w);
            uint8_t g = (uint8_t)(48u + (y * 170u) / h);
            uint8_t b = 225u;
            if (x > 16u && x < 48u && y > 10u && y < 38u && ((x - 16u) + (y - 10u) == 32u || x == 32u)) {
                r = 250u; g = 210u; b = 60u;
            }
            row[1u + x * 3u + 0u] = r;
            row[1u + x * 3u + 1u] = g;
            row[1u + x * 3u + 2u] = b;
        }
    }

    size_t p = 0;
    static const uint8_t sig[8] = { 0x89, 'P', 'N', 'G', '\r', '\n', 0x1A, '\n' };
    kmemcpy(out + p, sig, 8); p += 8u;

    /* IHDR */
    wr_be32(out + p, 13u); p += 4u;
    size_t ihdr_start = p;
    kmemcpy(out + p, "IHDR", 4); p += 4u;
    wr_be32(out + p, w); p += 4u;
    wr_be32(out + p, h); p += 4u;
    out[p++] = 8u; out[p++] = 2u; out[p++] = 0u; out[p++] = 0u; out[p++] = 0u;
    wr_be32(out + p, crc32_calc(out + ihdr_start, 17u)); p += 4u;

    /* IDAT (zlib stored block) */
    wr_be32(out + p, (uint32_t)zlen); p += 4u;
    size_t idat_start = p;
    kmemcpy(out + p, "IDAT", 4); p += 4u;
    out[p++] = 0x78u; out[p++] = 0x01u;
    out[p++] = 0x01u; /* BFINAL=1, BTYPE=0 */
    out[p++] = (uint8_t)(raw_len & 0xFFu);
    out[p++] = (uint8_t)((raw_len >> 8) & 0xFFu);
    uint16_t nlen = (uint16_t)(~(uint16_t)raw_len);
    out[p++] = (uint8_t)(nlen & 0xFFu);
    out[p++] = (uint8_t)((nlen >> 8) & 0xFFu);
    kmemcpy(out + p, raw, raw_len); p += raw_len;
    wr_be32(out + p, adler32_calc(raw, raw_len)); p += 4u;
    wr_be32(out + p, crc32_calc(out + idat_start, 4u + zlen)); p += 4u;

    /* IEND */
    wr_be32(out + p, 0u); p += 4u;
    kmemcpy(out + p, "IEND", 4); p += 4u;
    wr_be32(out + p, crc32_calc(out + p - 4u, 4u)); p += 4u;

    kfree(raw);
    if (len_out) *len_out = p;
    return out;
}
