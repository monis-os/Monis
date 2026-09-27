#include <stdbool.h>
#include "utils/errors.h"
/* gui_bitmap_table: NetSurf image content (GIF/BMP/etc decoders) is decoded
 * into these buffers. Per include/netsurf/bitmap.h, the buffer NetSurf
 * writes into is 32bpp with bytes in the order R, G, B, A (NOT the same
 * layout as Monis's own struct image, which is a little-endian uint32_t
 *0xAARRGGBB -- byte order B, G, R, A). plot.c's bitmap plotter does the
 * conversion pixel-by-pixel when blitting one of these onto the window
 * surface; nothing else in this frontend re-packs the buffer. */
#include <stdlib.h>
#include <string.h>
#include "netsurf/bitmap.h"

struct ns_bitmap {
    int w, h;
    unsigned char *rgba;   /* w*h*4 bytes, row-major, stride = w*4 */
    bool opaque;
};

static void *bmp_create(int width, int height, enum gui_bitmap_flags flags)
{
    if (width <= 0 || height <= 0)
        return NULL;
    struct ns_bitmap *b = calloc(1, sizeof(*b));
    if (!b)
        return NULL;
    b->w = width;
    b->h = height;
    b->rgba = calloc((size_t)width * height, 4);
    if (!b->rgba) {
        free(b);
        return NULL;
    }
    b->opaque = (flags & BITMAP_OPAQUE) != 0;
    if (flags & BITMAP_CLEAR) {
        /* already zeroed by calloc */
    }
    return b;
}

static void bmp_destroy(void *bitmap)
{
    struct ns_bitmap *b = bitmap;
    if (!b)
        return;
    free(b->rgba);
    free(b);
}

static void bmp_set_opaque(void *bitmap, bool opaque)
{
    ((struct ns_bitmap *)bitmap)->opaque = opaque;
}

static bool bmp_get_opaque(void *bitmap)
{
    return ((struct ns_bitmap *)bitmap)->opaque;
}

static unsigned char *bmp_get_buffer(void *bitmap)
{
    return ((struct ns_bitmap *)bitmap)->rgba;
}

static size_t bmp_get_rowstride(void *bitmap)
{
    return (size_t)((struct ns_bitmap *)bitmap)->w * 4;
}

static int bmp_get_width(void *bitmap)
{
    return ((struct ns_bitmap *)bitmap)->w;
}

static int bmp_get_height(void *bitmap)
{
    return ((struct ns_bitmap *)bitmap)->h;
}

static void bmp_modified(void *bitmap)
{
    (void)bitmap;
}

static nserror bmp_render(struct bitmap *bitmap, struct hlcache_handle *content)
{
    (void)bitmap; (void)content;
    return NSERROR_OK;
}

/* Must be called once at startup so the core knows this frontend's
 * plotter/framebuffer buffers are packed R,G,B,A per byte (see the file
 * comment above) with straight (non-premultiplied) alpha, matching what
 * image_monis.c writes and plot.c's bitmap plotter reads. */
void ns_bitmap_init_format(void)
{
    static const bitmap_fmt_t fmt = { BITMAP_LAYOUT_R8G8B8A8, false };
    bitmap_set_format(&fmt);
}

struct gui_bitmap_table ns_bitmap_table = {
    .create = bmp_create,
    .destroy = bmp_destroy,
    .set_opaque = bmp_set_opaque,
    .get_opaque = bmp_get_opaque,
    .get_buffer = bmp_get_buffer,
    .get_rowstride = bmp_get_rowstride,
    .get_width = bmp_get_width,
    .get_height = bmp_get_height,
    .modified = bmp_modified,
    .render = bmp_render,
};
