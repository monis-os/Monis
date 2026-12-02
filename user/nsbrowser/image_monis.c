/* PNG and JPEG images for NetSurf on Monis, decoded by Monis's own libc decoders (png.c, jpeg.c)
 * instead of libpng/libjpeg. Structured like NetSurf's content/handlers/image/jpeg.c: data_complete
 * only reads the size from the file header; the pixels are decoded on demand through the image
 * cache, which may also throw them away again under memory pressure. */
#include <stdbool.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>

#include "utils/utils.h"
#include "utils/messages.h"
#include "netsurf/bitmap.h"
#include "content/llcache.h"
#include "content/content.h"
#include "content/content_protected.h"
#include "content/content_factory.h"
#include "desktop/gui_internal.h"
#include "image/image_cache.h"

/* Monis's <image.h> has its own struct bitmap; keep it apart from NetSurf's */
#define bitmap monis_bitmap
#include <image.h>
#undef bitmap

#include "image_monis.h"

#define MAX_PIXELS (16u << 20)             /* 16 megapixels, 64 MiB decoded */

/* ---- sizes from the file headers, without decoding ---- */

static uint32_t be32(const uint8_t *p)
{
    return (uint32_t)p[0] << 24 | (uint32_t)p[1] << 16 | (uint32_t)p[2] << 8 | p[3];
}

static bool png_size(const uint8_t *d, size_t n, int *w, int *h)
{
    static const uint8_t sig[8] = { 0x89, 'P', 'N', 'G', '\r', '\n', 0x1a, '\n' };
    if (n < 24 || memcmp(d, sig, 8) || memcmp(d + 12, "IHDR", 4))
        return false;
    *w = (int)be32(d + 16);
    *h = (int)be32(d + 20);
    return *w > 0 && *h > 0;
}

static bool jpeg_size(const uint8_t *d, size_t n, int *w, int *h)
{
    if (n < 4 || d[0] != 0xFF || d[1] != 0xD8)
        return false;
    size_t i = 2;
    while (i + 4 <= n) {
        if (d[i] != 0xFF) {
            i++;
            continue;
        }
        uint8_t m = d[i + 1];
        if (m == 0xFF) {
            i++;
            continue;
        }
        if (m == 0xD8 || m == 0x01 || (m >= 0xD0 && m <= 0xD7)) {
            i += 2;
            continue;
        }
        size_t len = (size_t)d[i + 2] << 8 | d[i + 3];
        /* SOF0..SOF15 except DHT (C4), JPG (C8) and DAC (CC) */
        if (m >= 0xC0 && m <= 0xCF && m != 0xC4 && m != 0xC8 && m != 0xCC) {
            if (i + 9 > n)
                return false;
            *h = d[i + 5] << 8 | d[i + 6];
            *w = d[i + 7] << 8 | d[i + 8];
            return *w > 0 && *h > 0;
        }
        if (m == 0xD9 || m == 0xDA)
            return false;
        i += 2 + len;
    }
    return false;
}

/* ---- content handler ---- */

static nserror mimg_create(const content_handler *handler, lwc_string *imime_type,
                           const struct http_parameter *params, llcache_handle *llcache,
                           const char *fallback_charset, bool quirks, struct content **c)
{
    struct content *img = calloc(1, sizeof(struct content));
    if (!img)
        return NSERROR_NOMEM;
    nserror error = content__init(img, handler, imime_type, params, llcache, fallback_charset, quirks);
    if (error != NSERROR_OK) {
        free(img);
        return error;
    }
    *c = img;
    return NSERROR_OK;
}

/* image cache callback: decode the whole image into a NetSurf bitmap (RGBA bytes) */
static struct bitmap *mimg_cache_convert(struct content *c)
{
    size_t size;
    const uint8_t *data = content__get_source_data(c, &size);
    if (!data || !size)
        return NULL;
    struct monis_bitmap m = { 0, 0, NULL };
    if (image_decode(data, size, &m, MAX_PIXELS) < 0)
        return NULL;
    struct bitmap *b = guit->bitmap->create(m.w, m.h, BITMAP_NONE);
    if (!b) {
        bitmap_free(&m);
        return NULL;
    }
    uint8_t *px = guit->bitmap->get_buffer(b);
    size_t stride = guit->bitmap->get_rowstride(b);
    bool opaque = true;
    for (int y = 0; y < m.h; y++) {
        const uint32_t *src = m.px + (size_t)y * (size_t)m.w;
        uint8_t *dst = px + (size_t)y * stride;
        for (int x = 0; x < m.w; x++) {
            uint32_t v = src[x];                 /* 0xAARRGGBB */
            dst[0] = (uint8_t)(v >> 16);
            dst[1] = (uint8_t)(v >> 8);
            dst[2] = (uint8_t)v;
            dst[3] = (uint8_t)(v >> 24);
            opaque &= dst[3] == 0xFF;
            dst += 4;
        }
    }
    bitmap_free(&m);
    guit->bitmap->set_opaque(b, opaque);
    guit->bitmap->modified(b);
    return b;
}

static bool mimg_convert(struct content *c)
{
    size_t size;
    const uint8_t *data = content__get_source_data(c, &size);
    int w = 0, h = 0;
    bool png = data && png_size(data, size, &w, &h);
    if (!png && !(data && jpeg_size(data, size, &w, &h))) {
        union content_msg_data msg_data;
        msg_data.errordata.errorcode = NSERROR_UNKNOWN;
        msg_data.errordata.errormsg = messages_get("ImageUnknown");   /* falls back to the key if missing */
        content_broadcast(c, CONTENT_MSG_ERROR, &msg_data);
        return false;
    }
    if ((uint64_t)w * (uint64_t)h > MAX_PIXELS) {
        union content_msg_data msg_data;
        msg_data.errordata.errorcode = NSERROR_UNKNOWN;
        msg_data.errordata.errormsg = "Image too large";
        content_broadcast(c, CONTENT_MSG_ERROR, &msg_data);
        return false;
    }
    c->width = w;
    c->height = h;
    c->size = (size_t)w * (size_t)h * 4;
    image_cache_add(c, NULL, mimg_cache_convert);

    char *title = messages_get_buff(png ? "PNGTitle" : "JPEGTitle",
                                    nsurl_access_leaf(llcache_handle_get_url(c->llcache)), w, h);
    if (title) {
        content__set_title(c, title);
        free(title);
    }
    content_set_ready(c);
    content_set_done(c);
    content_set_status(c, "");
    return true;
}

static nserror mimg_clone(const struct content *old, struct content **newc)
{
    struct content *img = calloc(1, sizeof(struct content));
    if (!img)
        return NSERROR_NOMEM;
    nserror error = content__clone(old, img);
    if (error != NSERROR_OK) {
        content_destroy(img);
        return error;
    }
    if ((old->status == CONTENT_STATUS_READY || old->status == CONTENT_STATUS_DONE) &&
        !mimg_convert(img)) {
        content_destroy(img);
        return NSERROR_CLONE_FAILED;
    }
    *newc = img;
    return NSERROR_OK;
}

static const content_handler monis_image_content_handler = {
    .create = mimg_create,
    .data_complete = mimg_convert,
    .destroy = image_cache_destroy,
    .redraw = image_cache_redraw,
    .clone = mimg_clone,
    .get_internal = image_cache_get_internal,
    .type = image_cache_content_type,
    .no_share = false,
};

static const char *monis_png_types[] = { "image/png", "image/x-png" };
static const char *monis_jpeg_types[] = { "image/jpeg", "image/jpg", "image/pjpeg" };

CONTENT_FACTORY_REGISTER_TYPES(monis_png, monis_png_types, monis_image_content_handler);
CONTENT_FACTORY_REGISTER_TYPES(monis_jpeg, monis_jpeg_types, monis_image_content_handler);

nserror monis_image_init(void)
{
    nserror err = monis_png_init();
    return err == NSERROR_OK ? monis_jpeg_init() : err;
}
