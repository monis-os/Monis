/* RFC 1951 DEFLATE decoder with RFC 1950 zlib and RFC 1952 gzip framing.
 * Table-driven canonical Huffman decoding with a 64-bit bit buffer.
 * The output buffer doubles as the 32 KiB sliding window: since the whole
 * decompressed result is kept in memory, back-references just read from
 * already-written output. */
#include <image.h>
#include <stdint.h>
#include <stddef.h>
#include <stdlib.h>
#include <string.h>

/* ---------------- bit reader ---------------- */

typedef struct {
    const uint8_t *src;
    size_t len;     /* total bytes available */
    size_t pos;     /* next unread byte */
    uint64_t bitbuf;
    int bitcnt;     /* valid bits currently in bitbuf, LSB-first */
} bitrd_t;

static void refill(bitrd_t *b) {
    while (b->bitcnt <= 56 && b->pos < b->len) {
        b->bitbuf |= (uint64_t)b->src[b->pos++] << b->bitcnt;
        b->bitcnt += 8;
    }
}

/* Returns -1 if fewer than n bits can ever be made available (truncated). */
static int need_bits(bitrd_t *b, int n) {
    if (b->bitcnt < n) refill(b);
    return (b->bitcnt < n) ? -1 : 0;
}

static uint32_t get_bits(bitrd_t *b, int n) {
    uint32_t v = (uint32_t)(b->bitbuf & (((uint64_t)1 << n) - 1));
    b->bitbuf >>= n;
    b->bitcnt -= n;
    return v;
}

/* Pull one byte; only valid once bitcnt has been aligned to a multiple of 8. */
static int get_byte(bitrd_t *b, uint8_t *out) {
    if (b->bitcnt >= 8) {
        *out = (uint8_t)(b->bitbuf & 0xFF);
        b->bitbuf >>= 8;
        b->bitcnt -= 8;
        return 0;
    }
    if (b->bitcnt == 0) {
        if (b->pos >= b->len) return -1;
        *out = b->src[b->pos++];
        return 0;
    }
    return -1; /* misaligned: should not happen */
}

static void byte_align(bitrd_t *b) {
    int drop = b->bitcnt & 7;
    if (drop) {
        b->bitbuf >>= drop;
        b->bitcnt -= drop;
    }
}

static int read_trailer_bytes(bitrd_t *b, uint8_t *dst, int n) {
    byte_align(b);
    for (int i = 0; i < n; i++)
        if (get_byte(b, &dst[i]) < 0) return -1;
    return 0;
}

/* ---------------- canonical Huffman tables ---------------- */

typedef struct {
    uint16_t sym;
    uint8_t len; /* 0 = unused slot */
} hentry;

typedef struct {
    hentry *tbl;
    int bits; /* index width of tbl (== max code length), 0 if empty */
} huff_t;

static unsigned reverse_bits(unsigned code, int len) {
    unsigned r = 0;
    for (int i = 0; i < len; i++) {
        r = (r << 1) | (code & 1);
        code >>= 1;
    }
    return r;
}

/* Returns 0 ok (h->tbl may be NULL if the tree has no symbols),
 * -1 invalid (over-subscribed / illegally incomplete), -2 out of memory. */
static int build_huffman(const uint8_t *lens, int n, huff_t *h) {
    int count[16] = {0};
    for (int i = 0; i < n; i++) count[lens[i]]++;
    int total = 0;
    for (int i = 1; i <= 15; i++) total += count[i];
    if (total == 0) { h->tbl = NULL; h->bits = 0; return 0; }

    /* An incomplete code (unused code space) is fine: unreachable table
     * slots are left with len==0 and decode_sym() rejects them if the
     * stream ever encodes one (e.g. the fixed distance table only uses
     * 30 of its 32 possible 5-bit codes). Only over-subscription, where
     * more codes are demanded than fit, is invalid. */
    int left = 1;
    for (int i = 1; i <= 15; i++) {
        left <<= 1;
        left -= count[i];
        if (left < 0) return -1; /* over-subscribed */
    }

    int max_len = 15;
    while (max_len > 0 && count[max_len] == 0) max_len--;

    int next_code[16] = {0};
    int code = 0;
    for (int i = 1; i <= max_len; i++) {
        code = (code + count[i - 1]) << 1;
        next_code[i] = code;
    }

    size_t tsize = (size_t)1 << max_len;
    hentry *tbl = calloc(tsize, sizeof(hentry));
    if (!tbl) return -2;

    for (int sym = 0; sym < n; sym++) {
        int len = lens[sym];
        if (!len) continue;
        int c = next_code[len]++;
        unsigned rev = reverse_bits((unsigned)c, len);
        int step = 1 << len;
        for (unsigned idx = rev; idx < tsize; idx += (unsigned)step) {
            tbl[idx].sym = (uint16_t)sym;
            tbl[idx].len = (uint8_t)len;
        }
    }
    h->tbl = tbl;
    h->bits = max_len;
    return 0;
}

/* Decodes one symbol; -1 on error (invalid code or truncated stream). */
static int decode_sym(bitrd_t *b, const hentry *tbl, int bits) {
    if (b->bitcnt < bits) refill(b);
    uint32_t mask = (1u << bits) - 1;
    uint32_t idx = (uint32_t)(b->bitbuf & mask);
    hentry e = tbl[idx];
    if (e.len == 0 || e.len > b->bitcnt) return -1;
    b->bitbuf >>= e.len;
    b->bitcnt -= e.len;
    return e.sym;
}

/* ---------------- output buffer (also the window) ---------------- */

typedef struct {
    uint8_t *buf;
    size_t pos;
    size_t cap;
    size_t max_out;
    int err;
} outbuf_t;

static int outbuf_reserve(outbuf_t *ob, size_t extra) {
    if (extra > ob->max_out - ob->pos) { ob->err = IMG_E_TOOBIG; return -1; }
    size_t need = ob->pos + extra;
    if (need + 1 > ob->cap) {
        size_t newcap = ob->cap ? ob->cap : 1;
        while (newcap < need + 1 && newcap < (SIZE_MAX / 2)) newcap <<= 1;
        if (newcap < need + 1) newcap = need + 1;
        uint8_t *nb = realloc(ob->buf, newcap);
        if (!nb) { ob->err = IMG_E_NOMEM; return -1; }
        ob->buf = nb;
        ob->cap = newcap;
    }
    return 0;
}

static int outbuf_put(outbuf_t *ob, uint8_t c) {
    if (outbuf_reserve(ob, 1) < 0) return -1;
    ob->buf[ob->pos++] = c;
    return 0;
}

static int outbuf_copy_match(outbuf_t *ob, size_t dist, size_t length) {
    if (outbuf_reserve(ob, length) < 0) return -1;
    uint8_t *p = ob->buf;
    size_t pos = ob->pos;
    for (size_t i = 0; i < length; i++) {
        p[pos] = p[pos - dist];
        pos++;
    }
    ob->pos = pos;
    return 0;
}

/* ---------------- DEFLATE block decoding ---------------- */

static const uint16_t len_base[29] = {
    3, 4, 5, 6, 7, 8, 9, 10, 11, 13, 15, 17, 19, 23, 27,
    31, 35, 43, 51, 59, 67, 83, 99, 115, 131, 163, 195, 227, 258
};
static const uint8_t len_extra[29] = {
    0, 0, 0, 0, 0, 0, 0, 0, 1, 1, 1, 1, 2, 2, 2,
    2, 3, 3, 3, 3, 4, 4, 4, 4, 5, 5, 5, 5, 0
};
static const uint16_t dist_base[30] = {
    1, 2, 3, 4, 5, 7, 9, 13, 17, 25, 33, 49, 65, 97, 129,
    193, 257, 385, 513, 769, 1025, 1537, 2049, 3073, 4097, 6145, 8193, 12289, 16385, 24577
};
static const uint8_t dist_extra[30] = {
    0, 0, 0, 0, 1, 1, 2, 2, 3, 3, 4, 4, 5, 5, 6,
    6, 7, 7, 8, 8, 9, 9, 10, 10, 11, 11, 12, 12, 13, 13
};
static const uint8_t clc_order[19] = {
    16, 17, 18, 0, 8, 7, 9, 6, 10, 5, 11, 4, 12, 3, 13, 2, 14, 1, 15
};

static int decode_block(bitrd_t *b, outbuf_t *ob, const huff_t *lit, const huff_t *dist) {
    for (;;) {
        int sym = decode_sym(b, lit->tbl, lit->bits);
        if (sym < 0) return IMG_E_CORRUPT;
        if (sym < 256) {
            if (outbuf_put(ob, (uint8_t)sym) < 0) return ob->err;
        } else if (sym == 256) {
            return 0;
        } else {
            int li = sym - 257;
            if (li >= 29) return IMG_E_CORRUPT;
            if (need_bits(b, len_extra[li]) < 0) return IMG_E_CORRUPT;
            uint32_t length = len_base[li] + get_bits(b, len_extra[li]);

            if (!dist->tbl) return IMG_E_CORRUPT;
            int dsym = decode_sym(b, dist->tbl, dist->bits);
            if (dsym < 0 || dsym >= 30) return IMG_E_CORRUPT;
            if (need_bits(b, dist_extra[dsym]) < 0) return IMG_E_CORRUPT;
            uint32_t distance = dist_base[dsym] + get_bits(b, dist_extra[dsym]);

            if (distance > ob->pos) return IMG_E_CORRUPT;
            if (outbuf_copy_match(ob, distance, length) < 0) return ob->err;
        }
    }
}

static void build_fixed_lit_lens(uint8_t *lens) {
    int i = 0;
    for (; i < 144; i++) lens[i] = 8;
    for (; i < 256; i++) lens[i] = 9;
    for (; i < 280; i++) lens[i] = 7;
    for (; i < 288; i++) lens[i] = 8;
}

static int read_dynamic_tables(bitrd_t *b, huff_t *lit, huff_t *dist) {
    if (need_bits(b, 14) < 0) return IMG_E_CORRUPT;
    int hlit = (int)get_bits(b, 5) + 257;
    int hdist = (int)get_bits(b, 5) + 1;
    int hclen = (int)get_bits(b, 4) + 4;

    uint8_t cl_lens[19] = {0};
    for (int i = 0; i < hclen; i++) {
        if (need_bits(b, 3) < 0) return IMG_E_CORRUPT;
        cl_lens[clc_order[i]] = (uint8_t)get_bits(b, 3);
    }
    huff_t cl_huff;
    int br = build_huffman(cl_lens, 19, &cl_huff);
    if (br == -2) return IMG_E_NOMEM;
    if (br == -1) return IMG_E_CORRUPT;

    int total = hlit + hdist;
    uint8_t *lens = malloc((size_t)total);
    if (!lens) { free(cl_huff.tbl); return IMG_E_NOMEM; }

    int idx = 0, prev = 0;
    while (idx < total) {
        if (!cl_huff.tbl) { free(lens); free(cl_huff.tbl); return IMG_E_CORRUPT; }
        int sym = decode_sym(b, cl_huff.tbl, cl_huff.bits);
        if (sym < 0) { free(lens); free(cl_huff.tbl); return IMG_E_CORRUPT; }
        if (sym < 16) {
            lens[idx++] = (uint8_t)sym;
            prev = sym;
        } else if (sym == 16) {
            if (need_bits(b, 2) < 0) { free(lens); free(cl_huff.tbl); return IMG_E_CORRUPT; }
            int rep = 3 + (int)get_bits(b, 2);
            if (idx == 0 || idx + rep > total) { free(lens); free(cl_huff.tbl); return IMG_E_CORRUPT; }
            for (int k = 0; k < rep; k++) lens[idx++] = (uint8_t)prev;
        } else if (sym == 17) {
            if (need_bits(b, 3) < 0) { free(lens); free(cl_huff.tbl); return IMG_E_CORRUPT; }
            int rep = 3 + (int)get_bits(b, 3);
            if (idx + rep > total) { free(lens); free(cl_huff.tbl); return IMG_E_CORRUPT; }
            for (int k = 0; k < rep; k++) lens[idx++] = 0;
            prev = 0;
        } else if (sym == 18) {
            if (need_bits(b, 7) < 0) { free(lens); free(cl_huff.tbl); return IMG_E_CORRUPT; }
            int rep = 11 + (int)get_bits(b, 7);
            if (idx + rep > total) { free(lens); free(cl_huff.tbl); return IMG_E_CORRUPT; }
            for (int k = 0; k < rep; k++) lens[idx++] = 0;
            prev = 0;
        } else {
            free(lens); free(cl_huff.tbl); return IMG_E_CORRUPT;
        }
    }
    free(cl_huff.tbl);

    int lr = build_huffman(lens, hlit, lit);
    if (lr) { free(lens); return lr == -2 ? IMG_E_NOMEM : IMG_E_CORRUPT; }
    if (!lit->tbl) { free(lens); return IMG_E_CORRUPT; } /* litlen tree needs at least EOB */

    int dr = build_huffman(lens + hlit, hdist, dist);
    free(lens);
    if (dr == -2) { free(lit->tbl); return IMG_E_NOMEM; }
    if (dr == -1) { free(lit->tbl); return IMG_E_CORRUPT; }
    return 0;
}

static int inflate_raw_stream(bitrd_t *b, outbuf_t *ob) {
    int bfinal;
    do {
        if (need_bits(b, 3) < 0) return IMG_E_CORRUPT;
        bfinal = (int)get_bits(b, 1);
        int btype = (int)get_bits(b, 2);

        if (btype == 0) {
            byte_align(b);
            uint8_t lb[4];
            for (int i = 0; i < 4; i++)
                if (get_byte(b, &lb[i]) < 0) return IMG_E_CORRUPT;
            uint16_t slen = (uint16_t)(lb[0] | (lb[1] << 8));
            uint16_t nlen = (uint16_t)(lb[2] | (lb[3] << 8));
            if ((uint16_t)~slen != nlen) return IMG_E_CORRUPT;
            if (outbuf_reserve(ob, slen) < 0) return ob->err;
            for (uint16_t i = 0; i < slen; i++) {
                uint8_t byte;
                if (get_byte(b, &byte) < 0) return IMG_E_CORRUPT;
                ob->buf[ob->pos++] = byte;
            }
        } else if (btype == 1) {
            uint8_t litlens[288], distlens[30];
            build_fixed_lit_lens(litlens);
            for (int i = 0; i < 30; i++) distlens[i] = 5;
            huff_t lit = {0}, dist = {0};
            int lr = build_huffman(litlens, 288, &lit);
            if (lr) return lr == -2 ? IMG_E_NOMEM : IMG_E_CORRUPT;
            int dr = build_huffman(distlens, 30, &dist);
            if (dr) { free(lit.tbl); return dr == -2 ? IMG_E_NOMEM : IMG_E_CORRUPT; }
            int rc = decode_block(b, ob, &lit, &dist);
            free(lit.tbl);
            free(dist.tbl);
            if (rc) return rc;
        } else if (btype == 2) {
            huff_t lit = {0}, dist = {0};
            int hr = read_dynamic_tables(b, &lit, &dist);
            if (hr) return hr;
            int rc = decode_block(b, ob, &lit, &dist);
            free(lit.tbl);
            free(dist.tbl);
            if (rc) return rc;
        } else {
            return IMG_E_CORRUPT; /* BTYPE 3 is reserved */
        }
    } while (!bfinal);
    return 0;
}

/* ---------------- checksums ---------------- */

static uint32_t crc32_calc(const uint8_t *data, size_t len) {
    uint32_t table[256];
    for (uint32_t i = 0; i < 256; i++) {
        uint32_t c = i;
        for (int k = 0; k < 8; k++)
            c = (c & 1) ? (0xEDB88320u ^ (c >> 1)) : (c >> 1);
        table[i] = c;
    }
    uint32_t crc = 0xFFFFFFFFu;
    for (size_t i = 0; i < len; i++)
        crc = table[(crc ^ data[i]) & 0xFF] ^ (crc >> 8);
    return crc ^ 0xFFFFFFFFu;
}

static uint32_t adler32_calc(const uint8_t *data, size_t len) {
    uint32_t a = 1, b = 0;
    const uint32_t MOD = 65521;
    size_t i = 0;
    while (i < len) {
        size_t chunk = len - i;
        if (chunk > 5552) chunk = 5552;
        for (size_t j = 0; j < chunk; j++) {
            a += data[i + j];
            b += a;
        }
        a %= MOD;
        b %= MOD;
        i += chunk;
    }
    return (b << 16) | a;
}

/* ---------------- framing ---------------- */

static int parse_gzip_header(const uint8_t *src, size_t len, size_t *data_start) {
    if (len < 10) return IMG_E_CORRUPT;
    if (src[0] != 0x1F || src[1] != 0x8B) return IMG_E_FORMAT;
    if (src[2] != 8) return IMG_E_FORMAT;
    uint8_t flg = src[3];
    size_t p = 10;

    if (flg & 0x04) { /* FEXTRA */
        if (p + 2 > len) return IMG_E_CORRUPT;
        uint16_t xlen = (uint16_t)(src[p] | (src[p + 1] << 8));
        p += 2;
        if (p + xlen > len) return IMG_E_CORRUPT;
        p += xlen;
    }
    if (flg & 0x08) { /* FNAME */
        while (p < len && src[p] != 0) p++;
        if (p >= len) return IMG_E_CORRUPT;
        p++;
    }
    if (flg & 0x10) { /* FCOMMENT */
        while (p < len && src[p] != 0) p++;
        if (p >= len) return IMG_E_CORRUPT;
        p++;
    }
    if (flg & 0x02) { /* FHCRC */
        if (p + 2 > len) return IMG_E_CORRUPT;
        p += 2;
    }
    *data_start = p;
    return 0;
}

long inflate_mem(const uint8_t *src, size_t len, uint8_t **out, size_t max_out, int format) {
    if (!out) return IMG_E_CORRUPT;
    *out = NULL;
    if (!src && len > 0) return IMG_E_CORRUPT;
    if (max_out > SIZE_MAX - 1) max_out = SIZE_MAX - 1; /* leave room for NUL, no overflow */

    size_t data_start;
    if (format == INFLATE_ZLIB) {
        if (len < 2) return IMG_E_CORRUPT;
        uint8_t cmf = src[0], flg = src[1];
        if ((cmf & 0x0F) != 8) return IMG_E_FORMAT;
        if (((unsigned)cmf * 256u + flg) % 31u != 0) return IMG_E_CORRUPT;
        if (flg & 0x20) return IMG_E_FORMAT; /* preset dictionary unsupported */
        data_start = 2;
    } else if (format == INFLATE_GZIP) {
        int gr = parse_gzip_header(src, len, &data_start);
        if (gr) return gr;
    } else if (format == INFLATE_RAW) {
        data_start = 0;
    } else {
        return IMG_E_FORMAT;
    }

    bitrd_t b;
    b.src = src + data_start;
    b.len = len - data_start;
    b.pos = 0;
    b.bitbuf = 0;
    b.bitcnt = 0;

    outbuf_t ob;
    ob.pos = 0;
    ob.max_out = max_out;
    ob.err = 0;

    size_t init_cap = 65536;
    size_t want = (len > SIZE_MAX / 4) ? SIZE_MAX / 4 : len * 4;
    if (want > init_cap) init_cap = want;
    if (init_cap > max_out) init_cap = max_out;
    ob.cap = init_cap + 1; /* room for NUL, no overflow: max_out <= SIZE_MAX-1 */
    ob.buf = malloc(ob.cap);
    if (!ob.buf) return IMG_E_NOMEM;

    int rc = inflate_raw_stream(&b, &ob);
    if (rc) { free(ob.buf); return rc; }

    if (format == INFLATE_ZLIB) {
        uint8_t tb[4];
        if (read_trailer_bytes(&b, tb, 4) < 0) { free(ob.buf); return IMG_E_CORRUPT; }
        uint32_t stored = ((uint32_t)tb[0] << 24) | ((uint32_t)tb[1] << 16) |
                           ((uint32_t)tb[2] << 8) | tb[3];
        if (stored != adler32_calc(ob.buf, ob.pos)) { free(ob.buf); return IMG_E_CORRUPT; }
    } else if (format == INFLATE_GZIP) {
        uint8_t tb[8];
        if (read_trailer_bytes(&b, tb, 8) < 0) { free(ob.buf); return IMG_E_CORRUPT; }
        uint32_t stored_crc = (uint32_t)tb[0] | ((uint32_t)tb[1] << 8) |
                               ((uint32_t)tb[2] << 16) | ((uint32_t)tb[3] << 24);
        uint32_t stored_isize = (uint32_t)tb[4] | ((uint32_t)tb[5] << 8) |
                                 ((uint32_t)tb[6] << 16) | ((uint32_t)tb[7] << 24);
        if (stored_crc != crc32_calc(ob.buf, ob.pos)) { free(ob.buf); return IMG_E_CORRUPT; }
        if (stored_isize != (uint32_t)(ob.pos & 0xFFFFFFFFu)) { free(ob.buf); return IMG_E_CORRUPT; }
    }

    if (ob.pos + 1 > ob.cap) {
        uint8_t *nb = realloc(ob.buf, ob.pos + 1);
        if (!nb) { free(ob.buf); return IMG_E_NOMEM; }
        ob.buf = nb;
        ob.cap = ob.pos + 1;
    }
    ob.buf[ob.pos] = 0;
    *out = ob.buf;
    return (long)ob.pos;
}
