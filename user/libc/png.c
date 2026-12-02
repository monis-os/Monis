/* PNG decoder for the Monis browser: all standard color types, bit depths,
 * Adam7 interlacing, tRNS transparency, and the 5 scanline filters.
 * Relies on inflate_mem() (user/libc/inflate.c) for DEFLATE/zlib decompression.
 */
#include <image.h>
#include <stdint.h>
#include <stddef.h>
#include <stdlib.h>
#include <string.h>

#define PNG_SIG_LEN 8

/* Color types per the PNG spec. */
#define CT_GRAY        0
#define CT_RGB         2
#define CT_PALETTE     3
#define CT_GRAY_ALPHA  4
#define CT_RGBA        6

struct png_reader {
    const uint8_t *p;
    size_t left;
};

static uint32_t rd_be32(const uint8_t *p)
{
    return ((uint32_t)p[0] << 24) | ((uint32_t)p[1] << 16) |
           ((uint32_t)p[2] << 8) | (uint32_t)p[3];
}

/* IHDR fields plus derived info kept around while decoding. */
struct png_info {
    uint32_t width, height;
    uint8_t bit_depth;
    uint8_t color_type;
    uint8_t interlace;
    int has_trns;
    uint16_t trns_gray;                 /* for CT_GRAY, in sample units */
    uint16_t trns_rgb[3];               /* for CT_RGB, in sample units */
    uint8_t trns_palette[256];          /* for CT_PALETTE, alpha per index */
    size_t trns_palette_n;
    uint8_t palette[256 * 3];
    size_t palette_n;
};

/* Number of channels per pixel for a color type. */
static int channels_for(uint8_t color_type)
{
    switch (color_type) {
    case CT_GRAY: return 1;
    case CT_RGB: return 3;
    case CT_PALETTE: return 1;
    case CT_GRAY_ALPHA: return 2;
    case CT_RGBA: return 4;
    default: return 0;
    }
}

/* Bytes per pixel, rounded up, used for filter byte-distance ("bpp"). At
 * bit depths < 8 this is always 1 (single sub-byte sample packed). */
static int bytes_per_pixel(const struct png_info *info)
{
    int ch = channels_for(info->color_type);
    int bits = ch * info->bit_depth;
    return (bits + 7) / 8;
}

/* Bytes in one (unfiltered) scanline for a WxH pass of given color type/depth. */
static size_t row_bytes(const struct png_info *info, uint32_t w)
{
    int ch = channels_for(info->color_type);
    size_t bits = (size_t)w * (size_t)ch * info->bit_depth;
    return (bits + 7) / 8;
}

static uint8_t paeth(int a, int b, int c)
{
    int p = a + b - c;
    int pa = p > a ? p - a : a - p;
    int pb = p > b ? p - b : b - p;
    int pc = p > c ? p - c : c - p;
    if (pa <= pb && pa <= pc) return (uint8_t)a;
    if (pb <= pc) return (uint8_t)b;
    return (uint8_t)c;
}

/* Un-filters one scanline in place. prev may be NULL for the first row. */
static int unfilter_row(uint8_t filter, uint8_t *cur, const uint8_t *prev,
                         size_t nbytes, int bpp)
{
    size_t i;
    if (filter == 0) {
        return 0;
    } else if (filter == 1) {
        for (i = bpp; i < nbytes; i++)
            cur[i] = (uint8_t)(cur[i] + cur[i - bpp]);
        return 0;
    } else if (filter == 2) {
        if (prev)
            for (i = 0; i < nbytes; i++)
                cur[i] = (uint8_t)(cur[i] + prev[i]);
        return 0;
    } else if (filter == 3) {
        for (i = 0; i < nbytes; i++) {
            int a = (i >= (size_t)bpp) ? cur[i - bpp] : 0;
            int b = prev ? prev[i] : 0;
            cur[i] = (uint8_t)(cur[i] + (uint8_t)((a + b) / 2));
        }
        return 0;
    } else if (filter == 4) {
        for (i = 0; i < nbytes; i++) {
            int a = (i >= (size_t)bpp) ? cur[i - bpp] : 0;
            int b = prev ? prev[i] : 0;
            int c = (prev && i >= (size_t)bpp) ? prev[i - bpp] : 0;
            cur[i] = (uint8_t)(cur[i] + paeth(a, b, c));
        }
        return 0;
    }
    return -1; /* unknown filter type */
}

/* Extracts sample `idx` (0-based) of `bit_depth` bits from packed row data. */
static unsigned get_sample(const uint8_t *row, size_t idx, int bit_depth)
{
    if (bit_depth == 8)
        return row[idx];
    if (bit_depth == 16)
        return ((unsigned)row[idx * 2] << 8) | row[idx * 2 + 1];
    /* sub-byte: 1, 2, or 4 bits, MSB first */
    {
        size_t bit_off = idx * (size_t)bit_depth;
        size_t byte_off = bit_off / 8;
        int shift = 8 - bit_depth - (int)(bit_off % 8);
        unsigned mask = (1u << bit_depth) - 1u;
        return (row[byte_off] >> shift) & mask;
    }
}

/* Scales a sample of bit_depth bits up to a full 8-bit value. */
static uint8_t scale_to_8(unsigned v, int bit_depth)
{
    if (bit_depth == 8) return (uint8_t)v;
    if (bit_depth == 16) return (uint8_t)(v >> 8);
    if (bit_depth == 1) return v ? 0xFF : 0x00;
    if (bit_depth == 2) return (uint8_t)(v * 0x55);
    if (bit_depth == 4) return (uint8_t)(v * 0x11);
    return (uint8_t)v;
}

/* Writes one decoded pixel from a row's sample data at pixel index px_idx
 * into the given ARGB destination pixel. */
static void store_pixel(uint32_t *dst, const struct png_info *info,
                         const uint8_t *row, size_t px_idx)
{
    int bd = info->bit_depth;
    switch (info->color_type) {
    case CT_GRAY: {
        unsigned g = get_sample(row, px_idx, bd);
        uint8_t g8 = scale_to_8(g, bd);
        uint8_t a = 0xFF;
        if (info->has_trns && g == info->trns_gray) a = 0x00;
        *dst = ((uint32_t)a << 24) | ((uint32_t)g8 << 16) |
               ((uint32_t)g8 << 8) | g8;
        break;
    }
    case CT_RGB: {
        unsigned r = get_sample(row, px_idx * 3 + 0, bd);
        unsigned g = get_sample(row, px_idx * 3 + 1, bd);
        unsigned b = get_sample(row, px_idx * 3 + 2, bd);
        uint8_t r8 = scale_to_8(r, bd), g8 = scale_to_8(g, bd), b8 = scale_to_8(b, bd);
        uint8_t a = 0xFF;
        if (info->has_trns && r == info->trns_rgb[0] && g == info->trns_rgb[1] &&
            b == info->trns_rgb[2])
            a = 0x00;
        *dst = ((uint32_t)a << 24) | ((uint32_t)r8 << 16) | ((uint32_t)g8 << 8) | b8;
        break;
    }
    case CT_PALETTE: {
        unsigned idx = get_sample(row, px_idx, bd);
        uint8_t r8 = 0, g8 = 0, b8 = 0, a = 0xFF;
        if (idx < info->palette_n) {
            r8 = info->palette[idx * 3 + 0];
            g8 = info->palette[idx * 3 + 1];
            b8 = info->palette[idx * 3 + 2];
        }
        if (idx < info->trns_palette_n)
            a = info->trns_palette[idx];
        *dst = ((uint32_t)a << 24) | ((uint32_t)r8 << 16) | ((uint32_t)g8 << 8) | b8;
        break;
    }
    case CT_GRAY_ALPHA: {
        unsigned g = get_sample(row, px_idx * 2 + 0, bd);
        unsigned a = get_sample(row, px_idx * 2 + 1, bd);
        uint8_t g8 = scale_to_8(g, bd), a8 = scale_to_8(a, bd);
        *dst = ((uint32_t)a8 << 24) | ((uint32_t)g8 << 16) | ((uint32_t)g8 << 8) | g8;
        break;
    }
    case CT_RGBA: {
        unsigned r = get_sample(row, px_idx * 4 + 0, bd);
        unsigned g = get_sample(row, px_idx * 4 + 1, bd);
        unsigned b = get_sample(row, px_idx * 4 + 2, bd);
        unsigned a = get_sample(row, px_idx * 4 + 3, bd);
        uint8_t r8 = scale_to_8(r, bd), g8 = scale_to_8(g, bd);
        uint8_t b8 = scale_to_8(b, bd), a8 = scale_to_8(a, bd);
        *dst = ((uint32_t)a8 << 24) | ((uint32_t)r8 << 16) | ((uint32_t)g8 << 8) | b8;
        break;
    }
    default:
        *dst = 0;
        break;
    }
}

/* Adam7 pass geometry: starting x/y offset and x/y stride, per pass 1..7. */
static const int adam7_xoff[7] = {0, 4, 0, 2, 0, 1, 0};
static const int adam7_yoff[7] = {0, 0, 4, 0, 2, 0, 1};
static const int adam7_xstep[7] = {8, 8, 4, 4, 2, 2, 1};
static const int adam7_ystep[7] = {8, 8, 8, 4, 4, 2, 2};

/* Decodes one pass's worth of scanlines (already unfiltered into `buf`,
 * one row after another) into the destination bitmap using the Adam7
 * geometry for pass `pass` (0-based, 0..6), or plain non-interlaced
 * geometry if pass < 0. */
static void blit_pass(uint32_t *dst, int dst_w, int dst_h,
                       const struct png_info *info, const uint8_t *rows,
                       uint32_t pw, uint32_t ph, int pass)
{
    uint32_t y;
    int xoff = pass >= 0 ? adam7_xoff[pass] : 0;
    int yoff = pass >= 0 ? adam7_yoff[pass] : 0;
    int xstep = pass >= 0 ? adam7_xstep[pass] : 1;
    int ystep = pass >= 0 ? adam7_ystep[pass] : 1;
    size_t rb = row_bytes(info, pw);

    for (y = 0; y < ph; y++) {
        const uint8_t *row = rows + (size_t)y * rb;
        uint32_t x;
        int dy = yoff + (int)y * ystep;
        if (dy < 0 || dy >= dst_h) continue;
        for (x = 0; x < pw; x++) {
            int dx = xoff + (int)x * xstep;
            if (dx < 0 || dx >= dst_w) continue;
            store_pixel(&dst[(size_t)dy * dst_w + dx], info, row, x);
        }
    }
}

/* Un-filters `nrows` consecutive scanlines of `rb` bytes each, in place. */
static int unfilter_all(uint8_t *data, uint32_t nrows, size_t rb, int bpp)
{
    /* Each row is stored as [filter byte][rb bytes of data], packed
     * consecutively; `data` points at the first filter byte. */
    uint8_t *prev = NULL;
    uint32_t y;
    uint8_t *tmp = NULL;
    if (nrows == 0) return 0;
    for (y = 0; y < nrows; y++) {
        uint8_t *row_hdr = data + (size_t)y * (rb + 1);
        uint8_t filter = row_hdr[0];
        uint8_t *cur = row_hdr + 1;
        if (unfilter_row(filter, cur, prev, rb, bpp) != 0) {
            free(tmp);
            return -1;
        }
        prev = cur;
    }
    (void)tmp;
    return 0;
}

int png_decode(const uint8_t *data, size_t len, struct bitmap *out, size_t max_pixels)
{
    static const uint8_t sig[PNG_SIG_LEN] = {0x89, 'P', 'N', 'G', 0x0D, 0x0A, 0x1A, 0x0A};
    struct png_info info;
    size_t pos;
    uint8_t *idat = NULL;
    size_t idat_len = 0, idat_cap = 0;
    uint8_t *raw = NULL;
    long raw_len;
    int rc = 0;
    int have_ihdr = 0;
    size_t max_out;

    if (!data || !out) return IMG_E_FORMAT;
    memset(out, 0, sizeof(*out));
    memset(&info, 0, sizeof(info));

    if (len < PNG_SIG_LEN || memcmp(data, sig, PNG_SIG_LEN) != 0)
        return IMG_E_FORMAT;

    pos = PNG_SIG_LEN;
    while (pos + 8 <= len) {
        uint32_t clen = rd_be32(data + pos);
        const uint8_t *ctype = data + pos + 4;
        const uint8_t *cdata;
        size_t chunk_total;

        if (clen > len || pos + 8 > len - 0) {
            /* overflow-safe bound check below */
        }
        /* pos+8+clen+4 must not overflow / exceed len */
        if (clen > len || pos + 8 + (size_t)clen + 4 < pos || pos + 8 + (size_t)clen + 4 > len) {
            rc = IMG_E_CORRUPT;
            goto done;
        }
        cdata = data + pos + 8;
        chunk_total = 8 + (size_t)clen + 4;

        if (memcmp(ctype, "IHDR", 4) == 0) {
            if (clen < 13) { rc = IMG_E_CORRUPT; goto done; }
            info.width = rd_be32(cdata);
            info.height = rd_be32(cdata + 4);
            info.bit_depth = cdata[8];
            info.color_type = cdata[9];
            /* cdata[10] compression, cdata[11] filter: must be 0 */
            info.interlace = cdata[12];
            if (info.width == 0 || info.height == 0) { rc = IMG_E_CORRUPT; goto done; }
            if (cdata[10] != 0 || cdata[11] != 0) { rc = IMG_E_FORMAT; goto done; }
            if (info.interlace > 1) { rc = IMG_E_FORMAT; goto done; }
            /* validate color type / bit depth combos */
            switch (info.color_type) {
            case CT_GRAY:
                if (info.bit_depth != 1 && info.bit_depth != 2 && info.bit_depth != 4 &&
                    info.bit_depth != 8 && info.bit_depth != 16) { rc = IMG_E_FORMAT; goto done; }
                break;
            case CT_RGB:
            case CT_GRAY_ALPHA:
            case CT_RGBA:
                if (info.bit_depth != 8 && info.bit_depth != 16) { rc = IMG_E_FORMAT; goto done; }
                break;
            case CT_PALETTE:
                if (info.bit_depth != 1 && info.bit_depth != 2 && info.bit_depth != 4 &&
                    info.bit_depth != 8) { rc = IMG_E_FORMAT; goto done; }
                break;
            default:
                rc = IMG_E_FORMAT; goto done;
            }
            if ((size_t)info.width > max_pixels / (info.height ? info.height : 1)) {
                rc = IMG_E_TOOBIG; goto done;
            }
            if ((size_t)info.width * (size_t)info.height > max_pixels) {
                rc = IMG_E_TOOBIG; goto done;
            }
            have_ihdr = 1;
        } else if (memcmp(ctype, "PLTE", 4) == 0) {
            size_t n = clen / 3;
            if (n > 256) n = 256;
            memcpy(info.palette, cdata, n * 3);
            info.palette_n = n;
        } else if (memcmp(ctype, "tRNS", 4) == 0) {
            if (!have_ihdr) { rc = IMG_E_CORRUPT; goto done; }
            info.has_trns = 1;
            if (info.color_type == CT_GRAY) {
                if (clen >= 2) info.trns_gray = (uint16_t)((cdata[0] << 8) | cdata[1]);
            } else if (info.color_type == CT_RGB) {
                if (clen >= 6) {
                    info.trns_rgb[0] = (uint16_t)((cdata[0] << 8) | cdata[1]);
                    info.trns_rgb[1] = (uint16_t)((cdata[2] << 8) | cdata[3]);
                    info.trns_rgb[2] = (uint16_t)((cdata[4] << 8) | cdata[5]);
                }
            } else if (info.color_type == CT_PALETTE) {
                size_t n = clen;
                if (n > 256) n = 256;
                memcpy(info.trns_palette, cdata, n);
                info.trns_palette_n = n;
            }
        } else if (memcmp(ctype, "IDAT", 4) == 0) {
            if (!have_ihdr) { rc = IMG_E_CORRUPT; goto done; }
            if (idat_len + clen > idat_cap) {
                size_t newcap = idat_cap ? idat_cap * 2 : 4096;
                uint8_t *nb;
                while (newcap < idat_len + clen) newcap *= 2;
                nb = realloc(idat, newcap);
                if (!nb) { rc = IMG_E_NOMEM; goto done; }
                idat = nb;
                idat_cap = newcap;
            }
            if (clen) memcpy(idat + idat_len, cdata, clen);
            idat_len += clen;
        } else if (memcmp(ctype, "IEND", 4) == 0) {
            pos += chunk_total;
            break;
        } else if (memcmp(ctype, "fdAT", 4) == 0) {
            /* APNG animation frame data: ignored, we only decode IDAT (first frame). */
        }
        pos += chunk_total;
    }

    if (!have_ihdr || !idat || idat_len == 0) { rc = IMG_E_CORRUPT; goto done; }
    if (info.color_type == CT_PALETTE && info.palette_n == 0) { rc = IMG_E_CORRUPT; goto done; }

    /* Decompress all IDAT data at once. Bound the output generously: worst
     * case is (rowbytes+1) per row, times height, doubled for interlace
     * pass overhead; use a safe multiplier with overflow checks. */
    {
        size_t rb_worst = row_bytes(&info, info.width) + 1;
        size_t rows_worst = (size_t)info.height * 8; /* generous for 7 adam7 passes+1 */
        if (rb_worst != 0 && rows_worst / 8 != info.height) { rc = IMG_E_TOOBIG; goto done; }
        max_out = rb_worst;
        if (max_out != 0 && rows_worst != 0 && max_out > (size_t)-1 / rows_worst) {
            rc = IMG_E_TOOBIG; goto done;
        }
        max_out *= rows_worst;
        if (max_out < 1024) max_out = 1024;
    }

    raw_len = inflate_mem(idat, idat_len, &raw, max_out, INFLATE_ZLIB);
    if (raw_len < 0) {
        rc = (int)raw_len;
        goto done;
    }

    out->w = (int)info.width;
    out->h = (int)info.height;
    out->px = calloc((size_t)info.width * info.height, sizeof(uint32_t));
    if (!out->px) { rc = IMG_E_NOMEM; goto done; }

    if (info.interlace == 0) {
        size_t rb = row_bytes(&info, info.width);
        int bpp = bytes_per_pixel(&info);
        if (bpp < 1) bpp = 1;
        size_t need = (rb + 1) * (size_t)info.height;
        if ((size_t)raw_len < need) { rc = IMG_E_CORRUPT; goto done; }
        if (unfilter_all(raw, info.height, rb, bpp) != 0) { rc = IMG_E_CORRUPT; goto done; }
        {
            /* gather unfiltered rows into a contiguous buffer view */
            uint8_t *rows = malloc(rb * (size_t)info.height);
            uint32_t y;
            if (!rows) { rc = IMG_E_NOMEM; goto done; }
            for (y = 0; y < info.height; y++)
                memcpy(rows + (size_t)y * rb, raw + (size_t)y * (rb + 1) + 1, rb);
            blit_pass(out->px, out->w, out->h, &info, rows, info.width, info.height, -1);
            free(rows);
        }
    } else {
        /* Adam7: 7 passes, each with its own (possibly zero) dimensions. */
        size_t off = 0;
        int pass;
        for (pass = 0; pass < 7; pass++) {
            uint32_t pw, ph;
            int xoff = adam7_xoff[pass], yoff = adam7_yoff[pass];
            int xstep = adam7_xstep[pass], ystep = adam7_ystep[pass];
            if ((int)info.width <= xoff) pw = 0;
            else pw = (info.width - xoff + xstep - 1) / xstep;
            if ((int)info.height <= yoff) ph = 0;
            else ph = (info.height - yoff + ystep - 1) / ystep;
            if (pw == 0 || ph == 0) continue;
            {
                size_t rb = row_bytes(&info, pw);
                int bpp = bytes_per_pixel(&info);
                size_t need;
                uint8_t *rows;
                uint32_t y;
                if (bpp < 1) bpp = 1;
                need = (rb + 1) * (size_t)ph;
                if ((size_t)raw_len < off + need) { rc = IMG_E_CORRUPT; goto done; }
                if (unfilter_all(raw + off, ph, rb, bpp) != 0) { rc = IMG_E_CORRUPT; goto done; }
                rows = malloc(rb * (size_t)ph);
                if (!rows) { rc = IMG_E_NOMEM; goto done; }
                for (y = 0; y < ph; y++)
                    memcpy(rows + (size_t)y * rb, raw + off + (size_t)y * (rb + 1) + 1, rb);
                blit_pass(out->px, out->w, out->h, &info, rows, pw, ph, pass);
                free(rows);
                off += need;
            }
        }
    }

done:
    free(idat);
    free(raw);
    if (rc != 0 && out->px) {
        free(out->px);
        out->px = NULL;
    }
    return rc;
}
