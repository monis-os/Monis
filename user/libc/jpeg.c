/* jpeg.c -- from-scratch JFIF/Exif JPEG decoder for the freestanding libc.
 *
 * Supports baseline sequential (SOF0/SOF1) and progressive (SOF2) Huffman
 * coded JPEGs, 8-bit samples, 1 (grayscale) or 3 (YCbCr, or RGB via Adobe
 * APP14 transform=0) components, any sampling factors, restart markers,
 * multiple quant/Huffman tables. No floating point anywhere.
 *
 * Arithmetic coding, 12-bit precision, lossless mode and CMYK (4 component)
 * JPEGs are not implemented and yield IMG_E_FORMAT.
 *
 * Malformed/truncated input is handled best-effort: once a valid frame
 * header (SOF) and at least one scan have been established, running out of
 * data simply leaves the not-yet-decoded coefficients at zero (which decode
 * to a neutral mid-gray after the IDCT + level shift) and the function still
 * returns success with whatever was decoded. IMG_E_CORRUPT is only returned
 * when we cannot even establish valid dimensions/component info.
 */

#include <image.h>
#include <stdint.h>
#include <stddef.h>
#include <stdlib.h>
#include <string.h>

/* ------------------------------------------------------------------ */
/* Zigzag scan order: maps a zigzag coefficient index (as encoded in the
 * bitstream) to its natural (row-major) position in an 8x8 block. This
 * exact ordering is mandated by ITU-T.81 Annex A. */
static const uint8_t zigzag[64] = {
    0,  1,  8, 16,  9,  2,  3, 10,
   17, 24, 32, 25, 18, 11,  4,  5,
   12, 19, 26, 33, 40, 48, 41, 34,
   27, 20, 13,  6,  7, 14, 21, 28,
   35, 42, 49, 56, 57, 50, 43, 36,
   29, 22, 15, 23, 30, 37, 44, 51,
   58, 59, 52, 45, 38, 31, 39, 46,
   53, 60, 61, 54, 47, 55, 62, 63
};

/* ------------------------------------------------------------------ */
/* Huffman table: derived mincode/maxcode/valptr arrays (ITU-T.81 Annex C). */
struct huff_tbl {
    uint8_t bits[17];      /* bits[l] = number of codes of length l (1..16) */
    uint8_t vals[256];
    int nvals;
    int32_t mincode[17];
    int32_t maxcode[17];   /* -1 if no codes of that length */
    int32_t valptr[17];
    int valid;
};

static void huff_build(struct huff_tbl *t)
{
    int code = 0, k = 0;
    for (int l = 1; l <= 16; l++) {
        if (t->bits[l] == 0) {
            t->maxcode[l] = -1;
        } else {
            t->valptr[l] = k;
            t->mincode[l] = code;
            code += t->bits[l];
            k += t->bits[l];
            t->maxcode[l] = code - 1;
        }
        code <<= 1;
    }
    t->nvals = k;
    t->valid = 1;
}

/* ------------------------------------------------------------------ */
/* Bit reader over the entropy-coded segment. Handles 0xFF00 byte stuffing
 * and stops cleanly (without consuming) at a marker. `stop` latches once
 * we hit true end-of-buffer or a bad Huffman code, so callers can bail out
 * of the whole scan without risk of spinning forever on corrupt data. */
struct bitreader {
    const uint8_t *data;
    size_t len;
    size_t pos;
    uint32_t acc;
    int nbits;
    int stop;   /* latched: EOF or decode error, caller should abandon scan */
};

static int br_fill_byte(struct bitreader *br)
{
    if (br->pos >= br->len) { br->stop = 1; return -1; }
    uint8_t b = br->data[br->pos++];
    if (b == 0xFF) {
        if (br->pos >= br->len) { br->pos--; br->stop = 1; return -1; }
        uint8_t b2 = br->data[br->pos];
        if (b2 == 0x00) {
            br->pos++; /* stuffed literal 0xFF */
        } else {
            /* marker (restart or otherwise): unconsume the 0xFF, stop
             * without setting br->stop -- the caller checks for a restart
             * marker explicitly, or the scan simply ends here. */
            br->pos--;
            return -1;
        }
    }
    return b;
}

static int br_getbit(struct bitreader *br)
{
    if (br->stop) return 0;
    if (br->nbits == 0) {
        int b = br_fill_byte(br);
        if (b < 0) {
            /* Could be a real marker (not EOF) -- either way we have no
             * more bits to give for this call. */
            return 0;
        }
        br->acc = (uint32_t)b;
        br->nbits = 8;
    }
    br->nbits--;
    return (int)((br->acc >> br->nbits) & 1);
}

static int br_getbits(struct bitreader *br, int n)
{
    int v = 0;
    for (int i = 0; i < n; i++) v = (v << 1) | br_getbit(br);
    return v;
}

static int extend(int v, int t)
{
    return (v < (1 << (t - 1))) ? v - (1 << t) + 1 : v;
}

static int receive_extend(struct bitreader *br, int t)
{
    if (t <= 0) return 0;
    if (t > 16) t = 16; /* defensive clamp; never valid in practice */
    int v = br_getbits(br, t);
    return extend(v, t);
}

/* Decode one Huffman symbol. Returns -1 (and sets br->stop) on any failure:
 * invalid table, EOF, or a bit pattern that matches no code -- all treated
 * the same way so the caller can cleanly abandon the rest of the scan. */
static int huff_decode(struct bitreader *br, struct huff_tbl *tbl)
{
    if (!tbl || !tbl->valid) { br->stop = 1; return -1; }
    int code = 0;
    for (int l = 1; l <= 16; l++) {
        code = (code << 1) | br_getbit(br);
        if (br->stop) return -1;
        if (tbl->maxcode[l] != -1 && code >= tbl->mincode[l] && code <= tbl->maxcode[l]) {
            int idx = tbl->valptr[l] + (code - tbl->mincode[l]);
            if (idx < 0 || idx >= tbl->nvals) { br->stop = 1; return -1; }
            return tbl->vals[idx];
        }
    }
    br->stop = 1;
    return -1;
}

/* ------------------------------------------------------------------ */
/* Integer 8x8 IDCT: direct separable formulation (not a fast algorithm,
 * but simple, obviously correct, and fast enough: ~1k integer mul/adds per
 * block, well within the perf target).
 *
 * f(x,y) = (1/4) * sum_u sum_v C(u)C(v) F(u,v) cos((2x+1)u*pi/16) cos((2y+1)v*pi/16)
 * with C(0) = 1/sqrt(2), C(k>0) = 1.
 *
 * cos16[k] = round(4096 * cos(k*pi/16)) for k = 0..31 (full period via
 * symmetry). get_cos(u,x) additionally folds in C(u), giving a table whose
 * entries are already round(4096 * C(u) * cos((2x+1)u*pi/16)).
 * Each 1-D pass (row then column) divides by (2*4096) = 8192 with rounding;
 * two passes together realize the overall 1/4 normalization. */
static const int16_t cos16[32] = {
    4096, 4017, 3784, 3406, 2896, 2276, 1567,  799,
       0, -799,-1567,-2276,-2896,-3406,-3784,-4017,
   -4096,-4017,-3784,-3406,-2896,-2276,-1567, -799,
       0,  799, 1567, 2276, 2896, 3406, 3784, 4017
};

static inline int32_t get_cos(int u, int x)
{
    if (u == 0) return 2896; /* 4096 * 1/sqrt(2) */
    int n = ((2 * x + 1) * u) & 31;
    return cos16[n];
}

/* In-place 8x8 IDCT: `blk` holds dequantized coefficients (natural order)
 * on entry, and clamped 0..255 pixel samples (still natural/raster order)
 * on exit. Two fast paths keep the common cases cheap: a DC-only block
 * (frequent for chroma / high-compression luma) collapses to a single
 * flat fill, and rows/columns that are all-zero after dequantization skip
 * their multiply-accumulate loop entirely. */
static void idct_8x8(int32_t *blk)
{
    int any_ac = 0;
    for (int i = 1; i < 64; i++) if (blk[i]) { any_ac = 1; break; }
    if (!any_ac) {
        int64_t sum = (int64_t)blk[0] * 2896;
        int32_t g = (int32_t)((sum + 4096) >> 13); /* pass-1 result, same for all x */
        int64_t sum2 = (int64_t)g * 2896;
        int32_t val = (int32_t)((sum2 + 4096) >> 13) + 128;
        if (val < 0) val = 0;
        if (val > 255) val = 255;
        for (int i = 0; i < 64; i++) blk[i] = val;
        return;
    }

    /* get_cos(u, 7-x) == (-1)^u * get_cos(u, x) (the DCT-III basis is
     * mirror-(anti)symmetric about the block center), so each pass only
     * needs to evaluate x = 0..3: summing the even-u and odd-u taps
     * separately gives both f(x) = even+odd and f(7-x) = even-odd from the
     * same 8 multiplies, halving the work of the naive O(8x8) pass. */
    int32_t tmp[64];
    for (int v = 0; v < 8; v++) {
        const int32_t *row = &blk[v * 8];
        int32_t *orow = &tmp[v * 8];
        int rowzero = !(row[0] | row[1] | row[2] | row[3] | row[4] | row[5] | row[6] | row[7]);
        if (rowzero) {
            for (int x = 0; x < 8; x++) orow[x] = 0;
            continue;
        }
        for (int x = 0; x < 4; x++) {
            int64_t even = 0, odd = 0;
            if (row[0]) even += (int64_t)row[0] * get_cos(0, x);
            if (row[2]) even += (int64_t)row[2] * get_cos(2, x);
            if (row[4]) even += (int64_t)row[4] * get_cos(4, x);
            if (row[6]) even += (int64_t)row[6] * get_cos(6, x);
            if (row[1]) odd += (int64_t)row[1] * get_cos(1, x);
            if (row[3]) odd += (int64_t)row[3] * get_cos(3, x);
            if (row[5]) odd += (int64_t)row[5] * get_cos(5, x);
            if (row[7]) odd += (int64_t)row[7] * get_cos(7, x);
            orow[x] = (int32_t)((even + odd + 4096) >> 13);
            orow[7 - x] = (int32_t)((even - odd + 4096) >> 13);
        }
    }
    for (int x = 0; x < 8; x++) {
        int colzero = 1;
        for (int v = 0; v < 8; v++) if (tmp[v * 8 + x]) { colzero = 0; break; }
        if (colzero) {
            for (int y = 0; y < 8; y++) blk[y * 8 + x] = 128;
            continue;
        }
        int32_t c0 = tmp[0 * 8 + x], c1 = tmp[1 * 8 + x], c2 = tmp[2 * 8 + x], c3 = tmp[3 * 8 + x];
        int32_t c4 = tmp[4 * 8 + x], c5 = tmp[5 * 8 + x], c6 = tmp[6 * 8 + x], c7 = tmp[7 * 8 + x];
        for (int y = 0; y < 4; y++) {
            int64_t even = 0, odd = 0;
            if (c0) even += (int64_t)c0 * get_cos(0, y);
            if (c2) even += (int64_t)c2 * get_cos(2, y);
            if (c4) even += (int64_t)c4 * get_cos(4, y);
            if (c6) even += (int64_t)c6 * get_cos(6, y);
            if (c1) odd += (int64_t)c1 * get_cos(1, y);
            if (c3) odd += (int64_t)c3 * get_cos(3, y);
            if (c5) odd += (int64_t)c5 * get_cos(5, y);
            if (c7) odd += (int64_t)c7 * get_cos(7, y);

            int32_t val = (int32_t)((even + odd + 4096) >> 13) + 128;
            if (val < 0) val = 0;
            if (val > 255) val = 255;
            blk[y * 8 + x] = val;

            val = (int32_t)((even - odd + 4096) >> 13) + 128;
            if (val < 0) val = 0;
            if (val > 255) val = 255;
            blk[(7 - y) * 8 + x] = val;
        }
    }
}

/* ------------------------------------------------------------------ */
#define MAXCOMP 4
#define MAXQTAB 4
#define MAXHTAB 4

struct comp {
    int id;
    int h, v;               /* sampling factors */
    int tq;                 /* quant table index */
    int dc_pred;
    int bpl, bpc;            /* actual (non-padded) blocks wide/high */
    int abw, abh;            /* allocated (MCU-padded) blocks wide/high */
    int16_t *coef;            /* abw*abh blocks * 64 coefficients, natural order */
    uint8_t *samples;         /* abw*8 x abh*8 reconstructed samples (after IDCT) */
};

struct jdec {
    const uint8_t *data;
    size_t len;

    int width, height;
    int ncomp;
    int progressive;
    struct comp comp[MAXCOMP];

    uint16_t qtab[MAXQTAB][64];   /* zigzag order, matches decode indexing */
    int qtab_valid[MAXQTAB];
    struct huff_tbl dctab[MAXHTAB];
    struct huff_tbl actab[MAXHTAB];

    int restart_interval;
    int adobe_transform;   /* -1 = no Adobe marker seen */

    int max_h, max_v;
    int mcus_per_line, mcus_per_col;

    int have_frame;
    int have_scan;
    int oom;
};

static void free_components(struct jdec *jd)
{
    for (int i = 0; i < MAXCOMP; i++) {
        free(jd->comp[i].coef);
        free(jd->comp[i].samples);
        jd->comp[i].coef = NULL;
        jd->comp[i].samples = NULL;
    }
}

/* ---- marker-segment parsing helpers (bounds-checked) ---- */

static int rd_u16(const uint8_t *d, size_t len, size_t pos)
{
    if (pos + 2 > len) return -1;
    return (d[pos] << 8) | d[pos + 1];
}

static void parse_dqt(struct jdec *jd, size_t pos, size_t seg_end)
{
    while (pos < seg_end) {
        if (pos + 1 > jd->len) return;
        int pqtq = jd->data[pos++];
        int pq = pqtq >> 4, tq = pqtq & 15;
        if (tq >= MAXQTAB) return;
        for (int k = 0; k < 64; k++) {
            int val;
            if (pq) {
                if (pos + 2 > jd->len || pos + 2 > seg_end) return;
                val = (jd->data[pos] << 8) | jd->data[pos + 1];
                pos += 2;
            } else {
                if (pos + 1 > jd->len || pos + 1 > seg_end) return;
                val = jd->data[pos++];
            }
            jd->qtab[tq][k] = (uint16_t)val;
        }
        jd->qtab_valid[tq] = 1;
    }
}

static void parse_dht(struct jdec *jd, size_t pos, size_t seg_end)
{
    while (pos < seg_end) {
        if (pos + 17 > jd->len) return;
        int tcth = jd->data[pos++];
        int tc = tcth >> 4, th = tcth & 15;
        if (th >= MAXHTAB) return;
        struct huff_tbl *t = tc ? &jd->actab[th] : &jd->dctab[th];
        memset(t, 0, sizeof(*t));
        int total = 0;
        for (int l = 1; l <= 16; l++) {
            t->bits[l] = jd->data[pos++];
            total += t->bits[l];
        }
        if (total > 256) return;
        if (pos + (size_t)total > jd->len || pos + (size_t)total > seg_end) {
            /* truncated value list: take what we can, rest stays 0 */
            total = (int)((seg_end < jd->len ? seg_end : jd->len) - pos);
            if (total < 0) total = 0;
        }
        for (int i = 0; i < total; i++) t->vals[i] = jd->data[pos++];
        huff_build(t);
    }
}

/* ---- component/frame setup ---- */

static int alloc_components(struct jdec *jd)
{
    jd->max_h = jd->max_v = 1;
    for (int i = 0; i < jd->ncomp; i++) {
        if (jd->comp[i].h > jd->max_h) jd->max_h = jd->comp[i].h;
        if (jd->comp[i].v > jd->max_v) jd->max_v = jd->comp[i].v;
    }
    jd->mcus_per_line = (jd->width + 8 * jd->max_h - 1) / (8 * jd->max_h);
    jd->mcus_per_col = (jd->height + 8 * jd->max_v - 1) / (8 * jd->max_v);

    for (int i = 0; i < jd->ncomp; i++) {
        struct comp *c = &jd->comp[i];
        c->abw = jd->mcus_per_line * c->h;
        c->abh = jd->mcus_per_col * c->v;
        /* actual (non-padded) block extent, per ITU-T.81 A.2.4 */
        long long numx = (long long)jd->width * c->h;
        long long numy = (long long)jd->height * c->v;
        c->bpl = (int)((numx + (long long)jd->max_h * 8 - 1) / ((long long)jd->max_h * 8));
        c->bpc = (int)((numy + (long long)jd->max_v * 8 - 1) / ((long long)jd->max_v * 8));
        if (c->bpl > c->abw) c->bpl = c->abw;
        if (c->bpc > c->abh) c->bpc = c->abh;
        size_t nblocks = (size_t)c->abw * (size_t)c->abh;
        if (nblocks == 0) nblocks = 1;
        c->coef = calloc(nblocks * 64, sizeof(int16_t));
        if (!c->coef) { jd->oom = 1; return 0; }
    }
    return 1;
}

/* ---- scan (entropy-coded segment) decoding ---- */

struct scan_state {
    struct comp *sc[MAXCOMP];
    int nsc;
    int ss, se, ah, al;
    int eobrun;
};

static void decode_block_baseline(struct bitreader *br, struct comp *c, int16_t *blk,
                                   struct huff_tbl *dc, struct huff_tbl *ac)
{
    int t = huff_decode(br, dc);
    if (br->stop) return;
    int diff = receive_extend(br, t);
    if (br->stop) return;
    c->dc_pred += diff;
    blk[0] = (int16_t)c->dc_pred;

    int k = 1;
    while (k < 64) {
        int rs = huff_decode(br, ac);
        if (br->stop) return;
        int r = rs >> 4, s = rs & 15;
        if (s == 0) {
            if (r == 15) { k += 16; continue; }
            break; /* EOB */
        }
        k += r;
        if (k >= 64) break;
        int val = receive_extend(br, s);
        if (br->stop) return;
        blk[zigzag[k]] = (int16_t)val;
        k++;
    }
}

static void decode_block_dc_first(struct bitreader *br, struct comp *c, int16_t *blk,
                                   struct huff_tbl *dc, int al)
{
    int t = huff_decode(br, dc);
    if (br->stop) return;
    int diff = receive_extend(br, t);
    if (br->stop) return;
    c->dc_pred += diff;
    blk[0] = (int16_t)(c->dc_pred * (1 << al)); /* multiply, not shift: dc_pred may be negative */
}

static void decode_block_dc_refine(struct bitreader *br, int16_t *blk, int al)
{
    int bit = br_getbit(br);
    if (br->stop) return;
    if (bit) blk[0] |= (int16_t)(1 << al);
}

static void decode_block_ac_first(struct bitreader *br, int16_t *blk, struct huff_tbl *ac,
                                   int ss, int se, int al, int *eobrun)
{
    if (*eobrun > 0) { (*eobrun)--; return; }
    int k = ss;
    while (k <= se) {
        int rs = huff_decode(br, ac);
        if (br->stop) return;
        int r = rs >> 4, s = rs & 15;
        if (s == 0) {
            if (r < 15) {
                int run = (1 << r) - 1;
                if (r) {
                    int extra = br_getbits(br, r);
                    if (br->stop) return;
                    run += extra;
                }
                *eobrun = run;
                return;
            }
            k += 16; /* ZRL */
            continue;
        }
        k += r;
        if (k > se) break;
        int val = receive_extend(br, s);
        if (br->stop) return;
        blk[zigzag[k]] = (int16_t)(val * (1 << al)); /* multiply, not shift: val may be negative */
        k++;
    }
}

static void decode_block_ac_refine(struct bitreader *br, int16_t *blk, struct huff_tbl *ac,
                                    int ss, int se, int al, int *eobrun)
{
    int p1 = 1 << al;
    int m1 = -(1 << al);
    int k = ss;

    if (*eobrun == 0) {
        while (k <= se) {
            int rs = huff_decode(br, ac);
            if (br->stop) return;
            int r = rs >> 4, s = rs & 15;
            int newval = 0;
            if (s == 0) {
                if (r != 15) {
                    int run = (1 << r);
                    if (r) {
                        int extra = br_getbits(br, r);
                        if (br->stop) return;
                        run += extra;
                    }
                    *eobrun = run;
                    break;
                }
                /* r == 15: ZRL -- skip 16 zero-history coeffs */
            } else {
                /* s must be 1: a new coefficient is about to appear */
                int bit = br_getbit(br);
                if (br->stop) return;
                newval = bit ? p1 : m1;
            }
            while (k <= se) {
                int16_t *cp = &blk[zigzag[k]];
                if (*cp != 0) {
                    int bit = br_getbit(br);
                    if (br->stop) return;
                    if (bit) {
                        if (*cp >= 0) *cp = (int16_t)(*cp + p1);
                        else *cp = (int16_t)(*cp + m1);
                    }
                } else {
                    if (r == 0) {
                        if (newval != 0) *cp = (int16_t)newval;
                        k++;
                        break;
                    }
                    r--;
                }
                k++;
            }
        }
    }

    if (*eobrun > 0) {
        for (; k <= se; k++) {
            int16_t *cp = &blk[zigzag[k]];
            if (*cp != 0) {
                int bit = br_getbit(br);
                if (br->stop) return;
                if (bit) {
                    if (*cp >= 0) *cp = (int16_t)(*cp + p1);
                    else *cp = (int16_t)(*cp + m1);
                }
            }
        }
        (*eobrun)--;
    }
}

static int expect_restart(struct bitreader *br)
{
    if (br->pos + 1 < br->len && br->data[br->pos] == 0xFF &&
        br->data[br->pos + 1] >= 0xD0 && br->data[br->pos + 1] <= 0xD7) {
        br->pos += 2;
        br->nbits = 0;
        br->stop = 0;
        return 1;
    }
    return 0;
}

/* ---- color conversion / final assembly ---- */

static inline uint8_t clamp255(int v)
{
    if (v < 0) return 0;
    if (v > 255) return 255;
    return (uint8_t)v;
}

/* Fixed-point (12-bit) linear-interpolation index/weight for upsampling an
 * axis with sampling ratio num/den (component factor / max factor) at
 * output coordinate `pos`, using the standard JPEG centered chroma siting:
 *   src_pos = (pos + 0.5) * num/den - 0.5
 * `dim` bounds the valid (non-padding) extent of the source plane on this
 * axis. When num == den this degenerates to an exact identity mapping
 * (w1 == 0), so unsubsampled components are never blurred. */
#define WBITS 12
static void interp_axis(int pos, int num, int den, int dim, int *i0, int *i1, int *w1)
{
    long long D = 2LL * den;
    long long N = (2LL * pos + 1) * num - den;
    long long fi = (N >= 0) ? (N / D) : -(((-N) + D - 1) / D);
    long long frac = N - fi * D;
    if (frac < 0) { frac += D; fi -= 1; }
    int idx0 = (int)fi;
    int idx1 = idx0 + 1;
    if (dim < 1) dim = 1;
    if (idx0 < 0) idx0 = 0;
    if (idx0 > dim - 1) idx0 = dim - 1;
    if (idx1 < 0) idx1 = 0;
    if (idx1 > dim - 1) idx1 = dim - 1;
    *i0 = idx0;
    *i1 = idx1;
    *w1 = (int)((frac << WBITS) / D);
}

/* Precomputed per-axis interpolation table: index0/index1/weight1 for every
 * output coordinate along one axis, for one component. Building this once
 * per row/column (instead of re-deriving it, with its integer divisions,
 * for every output pixel) is what keeps upsampling fast. */
struct axis_tab {
    int *i0, *i1, *w1;
};

static int build_axis_tab(struct axis_tab *t, int n, int num, int den, int dim)
{
    t->i0 = malloc(sizeof(int) * (size_t)n);
    t->i1 = malloc(sizeof(int) * (size_t)n);
    t->w1 = malloc(sizeof(int) * (size_t)n);
    if (!t->i0 || !t->i1 || !t->w1) return 0;
    for (int p = 0; p < n; p++) interp_axis(p, num, den, dim, &t->i0[p], &t->i1[p], &t->w1[p]);
    return 1;
}

static void free_axis_tab(struct axis_tab *t)
{
    free(t->i0); free(t->i1); free(t->w1);
    t->i0 = t->i1 = t->w1 = NULL;
}

/* Bilinear-sample component `c`'s reconstructed plane at output row (y0,y1,wy
 * already resolved for the current output row) and output column `xi`
 * (looked up from the precomputed x-axis table). */
static inline int sample_row(const uint8_t *row0, const uint8_t *row1,
                              int x0, int x1, int wx, int wy)
{
    int64_t top = (int64_t)row0[x0] * ((1 << WBITS) - wx) + (int64_t)row0[x1] * wx;
    int64_t bot = (int64_t)row1[x0] * ((1 << WBITS) - wx) + (int64_t)row1[x1] * wx;
    return (int)((top * ((1 << WBITS) - wy) + bot * wy) >> (2 * WBITS));
}

/* ------------------------------------------------------------------ */

static int find_sof_and_decode(struct jdec *jd);

int jpeg_decode(const uint8_t *data, size_t len, struct bitmap *out, size_t max_pixels)
{
    if (!data || !out) return IMG_E_CORRUPT;
    out->w = out->h = 0;
    out->px = NULL;
    if (len < 4 || data[0] != 0xFF || data[1] != 0xD8) return IMG_E_FORMAT;

    struct jdec jd_storage;
    struct jdec *jd = &jd_storage;
    memset(jd, 0, sizeof(*jd));
    jd->data = data;
    jd->len = len;
    jd->adobe_transform = -1;
    for (int i = 0; i < MAXQTAB; i++) jd->qtab_valid[i] = 0;

    int rc = find_sof_and_decode(jd);
    if (rc != 0) {
        free_components(jd);
        return rc;
    }
    if (jd->oom) {
        free_components(jd);
        return IMG_E_NOMEM;
    }
    if (!jd->have_frame) {
        free_components(jd);
        return IMG_E_CORRUPT;
    }

    size_t wh = (size_t)jd->width * (size_t)jd->height;
    if (wh > max_pixels) {
        free_components(jd);
        return IMG_E_TOOBIG;
    }
    if (jd->width <= 0 || jd->height <= 0) {
        free_components(jd);
        return IMG_E_CORRUPT;
    }

    /* Dequantize + IDCT every allocated block of every component into a
     * per-component sample plane. */
    for (int i = 0; i < jd->ncomp; i++) {
        struct comp *c = &jd->comp[i];
        size_t pw = (size_t)c->abw * 8, ph = (size_t)c->abh * 8;
        c->samples = malloc(pw * ph);
        if (!c->samples) { free_components(jd); return IMG_E_NOMEM; }
        uint16_t *q = jd->qtab_valid[c->tq] ? jd->qtab[c->tq] : NULL;
        int32_t block[64];
        for (int by = 0; by < c->abh; by++) {
            for (int bx = 0; bx < c->abw; bx++) {
                int16_t *src = c->coef + ((size_t)by * c->abw + bx) * 64;
                /* coefficients are stored in natural order; the quant table
                 * was read in zigzag order, so index it via zigzag[k]. */
                for (int k = 0; k < 64; k++) {
                    int nat = zigzag[k];
                    int qv = q ? q[k] : 1;
                    block[nat] = (int32_t)src[nat] * qv;
                }
                idct_8x8(block);
                uint8_t *drow = c->samples + (size_t)by * 8 * pw + (size_t)bx * 8;
                for (int yy = 0; yy < 8; yy++)
                    for (int xx = 0; xx < 8; xx++)
                        drow[yy * pw + xx] = (uint8_t)block[yy * 8 + xx];
            }
        }
    }

    uint32_t *px = malloc(wh * sizeof(uint32_t));
    if (!px) { free_components(jd); return IMG_E_NOMEM; }

    int w = jd->width, h = jd->height;
    if (jd->ncomp == 1) {
        struct comp *c = &jd->comp[0];
        size_t pw = (size_t)c->abw * 8;
        struct axis_tab xt;
        if (!build_axis_tab(&xt, w, c->h, jd->max_h, c->bpl * 8)) {
            free_components(jd); free(px); return IMG_E_NOMEM;
        }
        for (int y = 0; y < h; y++) {
            int y0, y1, wy;
            interp_axis(y, c->v, jd->max_v, c->bpc * 8, &y0, &y1, &wy);
            const uint8_t *row0 = c->samples + (size_t)y0 * pw;
            const uint8_t *row1 = c->samples + (size_t)y1 * pw;
            uint32_t *drow = px + (size_t)y * w;
            for (int x = 0; x < w; x++) {
                uint8_t yv = (uint8_t)sample_row(row0, row1, xt.i0[x], xt.i1[x], xt.w1[x], wy);
                drow[x] = 0xFF000000u | ((uint32_t)yv << 16) | ((uint32_t)yv << 8) | yv;
            }
        }
        free_axis_tab(&xt);
    } else {
        struct comp *cy = &jd->comp[0], *cb = &jd->comp[1], *cr = &jd->comp[2];
        size_t pwy = (size_t)cy->abw * 8;
        size_t pwb = (size_t)cb->abw * 8;
        size_t pwr = (size_t)cr->abw * 8;
        int rgb_direct = (jd->adobe_transform == 0);
        struct axis_tab xty, xtb, xtr;
        if (!build_axis_tab(&xty, w, cy->h, jd->max_h, cy->bpl * 8) ||
            !build_axis_tab(&xtb, w, cb->h, jd->max_h, cb->bpl * 8) ||
            !build_axis_tab(&xtr, w, cr->h, jd->max_h, cr->bpl * 8)) {
            free_axis_tab(&xty); free_axis_tab(&xtb); free_axis_tab(&xtr);
            free_components(jd); free(px); return IMG_E_NOMEM;
        }
        for (int y = 0; y < h; y++) {
            int yy0, yy1, wyy, yb0, yb1, wyb, yr0, yr1, wyr;
            interp_axis(y, cy->v, jd->max_v, cy->bpc * 8, &yy0, &yy1, &wyy);
            interp_axis(y, cb->v, jd->max_v, cb->bpc * 8, &yb0, &yb1, &wyb);
            interp_axis(y, cr->v, jd->max_v, cr->bpc * 8, &yr0, &yr1, &wyr);
            const uint8_t *yrow0 = cy->samples + (size_t)yy0 * pwy;
            const uint8_t *yrow1 = cy->samples + (size_t)yy1 * pwy;
            const uint8_t *brow0 = cb->samples + (size_t)yb0 * pwb;
            const uint8_t *brow1 = cb->samples + (size_t)yb1 * pwb;
            const uint8_t *rrow0 = cr->samples + (size_t)yr0 * pwr;
            const uint8_t *rrow1 = cr->samples + (size_t)yr1 * pwr;
            uint32_t *drow = px + (size_t)y * w;
            for (int x = 0; x < w; x++) {
                int c0 = sample_row(yrow0, yrow1, xty.i0[x], xty.i1[x], xty.w1[x], wyy);
                int c1 = sample_row(brow0, brow1, xtb.i0[x], xtb.i1[x], xtb.w1[x], wyb);
                int c2 = sample_row(rrow0, rrow1, xtr.i0[x], xtr.i1[x], xtr.w1[x], wyr);
                uint8_t r, g, b;
                if (rgb_direct) {
                    r = (uint8_t)c0; g = (uint8_t)c1; b = (uint8_t)c2;
                } else {
                    int cb2 = c1 - 128, cr2 = c2 - 128;
                    r = clamp255(c0 + ((91881 * cr2) >> 16));
                    g = clamp255(c0 - ((22553 * cb2 + 46802 * cr2) >> 16));
                    b = clamp255(c0 + ((116130 * cb2) >> 16));
                }
                drow[x] = 0xFF000000u | ((uint32_t)r << 16) | ((uint32_t)g << 8) | b;
            }
        }
        free_axis_tab(&xty); free_axis_tab(&xtb); free_axis_tab(&xtr);
    }

    free_components(jd);
    out->w = w;
    out->h = h;
    out->px = px;
    return 0;
}

/* ---- top-level marker loop ---- */

static int find_sof_and_decode(struct jdec *jd)
{
    const uint8_t *d = jd->data;
    size_t len = jd->len;
    size_t pos = 2; /* skip SOI */

    for (int i = 0; i < MAXCOMP; i++) jd->comp[i].coef = NULL;
    jd->restart_interval = 0;

    while (pos < len) {
        /* sync to next marker */
        while (pos < len && d[pos] != 0xFF) pos++;
        if (pos >= len) break;
        while (pos < len && d[pos] == 0xFF) pos++;
        if (pos >= len) break;
        uint8_t marker = d[pos++];
        if (marker == 0x01 || (marker >= 0xD0 && marker <= 0xD7)) continue; /* TEM/RSTn stray */
        if (marker == 0xD9) break; /* EOI */

        int seglen = rd_u16(d, len, pos);
        if (seglen < 2) {
            if (!jd->have_frame) return IMG_E_CORRUPT;
            break; /* truncated header after we already have dims: stop */
        }
        size_t seg_start = pos + 2;
        size_t seg_end = pos + (size_t)seglen;
        if (seg_end > len) seg_end = len;

        if (marker == 0xC0 || marker == 0xC1 || marker == 0xC2) {
            /* SOF0 (baseline), SOF1 (extended sequential), SOF2 (progressive) */
            if (seg_start + 6 > len) return IMG_E_CORRUPT;
            int precision = d[seg_start];
            if (precision != 8) return IMG_E_FORMAT;
            int height = (d[seg_start + 1] << 8) | d[seg_start + 2];
            int width = (d[seg_start + 3] << 8) | d[seg_start + 4];
            int nc = d[seg_start + 5];
            if (width <= 0 || height <= 0) return IMG_E_CORRUPT;
            if (nc != 1 && nc != 3) return IMG_E_FORMAT;
            if (seg_start + 6 + (size_t)nc * 3 > len) return IMG_E_CORRUPT;
            jd->width = width;
            jd->height = height;
            jd->ncomp = nc;
            jd->progressive = (marker == 0xC2);
            size_t p = seg_start + 6;
            for (int i = 0; i < nc; i++) {
                jd->comp[i].id = d[p];
                int hv = d[p + 1];
                int h = hv >> 4, v = hv & 15;
                if (h < 1 || h > 4) h = 1;
                if (v < 1 || v > 4) v = 1;
                jd->comp[i].h = h;
                jd->comp[i].v = v;
                jd->comp[i].tq = d[p + 2] & 3;
                jd->comp[i].dc_pred = 0;
                p += 3;
            }
            if (!alloc_components(jd)) return jd->oom ? IMG_E_NOMEM : IMG_E_CORRUPT;
            jd->have_frame = 1;
        } else if (marker >= 0xC3 && marker <= 0xCF &&
                   marker != 0xC4 && marker != 0xC8 && marker != 0xCC) {
            /* other SOFn: extended/differential/arithmetic/lossless -- unsupported */
            return IMG_E_FORMAT;
        } else if (marker == 0xC4) {
            parse_dht(jd, seg_start, seg_end);
        } else if (marker == 0xDB) {
            parse_dqt(jd, seg_start, seg_end);
        } else if (marker == 0xDD) {
            if (seg_start + 2 <= len) jd->restart_interval = (d[seg_start] << 8) | d[seg_start + 1];
        } else if (marker == 0xEE) {
            /* APP14 Adobe */
            if (seg_end - seg_start >= 12 && memcmp(d + seg_start, "Adobe", 5) == 0) {
                jd->adobe_transform = d[seg_start + 11];
            }
        } else if (marker == 0xDA) {
            if (!jd->have_frame) return IMG_E_CORRUPT;
            if (seg_start + 1 > len) break;
            int ns = d[seg_start];
            if (ns < 1 || ns > MAXCOMP) break;
            if (seg_start + 1 + (size_t)ns * 2 + 3 > len) break;
            struct scan_state st;
            memset(&st, 0, sizeof(st));
            size_t p = seg_start + 1;
            int ok = 1;
            struct huff_tbl *sdc[MAXCOMP], *sac[MAXCOMP];
            for (int i = 0; i < ns; i++) {
                int cs = d[p];
                int tdta = d[p + 1];
                p += 2;
                struct comp *c = NULL;
                for (int j = 0; j < jd->ncomp; j++)
                    if (jd->comp[j].id == cs) { c = &jd->comp[j]; break; }
                if (!c) { ok = 0; break; }
                int td = (tdta >> 4) & 3, ta = tdta & 3;
                st.sc[i] = c;
                sdc[i] = &jd->dctab[td];
                sac[i] = &jd->actab[ta];
            }
            st.nsc = ns;
            st.ss = d[p]; st.se = d[p + 1];
            int ahal = d[p + 2];
            st.ah = ahal >> 4; st.al = ahal & 15;
            p += 3;
            if (st.se > 63) st.se = 63;
            if (st.ss < 0 || st.ss > 63) st.ss = 0;

            jd->have_scan = 1;

            if (ok) {
                struct bitreader br;
                memset(&br, 0, sizeof(br));
                br.data = d;
                br.len = len;
                br.pos = p;

                for (int i = 0; i < ns; i++) st.sc[i]->dc_pred = 0;

                int interleaved = ns > 1;
                int restart = jd->restart_interval;
                int units = 0;

                if (interleaved) {
                    for (int my = 0; my < jd->mcus_per_col && !br.stop; my++) {
                        for (int mx = 0; mx < jd->mcus_per_line && !br.stop; mx++) {
                            if (restart && units == restart) {
                                if (!expect_restart(&br)) { br.stop = 1; break; }
                                units = 0;
                                for (int i = 0; i < ns; i++) st.sc[i]->dc_pred = 0;
                                st.eobrun = 0;
                            }
                            for (int ci = 0; ci < ns && !br.stop; ci++) {
                                struct comp *c = st.sc[ci];
                                for (int by = 0; by < c->v && !br.stop; by++) {
                                    for (int bx = 0; bx < c->h && !br.stop; bx++) {
                                        int gx = mx * c->h + bx;
                                        int gy = my * c->v + by;
                                        int16_t *blk = c->coef + ((size_t)gy * c->abw + gx) * 64;
                                        if (!jd->progressive) {
                                            decode_block_baseline(&br, c, blk, sdc[ci], sac[ci]);
                                        } else if (st.ss == 0) {
                                            if (st.ah == 0) decode_block_dc_first(&br, c, blk, sdc[ci], st.al);
                                            else decode_block_dc_refine(&br, blk, st.al);
                                        }
                                    }
                                }
                            }
                            units++;
                        }
                    }
                } else {
                    struct comp *c = st.sc[0];
                    for (int by = 0; by < c->bpc && !br.stop; by++) {
                        for (int bx = 0; bx < c->bpl && !br.stop; bx++) {
                            if (restart && units == restart) {
                                if (!expect_restart(&br)) { br.stop = 1; break; }
                                units = 0;
                                c->dc_pred = 0;
                                st.eobrun = 0;
                            }
                            int16_t *blk = c->coef + ((size_t)by * c->abw + bx) * 64;
                            if (!jd->progressive) {
                                decode_block_baseline(&br, c, blk, sdc[0], sac[0]);
                            } else if (st.ss == 0) {
                                if (st.ah == 0) decode_block_dc_first(&br, c, blk, sdc[0], st.al);
                                else decode_block_dc_refine(&br, blk, st.al);
                            } else {
                                if (st.ah == 0) decode_block_ac_first(&br, blk, sac[0], st.ss, st.se, st.al, &st.eobrun);
                                else decode_block_ac_refine(&br, blk, sac[0], st.ss, st.se, st.al, &st.eobrun);
                            }
                            units++;
                        }
                    }
                }
                pos = br.pos;
                continue;
            }
        }
        /* default: skip segment (APPn, COM, JFIF APP0, DNL, unknown) */
        pos = seg_end;
    }

    return 0;
}
