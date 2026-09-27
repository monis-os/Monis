/* Image decoding for the browser: PNG, JPEG and GIF into 32-bit pixels,
 * plus the DEFLATE decompressor that PNG and gzip-compressed pages need. */
#ifndef _IMAGE_H
#define _IMAGE_H

#include <stddef.h>
#include <stdint.h>

/* ---- DEFLATE (RFC 1951) with zlib (RFC 1950) or gzip (RFC 1952) framing ---- */
#define INFLATE_RAW  0
#define INFLATE_ZLIB 1
#define INFLATE_GZIP 2

#define IMG_E_FORMAT   -4000   /* not this format / unsupported variant */
#define IMG_E_CORRUPT  -4001   /* damaged or truncated data */
#define IMG_E_TOOBIG   -4002   /* larger than the caller's limit */
#define IMG_E_NOMEM    -4003

/* Decompresses src into a malloc'd buffer (*out, NUL-terminated for convenience,
 * the terminator is not counted). Returns the decompressed length or a negative
 * IMG_E_* error; output larger than max_out fails with IMG_E_TOOBIG. For gzip,
 * the CRC and length trailer are checked; for zlib, the Adler-32. */
long inflate_mem(const uint8_t *src, size_t len, uint8_t **out, size_t max_out, int format);

/* ---- images ---- */
struct bitmap {
    int w, h;
    uint32_t *px;            /* w * h pixels, 0xAARRGGBB (straight alpha), malloc'd */
};

/* Each returns 0 or a negative IMG_E_* error. max_pixels bounds w * h. */
int png_decode(const uint8_t *data, size_t len, struct bitmap *out, size_t max_pixels);
int jpeg_decode(const uint8_t *data, size_t len, struct bitmap *out, size_t max_pixels);
int gif_decode(const uint8_t *data, size_t len, struct bitmap *out, size_t max_pixels);   /* first frame */
/* Picks the decoder from the file's signature. */
int image_decode(const uint8_t *data, size_t len, struct bitmap *out, size_t max_pixels);
/* Resizes src into a new bitmap of w x h (area averaging when shrinking,
 * bilinear when enlarging). 0 or IMG_E_NOMEM. */
int bitmap_scale(const struct bitmap *src, struct bitmap *dst, int w, int h);
void bitmap_free(struct bitmap *b);

#endif
