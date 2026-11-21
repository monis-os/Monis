/* GIF decoding, format sniffing, and bitmap scaling for the Monis browser.
 * png_decode lives in png.c, jpeg_decode is implemented elsewhere; this file
 * ties them together via image_decode() and provides gif_decode(),
 * bitmap_scale() and bitmap_free().
 */
#include <image.h>
#include <stdint.h>
#include <stddef.h>
#include <stdlib.h>
#include <string.h>

/* ------------------------------------------------------------------ */
/* GIF                                                                  */
/* ------------------------------------------------------------------ */

#define GIF_MAX_CODE_BITS 12
#define GIF_MAX_CODES     (1 << GIF_MAX_CODE_BITS)

struct gif_color { uint8_t r, g, b; };

/* Reads GIF sub-blocks starting at *pp (a size byte) up to `end`, flattening
 * them into a malloc'd buffer. Stops at a zero-size block or at `end`.
 * Always leaves *pp at the first byte after the terminator (or at `end`
 * if the data was truncated). Returns 0 on success (even if truncated --
 * whatever was collected is kept) or IMG_E_NOMEM. */
static int gif_read_subblocks(const uint8_t **pp, const uint8_t *end,
                               uint8_t **out, size_t *out_len)
{
    const uint8_t *p = *pp;
    uint8_t *buf = NULL;
    size_t cap = 0, n = 0;

    for (;;) {
        uint8_t sz;
        if (p >= end) break;
        sz = *p++;
        if (sz == 0) break;
        if (p + sz > end) sz = (uint8_t)(end - p); /* truncated: take what's left */
        if (n + sz > cap) {
            size_t newcap = cap ? cap * 2 : 256;
            uint8_t *nb;
            while (newcap < n + sz) newcap *= 2;
            nb = realloc(buf, newcap);
            if (!nb) { free(buf); return IMG_E_NOMEM; }
            buf = nb;
            cap = newcap;
        }
        if (sz) memcpy(buf + n, p, sz);
        n += sz;
        p += sz;
        if (p >= end) break;
    }
    *pp = p;
    *out = buf;
    *out_len = n;
    return 0;
}

/* Decodes a GIF LZW index stream (flattened sub-block data) into `indices`,
 * an already-allocated buffer of exactly npixels bytes. Never reads past
 * `len`, never writes past npixels, never loops forever on bad data. */
static void gif_lzw_decode(const uint8_t *data, size_t len, int min_code_size,
                            uint8_t *indices, size_t npixels)
{
    /* prefix (previous code) and suffix (final byte) tables for codes
     * 0 .. GIF_MAX_CODES-1 */
    static uint16_t prefix[GIF_MAX_CODES];
    static uint8_t suffix[GIF_MAX_CODES];
    uint8_t stack[GIF_MAX_CODES];
    int stack_top = 0;

    int clear_code, end_code, next_code, code_size;
    int old_code = -1;
    uint8_t first_byte = 0;
    size_t out_pos = 0;

    size_t bit_pos = 0; /* bit offset into data */
    size_t total_bits = len * 8;

    int i;

    if (min_code_size < 2 || min_code_size > 8) return;
    clear_code = 1 << min_code_size;
    end_code = clear_code + 1;
    code_size = min_code_size + 1;
    next_code = end_code + 1;
    for (i = 0; i < clear_code; i++) { prefix[i] = 0xFFFF; suffix[i] = (uint8_t)i; }

    while (out_pos < npixels) {
        int code, cbits, bitn;
        uint32_t acc = 0;

        if (bit_pos + (size_t)code_size > total_bits) break; /* out of data */

        cbits = code_size;
        bitn = 0;
        while (bitn < cbits) {
            size_t byte_i = bit_pos / 8;
            int bit_i = (int)(bit_pos % 8);
            int bit = (data[byte_i] >> bit_i) & 1;
            acc |= (uint32_t)bit << bitn;
            bit_pos++;
            bitn++;
        }
        code = (int)acc;

        if (code == clear_code) {
            code_size = min_code_size + 1;
            next_code = end_code + 1;
            old_code = -1;
            continue;
        }
        if (code == end_code) {
            break;
        }
        if (code > next_code || code >= GIF_MAX_CODES) {
            break; /* corrupt stream: invalid code */
        }

        stack_top = 0;
        if (code == next_code) {
            /* code not yet in table: KwKwK case */
            if (old_code < 0) break;
            if (stack_top < GIF_MAX_CODES) stack[stack_top++] = first_byte;
            code = old_code;
        }
        while (code >= 0 && code < GIF_MAX_CODES) {
            if (stack_top >= GIF_MAX_CODES) break;
            stack[stack_top++] = suffix[code];
            if (prefix[code] == 0xFFFF) break;
            code = prefix[code];
        }
        first_byte = stack[stack_top - 1];

        while (stack_top > 0 && out_pos < npixels)
            indices[out_pos++] = stack[--stack_top];

        if (old_code >= 0 && next_code < GIF_MAX_CODES) {
            prefix[next_code] = (uint16_t)old_code;
            suffix[next_code] = first_byte;
            next_code++;
            if (next_code == (1 << code_size) && code_size < GIF_MAX_CODE_BITS)
                code_size++;
        }
        old_code = (int)acc;
    }
}

/* Interlace row order offsets/steps (GIF: 4 passes). */
static const int gif_il_start[4] = {0, 4, 2, 1};
static const int gif_il_step[4] = {8, 8, 4, 2};

int gif_decode(const uint8_t *data, size_t len, struct bitmap *out, size_t max_pixels)
{
    const uint8_t *p, *end;
    uint32_t screen_w, screen_h;
    uint8_t packed;
    int gct_flag, gct_size;
    struct gif_color gct[256];
    int have_gce = 0, gce_transparent_flag = 0, gce_transparent_idx = 0;
    int rc = 0;

    if (!data || !out) return IMG_E_FORMAT;
    memset(out, 0, sizeof(*out));

    if (len < 13 || (memcmp(data, "GIF87a", 6) != 0 && memcmp(data, "GIF89a", 6) != 0))
        return IMG_E_FORMAT;

    p = data + 6;
    end = data + len;

    screen_w = (uint32_t)(p[0] | (p[1] << 8));
    screen_h = (uint32_t)(p[2] | (p[3] << 8));
    packed = p[4];
    p += 7; /* width, height, packed, bg color index, aspect ratio */

    gct_flag = (packed >> 7) & 1;
    gct_size = gct_flag ? (2 << (packed & 0x7)) : 0;

    memset(gct, 0, sizeof(gct));
    if (gct_flag) {
        int i;
        if (p + gct_size * 3 > end) return IMG_E_CORRUPT;
        for (i = 0; i < gct_size; i++) {
            gct[i].r = p[i * 3 + 0];
            gct[i].g = p[i * 3 + 1];
            gct[i].b = p[i * 3 + 2];
        }
        p += gct_size * 3;
    }

    if (screen_w == 0 || screen_h == 0) return IMG_E_CORRUPT;
    if ((size_t)screen_w > max_pixels / screen_h) return IMG_E_TOOBIG;
    if ((size_t)screen_w * screen_h > max_pixels) return IMG_E_TOOBIG;

    /* Scan blocks until we find (and decode) the first image, or hit the
     * trailer / end of data. */
    while (p < end) {
        uint8_t intro = *p++;

        if (intro == 0x21) { /* extension */
            uint8_t label;
            if (p >= end) break;
            label = *p++;
            if (label == 0xF9) { /* graphic control extension */
                uint8_t blk_size;
                if (p >= end) break;
                blk_size = *p++;
                if (blk_size >= 4 && p + 4 <= end) {
                    uint8_t gce_packed = p[0];
                    gce_transparent_flag = gce_packed & 1;
                    gce_transparent_idx = p[3];
                    have_gce = 1;
                }
                if (p + blk_size <= end) p += blk_size; else { p = end; break; }
                /* consume any further sub-blocks (spec says none, but be safe) */
                {
                    uint8_t *junk = NULL; size_t junk_len = 0;
                    gif_read_subblocks(&p, end, &junk, &junk_len);
                    free(junk);
                }
            } else {
                /* comment / plain text / application extension: skip sub-blocks */
                uint8_t *junk = NULL; size_t junk_len = 0;
                if (label == 0x01 || label == 0xFF) {
                    /* plain text / application ext have an extra fixed block
                     * before the sub-block chain */
                    if (p < end) {
                        uint8_t sz = *p;
                        if (p + 1 + sz <= end) p += 1 + sz; else { p = end; break; }
                    }
                }
                gif_read_subblocks(&p, end, &junk, &junk_len);
                free(junk);
            }
        } else if (intro == 0x2C) { /* image descriptor: first frame */
            uint32_t img_left, img_top, img_w, img_h;
            uint8_t img_packed;
            int lct_flag, lct_size, interlace_flag;
            struct gif_color local_table[256];
            const struct gif_color *table;
            int table_size;
            uint8_t min_code_size;
            uint8_t *lzw_data = NULL;
            size_t lzw_len = 0;
            uint8_t *indices = NULL;

            if (p + 9 > end) { rc = IMG_E_CORRUPT; goto done; }
            img_left = (uint32_t)(p[0] | (p[1] << 8));
            img_top = (uint32_t)(p[2] | (p[3] << 8));
            img_w = (uint32_t)(p[4] | (p[5] << 8));
            img_h = (uint32_t)(p[6] | (p[7] << 8));
            img_packed = p[8];
            p += 9;

            lct_flag = (img_packed >> 7) & 1;
            interlace_flag = (img_packed >> 6) & 1;
            lct_size = lct_flag ? (2 << (img_packed & 0x7)) : 0;

            memset(local_table, 0, sizeof(local_table));
            if (lct_flag) {
                int i;
                if (p + lct_size * 3 > end) { rc = IMG_E_CORRUPT; goto done; }
                for (i = 0; i < lct_size; i++) {
                    local_table[i].r = p[i * 3 + 0];
                    local_table[i].g = p[i * 3 + 1];
                    local_table[i].b = p[i * 3 + 2];
                }
                p += lct_size * 3;
                table = local_table;
                table_size = lct_size;
            } else {
                table = gct;
                table_size = gct_size;
            }

            if (p >= end) { rc = IMG_E_CORRUPT; goto done; }
            min_code_size = *p++;

            if (gif_read_subblocks(&p, end, &lzw_data, &lzw_len) != 0) {
                rc = IMG_E_NOMEM; goto done;
            }

            if (img_w == 0 || img_h == 0) { free(lzw_data); rc = IMG_E_CORRUPT; goto done; }
            if ((size_t)img_w > (size_t)-1 / img_h) { free(lzw_data); rc = IMG_E_TOOBIG; goto done; }

            indices = malloc((size_t)img_w * img_h);
            if (!indices) { free(lzw_data); rc = IMG_E_NOMEM; goto done; }
            memset(indices, 0, (size_t)img_w * img_h);

            if (lzw_data && lzw_len > 0)
                gif_lzw_decode(lzw_data, lzw_len, min_code_size, indices,
                                (size_t)img_w * img_h);
            free(lzw_data);

            /* allocate transparent canvas at logical screen size */
            out->w = (int)screen_w;
            out->h = (int)screen_h;
            out->px = calloc((size_t)screen_w * screen_h, sizeof(uint32_t));
            if (!out->px) { free(indices); rc = IMG_E_NOMEM; goto done; }

            {
                /* row_of[yy] = which logical image row decoded row `yy`
                 * belongs to. Identity for non-interlaced images, Adam7-like
                 * 4-pass order for interlaced GIFs. */
                uint32_t *row_of = malloc(sizeof(uint32_t) * img_h);
                uint32_t yy;

                if (!row_of) { free(indices); rc = IMG_E_NOMEM; goto done; }
                if (interlace_flag) {
                    uint32_t pass, r, cnt = 0;
                    for (pass = 0; pass < 4; pass++)
                        for (r = (uint32_t)gif_il_start[pass]; r < img_h;
                             r += (uint32_t)gif_il_step[pass])
                            if (cnt < img_h) row_of[cnt++] = r;
                    while (cnt < img_h) { row_of[cnt] = cnt; cnt++; } /* safety */
                } else {
                    for (yy = 0; yy < img_h; yy++) row_of[yy] = yy;
                }

                for (yy = 0; yy < img_h; yy++) {
                    uint32_t dy = img_top + row_of[yy];
                    uint32_t sx;
                    if (dy >= screen_h) continue;
                    for (sx = 0; sx < img_w; sx++) {
                        uint32_t dx = img_left + sx;
                        uint8_t idx;
                        uint32_t px;
                        if (dx >= screen_w) continue;
                        idx = indices[(size_t)yy * img_w + sx];
                        if (have_gce && gce_transparent_flag && idx == gce_transparent_idx)
                            continue; /* leave transparent */
                        if (idx >= table_size) continue;
                        px = 0xFF000000u | ((uint32_t)table[idx].r << 16) |
                             ((uint32_t)table[idx].g << 8) | table[idx].b;
                        out->px[(size_t)dy * screen_w + dx] = px;
                    }
                }
                free(row_of);
            }

            free(indices);
            goto done; /* first frame only */
        } else if (intro == 0x3B) { /* trailer */
            break;
        } else {
            break; /* unknown block: stop */
        }
    }

    /* No image found: still valid GIF, just nothing to show. Return a
     * transparent canvas at logical screen size. */
    out->w = (int)screen_w;
    out->h = (int)screen_h;
    out->px = calloc((size_t)screen_w * screen_h, sizeof(uint32_t));
    if (!out->px) rc = IMG_E_NOMEM;

done:
    if (rc != 0 && out->px) {
        free(out->px);
        out->px = NULL;
    }
    return rc;
}

/* ------------------------------------------------------------------ */
/* format sniffing                                                     */
/* ------------------------------------------------------------------ */

/* Uncompressed 24-bit / 32-bit Windows BMP decoder (handles both bottom-up and top-down). */
static int bmp_decode(const uint8_t *data, size_t len, struct bitmap *out, size_t max_pixels)
{
    if (len < 54 || data[0] != 'B' || data[1] != 'M')
        return IMG_E_FORMAT;
    uint32_t pix_off = (uint32_t)data[10] | ((uint32_t)data[11] << 8) |
                       ((uint32_t)data[12] << 16) | ((uint32_t)data[13] << 24);
    int32_t w = (int32_t)((uint32_t)data[18] | ((uint32_t)data[19] << 8) |
                          ((uint32_t)data[20] << 16) | ((uint32_t)data[21] << 24));
    int32_t h_raw = (int32_t)((uint32_t)data[22] | ((uint32_t)data[23] << 8) |
                              ((uint32_t)data[24] << 16) | ((uint32_t)data[25] << 24));
    uint16_t bpp = (uint16_t)data[28] | ((uint16_t)data[29] << 8);
    uint32_t comp = (uint32_t)data[30] | ((uint32_t)data[31] << 8) |
                    ((uint32_t)data[32] << 16) | ((uint32_t)data[33] << 24);
    int top_down = h_raw < 0;
    int32_t h = top_down ? -h_raw : h_raw;
    if (w <= 0 || h <= 0 || (bpp != 24 && bpp != 32) || comp != 0)
        return IMG_E_FORMAT;
    size_t npix = (size_t)w * (size_t)h;
    if (max_pixels && npix > max_pixels)
        return IMG_E_TOOBIG;
    size_t row_bytes = bpp == 24 ? (((size_t)w * 3u + 3u) & ~3u) : ((size_t)w * 4u);
    if ((size_t)pix_off + row_bytes * (size_t)h > len)
        return IMG_E_FORMAT;
    uint32_t *px = malloc(npix * sizeof(uint32_t));
    if (!px)
        return IMG_E_NOMEM;
    for (int32_t y = 0; y < h; y++) {
        const uint8_t *src = data + pix_off + (size_t)(top_down ? y : (h - 1 - y)) * row_bytes;
        uint32_t *dst = px + (size_t)y * (size_t)w;
        if (bpp == 24) {
            for (int32_t x = 0; x < w; x++) {
                uint32_t b = src[x * 3 + 0];
                uint32_t g = src[x * 3 + 1];
                uint32_t r = src[x * 3 + 2];
                dst[x] = 0xFF000000u | (r << 16) | (g << 8) | b;
            }
        } else {
            for (int32_t x = 0; x < w; x++) {
                uint32_t b = src[x * 4 + 0];
                uint32_t g = src[x * 4 + 1];
                uint32_t r = src[x * 4 + 2];
                uint32_t a = src[x * 4 + 3];
                dst[x] = ((a ? a : 0xFFu) << 24) | (r << 16) | (g << 8) | b;
            }
        }
    }
    out->w = w;
    out->h = h;
    out->px = px;
    return 0;
}

int image_decode(const uint8_t *data, size_t len, struct bitmap *out, size_t max_pixels)
{
    if (!data || !out) return IMG_E_FORMAT;

    if (len >= 8 && data[0] == 0x89 && data[1] == 'P' && data[2] == 'N' && data[3] == 'G')
        return png_decode(data, len, out, max_pixels);

    if (len >= 3 && data[0] == 0xFF && data[1] == 0xD8 && data[2] == 0xFF)
        return jpeg_decode(data, len, out, max_pixels);

    if (len >= 4 && data[0] == 'G' && data[1] == 'I' && data[2] == 'F' && data[3] == '8')
        return gif_decode(data, len, out, max_pixels);

    if (len >= 54 && data[0] == 'B' && data[1] == 'M')
        return bmp_decode(data, len, out, max_pixels);

    return IMG_E_FORMAT;
}

/* ------------------------------------------------------------------ */
/* bitmap scaling                                                      */
/* ------------------------------------------------------------------ */

/* Premultiplied-alpha pixel in fixed precision, used as the common
 * intermediate representation for both resize passes. */
struct pmpixel { uint16_t r, g, b, a; };

/* Fast approximate division by 255 (exact for all v in [0, 255*255]):
 * avoids a hardware divide in the hot premultiply loop. */
static uint32_t div255(uint32_t v)
{
    v += 128;
    return (v + (v >> 8)) >> 8;
}

static void argb_to_pm(uint32_t px, struct pmpixel *o)
{
    uint32_t a = (px >> 24) & 0xFF;
    uint32_t r = (px >> 16) & 0xFF;
    uint32_t g = (px >> 8) & 0xFF;
    uint32_t b = px & 0xFF;
    o->a = (uint16_t)a;
    if (a == 255) {
        o->r = (uint16_t)r; o->g = (uint16_t)g; o->b = (uint16_t)b;
    } else {
        o->r = (uint16_t)div255(r * a);
        o->g = (uint16_t)div255(g * a);
        o->b = (uint16_t)div255(b * a);
    }
}

static uint32_t pm_to_argb(const struct pmpixel *p)
{
    uint32_t a = p->a, r, g, b;
    if (a == 0) return 0;
    if (a == 255) {
        r = p->r; g = p->g; b = p->b;
    } else {
        r = (uint32_t)p->r * 255 / a;
        g = (uint32_t)p->g * 255 / a;
        b = (uint32_t)p->b * 255 / a;
    }
    if (r > 255) r = 255;
    if (g > 255) g = 255;
    if (b > 255) b = 255;
    return (a << 24) | (r << 16) | (g << 8) | b;
}

/* Resamples one axis of `src_n` premultiplied samples (stride `src_stride`)
 * into `dst_n` samples (stride `dst_stride`), using a box filter when
 * shrinking and bilinear when enlarging (or a direct copy when equal).
 * `count` is how many independent lines to process (rows or columns),
 * each of length src_n -> dst_n. src/dst are addressed as
 * line[i * line_stride + pos * elem_stride]. Fixed-point only.
 * Used for the horizontal pass, where a "line" is a contiguous row: both
 * the scan over source taps and the scan over lines are unit-stride. */
/* Per-destination-index resampling parameters, precomputed once and reused
 * across every line so the inner loops walk memory sequentially (line-major)
 * instead of re-deriving indices with a huge stride for every element. */
struct resample_tap { uint32_t s0, s1; };      /* box filter: [s0, s1) source range */
struct bilinear_tap { uint32_t x0, x1, frac; }; /* bilinear: two source taps + weight */

/* Horizontal pass: reads straight-alpha 0xAARRGGBB rows directly (sw wide,
 * `rows` of them, row-major) and premultiplies on the fly as each sample is
 * consumed, producing `dst_w`-wide premultiplied rows. This avoids a whole
 * extra read+write pass over the (potentially huge) source image that a
 * separate premultiply step would cost. */
static int resample_horizontal(const uint32_t *src, struct pmpixel *dst,
                                int sw, int dst_w, int rows)
{
    int i, c;
    if (sw <= 0 || dst_w <= 0) return 0;

    if (dst_w <= sw) {
        /* box filter (area average), premultiplied */
        uint32_t ratio = (uint32_t)(((uint64_t)sw << 16) / (uint32_t)dst_w);
        struct resample_tap *taps = malloc(sizeof(struct resample_tap) * (size_t)dst_w);
        if (!taps) return IMG_E_NOMEM;
        for (i = 0; i < dst_w; i++) {
            uint32_t s0 = ((uint32_t)i * ratio) >> 16;
            uint32_t s1 = (((uint32_t)i + 1) * ratio) >> 16;
            if (s1 <= s0) s1 = s0 + 1;
            if (s1 > (uint32_t)sw) s1 = (uint32_t)sw;
            if (s0 >= s1) s0 = s1 - 1;
            taps[i].s0 = s0;
            taps[i].s1 = s1;
        }
        for (c = 0; c < rows; c++) {
            const uint32_t *srow = src + (size_t)c * sw;
            struct pmpixel *drow = dst + (size_t)c * dst_w;
            for (i = 0; i < dst_w; i++) {
                uint32_t s0 = taps[i].s0, s1 = taps[i].s1, s;
                uint32_t sr = 0, sg = 0, sb = 0, sa = 0, n = s1 - s0;
                /* Inlined premultiply-and-accumulate: avoids a struct-return
                 * call per sample in this hot loop (this pass alone visits
                 * every source pixel once). */
                for (s = s0; s < s1; s++) {
                    uint32_t px = srow[s];
                    uint32_t a = (px >> 24) & 0xFF;
                    uint32_t r = (px >> 16) & 0xFF;
                    uint32_t g = (px >> 8) & 0xFF;
                    uint32_t b = px & 0xFF;
                    sa += a;
                    if (a == 255) {
                        sr += r; sg += g; sb += b;
                    } else {
                        sr += div255(r * a);
                        sg += div255(g * a);
                        sb += div255(b * a);
                    }
                }
                if (n == 0) n = 1;
                drow[i].r = (uint16_t)(sr / n);
                drow[i].g = (uint16_t)(sg / n);
                drow[i].b = (uint16_t)(sb / n);
                drow[i].a = (uint16_t)(sa / n);
            }
        }
        free(taps);
    } else {
        /* bilinear enlarge */
        uint32_t ratio = dst_w > 1 ?
            (uint32_t)(((uint64_t)(sw - 1) << 16) / (uint32_t)(dst_w - 1)) : 0;
        struct bilinear_tap *taps = malloc(sizeof(struct bilinear_tap) * (size_t)dst_w);
        if (!taps) return IMG_E_NOMEM;
        for (i = 0; i < dst_w; i++) {
            uint32_t sx = (uint32_t)i * ratio;
            uint32_t x0 = sx >> 16;
            uint32_t x1 = x0 + 1;
            if (x1 >= (uint32_t)sw) x1 = (uint32_t)sw - 1;
            taps[i].x0 = x0;
            taps[i].x1 = x1;
            taps[i].frac = sx & 0xFFFF;
        }
        for (c = 0; c < rows; c++) {
            const uint32_t *srow = src + (size_t)c * sw;
            struct pmpixel *drow = dst + (size_t)c * dst_w;
            for (i = 0; i < dst_w; i++) {
                uint32_t x0 = taps[i].x0, x1 = taps[i].x1, frac = taps[i].frac;
                struct pmpixel p0, p1;
                argb_to_pm(srow[x0], &p0);
                argb_to_pm(srow[x1], &p1);
                drow[i].r = (uint16_t)(((uint32_t)p0.r * (65536 - frac) + (uint32_t)p1.r * frac) >> 16);
                drow[i].g = (uint16_t)(((uint32_t)p0.g * (65536 - frac) + (uint32_t)p1.g * frac) >> 16);
                drow[i].b = (uint16_t)(((uint32_t)p0.b * (65536 - frac) + (uint32_t)p1.b * frac) >> 16);
                drow[i].a = (uint16_t)(((uint32_t)p0.a * (65536 - frac) + (uint32_t)p1.a * frac) >> 16);
            }
        }
        free(taps);
    }
    return 0;
}

/* Resizes vertically on row-major `w`-wide data (src_h rows -> dst_h rows).
 * This walks whole source rows at a time (each fully contiguous) into a
 * per-column accumulator, so both the source scan and
 * the row output are sequential -- no large-stride element access, which
 * matters a lot for cache behavior on large images. */
static int resample_vertical(const struct pmpixel *src, struct pmpixel *dst,
                              int w, int src_h, int dst_h)
{
    int i;
    if (w <= 0 || src_h <= 0 || dst_h <= 0) return 0;

    if (dst_h <= src_h) {
        uint32_t ratio = (uint32_t)(((uint64_t)src_h << 16) / (uint32_t)dst_h);
        uint32_t *acc = malloc(sizeof(uint32_t) * 4 * (size_t)w); /* r,g,b,a per column */
        if (!acc) return IMG_E_NOMEM;
        for (i = 0; i < dst_h; i++) {
            uint32_t s0 = ((uint32_t)i * ratio) >> 16;
            uint32_t s1 = (((uint32_t)i + 1) * ratio) >> 16;
            uint32_t s, n, c;
            struct pmpixel *drow = dst + (size_t)i * w;
            if (s1 <= s0) s1 = s0 + 1;
            if (s1 > (uint32_t)src_h) s1 = (uint32_t)src_h;
            if (s0 >= s1) s0 = s1 - 1;
            n = s1 - s0;
            memset(acc, 0, sizeof(uint32_t) * 4 * (size_t)w);
            for (s = s0; s < s1; s++) {
                const struct pmpixel *srow = src + (size_t)s * w;
                for (c = 0; c < (uint32_t)w; c++) {
                    acc[c * 4 + 0] += srow[c].r;
                    acc[c * 4 + 1] += srow[c].g;
                    acc[c * 4 + 2] += srow[c].b;
                    acc[c * 4 + 3] += srow[c].a;
                }
            }
            if (n == 0) n = 1;
            for (c = 0; c < (uint32_t)w; c++) {
                drow[c].r = (uint16_t)(acc[c * 4 + 0] / n);
                drow[c].g = (uint16_t)(acc[c * 4 + 1] / n);
                drow[c].b = (uint16_t)(acc[c * 4 + 2] / n);
                drow[c].a = (uint16_t)(acc[c * 4 + 3] / n);
            }
        }
        free(acc);
    } else {
        uint32_t ratio = dst_h > 1 ?
            (uint32_t)(((uint64_t)(src_h - 1) << 16) / (uint32_t)(dst_h - 1)) : 0;
        for (i = 0; i < dst_h; i++) {
            uint32_t sy = (uint32_t)i * ratio;
            uint32_t y0 = sy >> 16;
            uint32_t frac = sy & 0xFFFF;
            uint32_t y1 = y0 + 1, c;
            const struct pmpixel *r0, *r1;
            struct pmpixel *drow = dst + (size_t)i * w;
            if (y1 >= (uint32_t)src_h) y1 = (uint32_t)src_h - 1;
            r0 = src + (size_t)y0 * w;
            r1 = src + (size_t)y1 * w;
            for (c = 0; c < (uint32_t)w; c++) {
                drow[c].r = (uint16_t)(((uint32_t)r0[c].r * (65536 - frac) + (uint32_t)r1[c].r * frac) >> 16);
                drow[c].g = (uint16_t)(((uint32_t)r0[c].g * (65536 - frac) + (uint32_t)r1[c].g * frac) >> 16);
                drow[c].b = (uint16_t)(((uint32_t)r0[c].b * (65536 - frac) + (uint32_t)r1[c].b * frac) >> 16);
                drow[c].a = (uint16_t)(((uint32_t)r0[c].a * (65536 - frac) + (uint32_t)r1[c].a * frac) >> 16);
            }
        }
    }
    return 0;
}

int bitmap_scale(const struct bitmap *src, struct bitmap *dst, int w, int h)
{
    struct pmpixel *mid = NULL, *dp = NULL;
    int sw, sh;
    size_t i, n;

    if (!src || !dst || w <= 0 || h <= 0 || src->w <= 0 || src->h <= 0 || !src->px)
        return IMG_E_NOMEM;

    sw = src->w;
    sh = src->h;

    /* pass 1: horizontal resize, sw x sh -> w x sh (premultiplies on the fly) */
    mid = malloc((size_t)w * sh * sizeof(struct pmpixel));
    if (!mid) return IMG_E_NOMEM;
    {
        int rc = resample_horizontal(src->px, mid, sw, w, sh);
        if (rc != 0) { free(mid); return rc; }
    }

    /* pass 2: vertical resize, w x sh -> w x h. */
    dp = malloc((size_t)w * h * sizeof(struct pmpixel));
    if (!dp) { free(mid); return IMG_E_NOMEM; }
    {
        int rc = resample_vertical(mid, dp, w, sh, h);
        free(mid);
        if (rc != 0) { free(dp); return rc; }
    }

    dst->px = malloc((size_t)w * h * sizeof(uint32_t));
    if (!dst->px) { free(dp); return IMG_E_NOMEM; }
    dst->w = w;
    dst->h = h;
    n = (size_t)w * h;
    for (i = 0; i < n; i++)
        dst->px[i] = pm_to_argb(&dp[i]);
    free(dp);
    return 0;
}

void bitmap_free(struct bitmap *b)
{
    if (!b) return;
    free(b->px);
    b->px = NULL;
    b->w = b->h = 0;
}
