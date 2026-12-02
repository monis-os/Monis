/* libgui: scalable TrueType text on top of vendored stb_truetype (see
 * third_party/stb/stb_truetype.h and third_party/fonts/dejavu/).
 *
 * A `struct ttf_face` is a TTF file read into memory once and cached by
 * path (repeated ttf_open() calls for the same path return the same
 * face). A `struct ttf_font` is that face rasterized at one pixel size,
 * cached per face+px. Rendered glyph bitmaps are cached per font (a
 * direct array for code points < 0x250 plus a small hash table for the
 * rest); the whole-process cache is bounded (see ttf.c) and evicts whole
 * font sizes, least recently used first, when it grows too large.
 *
 * A code point with no glyph in a font's face falls back to DejaVuSans
 * at the same pixel size, then to '?'.
 */
#ifndef _TTF_H
#define _TTF_H

#include <stdint.h>
#include <stddef.h>

struct ttf_face;

struct ttf_font {
    struct ttf_face *face;
    int px;
    int ascent, descent, line_h;   /* px, ascent/line_h positive, descent <= 0 */
    float scale;
    uint64_t last_used;
    size_t bytes;                  /* cache memory currently owned by this font */
    void *direct;                  /* struct glyph_bitmap *[TTF_DIRECT_MAX], internal */
    void *hash;                    /* struct glyph_entry *[TTF_HASH_BUCKETS], internal */
    struct ttf_font *next_size;    /* next cached size for the same face */
};

/* Opens (or returns the cached face for) the TTF file at `path`. NULL on
 * I/O or parse failure. The face and its file data live for the life of
 * the process. */
struct ttf_face *ttf_open(const char *path);

/* Rasterization parameters for `face` at `px` pixels tall, cached per
 * face+px. NULL only if `face` is NULL. */
struct ttf_font *ttf_size(struct ttf_face *face, int px);

/* Width in px of utf8[0..len), including kerning. */
int ttf_width(struct ttf_font *font, const char *utf8, size_t len);

/* Byte offset of the last whole character of utf8[0..len) whose
 * cumulative width is <= max_w; *used_w is that width. Always returns a
 * valid UTF-8 char boundary; 0 if even the first character doesn't fit. */
size_t ttf_fit(struct ttf_font *font, const char *utf8, size_t len, int max_w, int *used_w);

/* Draws utf8[0..len) with its left edge at `x` and baseline at
 * `baseline_y`, blending anti-aliased glyph coverage onto `px`
 * (0x00RRGGBB pixels, `stride_px` pixels per row), clipped to
 * [clip_x0,clip_x1) x [clip_y0,clip_y1). */
void ttf_draw(struct ttf_font *font, uint32_t *px, int stride_px,
              int clip_x0, int clip_y0, int clip_x1, int clip_y1,
              int x, int baseline_y, const char *utf8, size_t len, uint32_t rgb);

#endif
