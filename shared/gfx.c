/* Drawing on 32-bit 0x00RRGGBB surfaces: shapes, anti-aliased rounded
 * rectangles, circles and lines, soft shadows, images with alpha and
 * anti-aliased text. Integer math only, shared by the kernel and programs. */
#include <monis/gfx.h>
#ifdef MONIS_KERNEL
#include "lib.h"
#else
#include <string.h>
#endif

#define GMIN(a, b) ((a) < (b) ? (a) : (b))
#define GMAX(a, b) ((a) > (b) ? (a) : (b))

/* ---- rectangles and colors ---- */

struct rect rect_intersect(struct rect a, struct rect b)
{
    int x0 = GMAX(a.x, b.x), y0 = GMAX(a.y, b.y);
    int x1 = GMIN(a.x + a.w, b.x + b.w), y1 = GMIN(a.y + a.h, b.y + b.h);
    if (x1 <= x0 || y1 <= y0)
        return (struct rect){ 0, 0, 0, 0 };
    return (struct rect){ x0, y0, x1 - x0, y1 - y0 };
}

struct rect rect_union(struct rect a, struct rect b)
{
    if (rect_empty(a))
        return b;
    if (rect_empty(b))
        return a;
    int x0 = GMIN(a.x, b.x), y0 = GMIN(a.y, b.y);
    int x1 = GMAX(a.x + a.w, b.x + b.w), y1 = GMAX(a.y + a.h, b.y + b.h);
    return (struct rect){ x0, y0, x1 - x0, y1 - y0 };
}

struct rect rect_inset(struct rect r, int d)
{
    return (struct rect){ r.x + d, r.y + d, r.w - 2 * d, r.h - 2 * d };
}

bool rect_empty(struct rect r)
{
    return r.w <= 0 || r.h <= 0;
}

bool rect_contains(struct rect r, int x, int y)
{
    return x >= r.x && y >= r.y && x < r.x + r.w && y < r.y + r.h;
}

uint32_t rgb_mix(uint32_t a, uint32_t b, int t)
{
    if (t <= 0)
        return a;
    if (t >= 255)
        return b;
    int ar = (a >> 16) & 0xFF, ag = (a >> 8) & 0xFF, ab = a & 0xFF;
    int br = (b >> 16) & 0xFF, bg = (b >> 8) & 0xFF, bb = b & 0xFF;
    int r = ar + (br - ar) * t / 255, g = ag + (bg - ag) * t / 255, bl = ab + (bb - ab) * t / 255;
    return ((uint32_t)r << 16) | ((uint32_t)g << 8) | (uint32_t)bl;
}

/* a: 0..256 */
static inline uint32_t blend(uint32_t d, uint32_t s, uint32_t a)
{
    uint32_t rb = ((s & 0xFF00FFu) * a + (d & 0xFF00FFu) * (256 - a)) >> 8;
    uint32_t g = ((s & 0x00FF00u) * a + (d & 0x00FF00u) * (256 - a)) >> 8;
    return (rb & 0xFF00FFu) | (g & 0x00FF00u);
}

static inline uint32_t a256(int alpha)
{
    return (uint32_t)(alpha + (alpha >> 7));
}

static inline void fill32(uint32_t *d, uint32_t v, size_t n)
{
    __asm__ volatile("rep stosl" : "+D"(d), "+c"(n) : "a"(v) : "memory");
}

static bool clip_box(const struct surface *s, int *x, int *y, int *w, int *h)
{
    struct rect r = rect_intersect((struct rect){ *x, *y, *w, *h }, s->clip);
    if (rect_empty(r))
        return false;
    *x = r.x;
    *y = r.y;
    *w = r.w;
    *h = r.h;
    return true;
}

/* ---- basic shapes ---- */

void gfx_pixel(struct surface *s, int x, int y, uint32_t c)
{
    if (rect_contains(s->clip, x, y))
        s->px[y * s->stride + x] = c;
}

void gfx_blend_pixel(struct surface *s, int x, int y, uint32_t c, int alpha)
{
    if (alpha <= 0 || !rect_contains(s->clip, x, y))
        return;
    uint32_t *p = &s->px[y * s->stride + x];
    *p = alpha >= 255 ? c : blend(*p, c, a256(alpha));
}

static void span(uint32_t *row, int x0, int x1, uint32_t c, int alpha)
{
    if (x1 <= x0)
        return;
    if (alpha >= 255) {
        fill32(row + x0, c, (size_t)(x1 - x0));
        return;
    }
    uint32_t a = a256(alpha);
    for (int x = x0; x < x1; x++)
        row[x] = blend(row[x], c, a);
}

void gfx_fill(struct surface *s, int x, int y, int w, int h, uint32_t c)
{
    if (!clip_box(s, &x, &y, &w, &h))
        return;
    for (int r = 0; r < h; r++)
        fill32(&s->px[(y + r) * s->stride + x], c, (size_t)w);
}

void gfx_blend(struct surface *s, int x, int y, int w, int h, uint32_t c, int alpha)
{
    if (alpha <= 0 || !clip_box(s, &x, &y, &w, &h))
        return;
    for (int r = 0; r < h; r++)
        span(&s->px[(y + r) * s->stride], x, x + w, c, alpha);
}

void gfx_frame(struct surface *s, int x, int y, int w, int h, uint32_t c)
{
    gfx_fill(s, x, y, w, 1, c);
    gfx_fill(s, x, y + h - 1, w, 1, c);
    gfx_fill(s, x, y, 1, h, c);
    gfx_fill(s, x + w - 1, y, 1, h, c);
}

void gfx_vgradient(struct surface *s, int x, int y, int w, int h, uint32_t top, uint32_t bottom)
{
    for (int r = 0; r < h; r++)
        gfx_fill(s, x, y + r, w, 1, rgb_mix(top, bottom, h > 1 ? r * 255 / (h - 1) : 0));
}

static int isqrt(int v)
{
    if (v <= 0)
        return 0;
    int r = 0;
    while ((r + 1) * (r + 1) <= v)
        r++;
    return r;
}

void gfx_round_rect(struct surface *s, int x, int y, int w, int h, int rad, uint32_t c)
{
    if (rad * 2 > h)
        rad = h / 2;
    if (rad * 2 > w)
        rad = w / 2;
    for (int i = 0; i < h; i++) {
        int dy = 0;
        if (i < rad)
            dy = rad - i;
        else if (i >= h - rad)
            dy = i - (h - rad - 1);
        int inset = dy ? rad - isqrt(rad * rad - dy * dy) : 0;
        gfx_fill(s, x + inset, y + i, w - 2 * inset, 1, c);
    }
}

void gfx_circle(struct surface *s, int cx, int cy, int r, uint32_t c)
{
    for (int dy = -r; dy <= r; dy++) {
        int hw = isqrt(r * r - dy * dy);
        gfx_fill(s, cx - hw, cy + dy, 2 * hw + 1, 1, c);
    }
}

void gfx_copy(struct surface *dst, int dx, int dy, const struct surface *src)
{
    int x = dx, y = dy, w = src->w, h = src->h;
    if (!clip_box(dst, &x, &y, &w, &h))
        return;
    for (int r = 0; r < h; r++)
        memcpy(&dst->px[(y + r) * dst->stride + x],
               &src->px[(y - dy + r) * src->stride + (x - dx)], (size_t)w * 4);
}

/* ---- anti-aliasing helpers ---- */

/* Coverage 0..16 of pixel (px,py) by the disc centred at (cx8,cy8), radius r8 (1/8 px units). */
static int disc_cov(int px, int py, int cx8, int cy8, int r8)
{
    int64_t ddx = (int64_t)px * 8 + 4 - cx8, ddy = (int64_t)py * 8 + 4 - cy8;
    int64_t d2 = ddx * ddx + ddy * ddy;
    int64_t in = r8 - 6, out = r8 + 6;
    if (in > 0 && d2 <= in * in)
        return 16;
    if (d2 >= out * out)
        return 0;
    int n = 0;
    int64_t r2 = (int64_t)r8 * r8;
    for (int sy = 0; sy < 4; sy++) {
        int64_t dy = (int64_t)py * 8 + sy * 2 + 1 - cy8;
        for (int sx = 0; sx < 4; sx++) {
            int64_t dx = (int64_t)px * 8 + sx * 2 + 1 - cx8;
            if (dx * dx + dy * dy <= r2)
                n++;
        }
    }
    return n;
}

/* Coverage 0..16 of pixel (px,py) by a rounded rectangle. */
static int rrect_cov(int px, int py, int x, int y, int w, int h, int r, int corners)
{
    if (px < x || py < y || px >= x + w || py >= y + h)
        return 0;
    if (r <= 0)
        return 16;
    bool left = px < x + r, right = px >= x + w - r, top = py < y + r, bottom = py >= y + h - r;
    int cx, cy, bit;
    if (top && left)            { cx = x + r;     cy = y + r;     bit = CORNER_TL; }
    else if (top && right)      { cx = x + w - r; cy = y + r;     bit = CORNER_TR; }
    else if (bottom && left)    { cx = x + r;     cy = y + h - r; bit = CORNER_BL; }
    else if (bottom && right)   { cx = x + w - r; cy = y + h - r; bit = CORNER_BR; }
    else
        return 16;
    if (!(corners & bit))
        return 16;
    return disc_cov(px, py, cx * 8, cy * 8, r * 8);
}

static inline void cov_blend(uint32_t *p, uint32_t c, int alpha, int cov)
{
    if (cov <= 0)
        return;
    int a = alpha * cov / 16;
    *p = a >= 255 ? c : blend(*p, c, a256(a));
}

/* ---- anti-aliased shapes ---- */

void gfx_rrect_ex(struct surface *s, int x, int y, int w, int h, int r, uint32_t top, uint32_t bottom,
                  int alpha, int corners)
{
    if (w <= 0 || h <= 0 || alpha <= 0)
        return;
    if (r * 2 > w)
        r = w / 2;
    if (r * 2 > h)
        r = h / 2;
    struct rect c = rect_intersect(s->clip, (struct rect){ x, y, w, h });
    if (rect_empty(c))
        return;
    for (int py = c.y; py < c.y + c.h; py++) {
        uint32_t col = top == bottom ? top : rgb_mix(top, bottom, h > 1 ? (py - y) * 255 / (h - 1) : 0);
        uint32_t *row = &s->px[py * s->stride];
        bool band = py < y + r || py >= y + h - r;
        if (!band) {
            span(row, c.x, c.x + c.w, col, alpha);
            continue;
        }
        int l = GMIN(x + r, c.x + c.w), rr = GMAX(x + w - r, c.x);
        for (int px = c.x; px < l; px++)
            cov_blend(&row[px], col, alpha, rrect_cov(px, py, x, y, w, h, r, corners));
        span(row, GMAX(l, c.x), GMIN(rr, c.x + c.w), col, alpha);
        for (int px = GMAX(rr, l); px < c.x + c.w; px++)
            cov_blend(&row[px], col, alpha, rrect_cov(px, py, x, y, w, h, r, corners));
    }
}

void gfx_rrect(struct surface *s, int x, int y, int w, int h, int r, uint32_t c, int alpha)
{
    gfx_rrect_ex(s, x, y, w, h, r, c, c, alpha, CORNER_ALL);
}

void gfx_rrect_outline(struct surface *s, int x, int y, int w, int h, int r, uint32_t c, int alpha)
{
    if (w <= 2 || h <= 2 || alpha <= 0)
        return;
    if (r * 2 > w)
        r = w / 2;
    if (r * 2 > h)
        r = h / 2;
    struct rect cl = rect_intersect(s->clip, (struct rect){ x, y, w, h });
    if (rect_empty(cl))
        return;
    int span_r = GMAX(r, 1);
    /* the four straight edges */
    for (int px = GMAX(x + span_r, cl.x); px < GMIN(x + w - span_r, cl.x + cl.w); px++) {
        gfx_blend_pixel(s, px, y, c, alpha);
        gfx_blend_pixel(s, px, y + h - 1, c, alpha);
    }
    for (int py = GMAX(y + span_r, cl.y); py < GMIN(y + h - span_r, cl.y + cl.h); py++) {
        gfx_blend_pixel(s, x, py, c, alpha);
        gfx_blend_pixel(s, x + w - 1, py, c, alpha);
    }
    /* the four corners: outer coverage minus inner coverage */
    int cx0[4] = { x, x + w - span_r, x, x + w - span_r };
    int cy0[4] = { y, y, y + h - span_r, y + h - span_r };
    for (int k = 0; k < 4; k++) {
        struct rect cr = rect_intersect(cl, (struct rect){ cx0[k], cy0[k], span_r, span_r });
        for (int py = cr.y; py < cr.y + cr.h; py++) {
            for (int px = cr.x; px < cr.x + cr.w; px++) {
                int cov = rrect_cov(px, py, x, y, w, h, r, CORNER_ALL) -
                          rrect_cov(px, py, x + 1, y + 1, w - 2, h - 2, GMAX(r - 1, 0), CORNER_ALL);
                if (cov > 0)
                    cov_blend(&s->px[py * s->stride + px], c, alpha, cov);
            }
        }
    }
}

void gfx_circle_aa(struct surface *s, int cx, int cy, int r, uint32_t c, int alpha)
{
    struct rect b = rect_intersect(s->clip, (struct rect){ cx - r - 1, cy - r - 1, 2 * r + 3, 2 * r + 3 });
    for (int py = b.y; py < b.y + b.h; py++)
        for (int px = b.x; px < b.x + b.w; px++)
            cov_blend(&s->px[py * s->stride + px], c, alpha, disc_cov(px, py, cx * 8 + 4, cy * 8 + 4, r * 8));
}

void gfx_line_aa(struct surface *s, int x0, int y0, int x1, int y1, uint32_t c, int alpha)
{
    int adx = x1 > x0 ? x1 - x0 : x0 - x1, ady = y1 > y0 ? y1 - y0 : y0 - y1;
    bool steep = ady > adx;
    if (steep) {
        int t = x0; x0 = y0; y0 = t;
        t = x1; x1 = y1; y1 = t;
    }
    if (x0 > x1) {
        int t = x0; x0 = x1; x1 = t;
        t = y0; y0 = y1; y1 = t;
    }
    int dx = x1 - x0, dy = y1 - y0;
    int32_t grad = dx ? (int32_t)(((int64_t)dy << 16) / dx) : 0;
    int32_t yf = y0 << 16;
    for (int x = x0; x <= x1; x++) {
        int yi = yf >> 16;
        int f = (yf >> 8) & 0xFF;
        int a1 = alpha * (255 - f) / 255, a2 = alpha * f / 255;
        if (steep) {
            gfx_blend_pixel(s, yi, x, c, a1);
            gfx_blend_pixel(s, yi + 1, x, c, a2);
        } else {
            gfx_blend_pixel(s, x, yi, c, a1);
            gfx_blend_pixel(s, x, yi + 1, c, a2);
        }
        yf += grad;
    }
}

/* A soft shadow around a rounded rectangle: rings of fading alpha. */
void gfx_shadow(struct surface *s, int x, int y, int w, int h, int r, int size, int alpha)
{
    for (int i = 1; i <= size; i++) {
        int k = size + 1 - i;
        int a = alpha * k * k / ((size + 1) * (size + 1));
        if (a > 0)
            gfx_rrect_outline(s, x - i, y - i, w + 2 * i, h + 2 * i, r + i, 0x000000, a);
    }
}

void gfx_image(struct surface *s, int x, int y, const struct image *img, int alpha)
{
    struct rect c = rect_intersect(s->clip, (struct rect){ x, y, img->w, img->h });
    for (int py = c.y; py < c.y + c.h; py++) {
        const uint32_t *src = &img->px[(py - y) * img->w];
        uint32_t *dst = &s->px[py * s->stride];
        for (int px = c.x; px < c.x + c.w; px++) {
            uint32_t p = src[px - x];
            int a = (int)(p >> 24);
            if (alpha < 255)
                a = a * alpha / 255;
            if (!a)
                continue;
            dst[px] = a >= 255 ? (p & 0xFFFFFF) : blend(dst[px], p & 0xFFFFFF, a256(a));
        }
    }
}

/* Like gfx_image, but paints `tint` wherever the image has coverage instead
 * of the image's own (usually white) RGB -- the Rail icon family is a single
 * monochrome line-glyph set recoloured at draw time (docs/design/rail.md
 * #1: text.dim idle, text.hi hover, the app's accent when focused). */
void gfx_image_tint(struct surface *s, int x, int y, const struct image *img, uint32_t tint, int alpha)
{
    struct rect c = rect_intersect(s->clip, (struct rect){ x, y, img->w, img->h });
    for (int py = c.y; py < c.y + c.h; py++) {
        const uint32_t *src = &img->px[(py - y) * img->w];
        uint32_t *dst = &s->px[py * s->stride];
        for (int px = c.x; px < c.x + c.w; px++) {
            uint32_t p = src[px - x];
            int a = (int)(p >> 24);
            if (alpha < 255)
                a = a * alpha / 255;
            if (!a)
                continue;
            dst[px] = a >= 255 ? tint : blend(dst[px], tint, a256(a));
        }
    }
}

void gfx_copy_rounded(struct surface *dst, int x, int y, const struct surface *src, int r, int corners)
{
    struct rect c = rect_intersect(dst->clip, (struct rect){ x, y, src->w, src->h });
    if (rect_empty(c))
        return;
    for (int py = c.y; py < c.y + c.h; py++) {
        const uint32_t *srow = &src->px[(py - y) * src->stride - x];
        uint32_t *drow = &dst->px[py * dst->stride];
        bool band = r > 0 && (py < y + r || py >= y + src->h - r);
        if (!band) {
            memcpy(&drow[c.x], &srow[c.x], (size_t)c.w * 4);
            continue;
        }
        for (int px = c.x; px < c.x + c.w; px++) {
            int cov = rrect_cov(px, py, x, y, src->w, src->h, r, corners);
            if (cov >= 16)
                drow[px] = srow[px];
            else if (cov > 0)
                drow[px] = blend(drow[px], srow[px], (uint32_t)cov * 16);
        }
    }
}

void gfx_blend_surface(struct surface *dst, int x, int y, const struct surface *src, int alpha, int r)
{
    struct rect c = rect_intersect(dst->clip, (struct rect){ x, y, src->w, src->h });
    if (rect_empty(c) || alpha <= 0)
        return;
    for (int py = c.y; py < c.y + c.h; py++) {
        const uint32_t *srow = &src->px[(py - y) * src->stride - x];
        uint32_t *drow = &dst->px[py * dst->stride];
        bool band = r > 0 && (py < y + r || py >= y + src->h - r);
        for (int px = c.x; px < c.x + c.w; px++) {
            int cov = band ? rrect_cov(px, py, x, y, src->w, src->h, r, CORNER_ALL) : 16;
            int a = alpha * cov / 16;
            if (a > 0)
                drow[px] = a >= 255 ? srow[px] : blend(drow[px], srow[px], a256(a));
        }
    }
}

/* ---- anti-aliased text ---- */

/* Shared by text_glyph (CP437 byte, index 0..255) and text_draw_utf8 (any
 * glyph index, including extended glyphs at 256..). */
static void draw_glyph_idx(struct surface *s, int x, int y, const struct font *f, int idx, uint32_t c)
{
    const struct glyph *g = &f->glyphs[idx];
    const uint8_t *bits = f->bits + g->off;
    int gx = x + g->bx, gy = y + g->by;
    struct rect cl = rect_intersect(s->clip, (struct rect){ gx, gy, g->w, g->h });
    for (int py = cl.y; py < cl.y + cl.h; py++) {
        const uint8_t *brow = bits + (py - gy) * g->w - gx;
        uint32_t *drow = &s->px[py * s->stride];
        for (int px = cl.x; px < cl.x + cl.w; px++) {
            int a = brow[px];
            if (a)
                drow[px] = a >= 255 ? c : blend(drow[px], c, a256(a));
        }
    }
}

void text_glyph(struct surface *s, int x, int y, const struct font *f, uint8_t ch, uint32_t c)
{
    draw_glyph_idx(s, x, y, f, ch, c);
}

static int glyph_index(const struct font *f, uint32_t cp);
int utf8_next(const char *s, int n, uint32_t *cp);

/* WP-290: all byte-string text functions decode UTF-8. A stray byte >= 0x80 that
 * is not part of a valid sequence keeps its old meaning (code page 437 glyph). */
static int str_glyph(const struct font *f, const char *s, int *used)
{
    uint8_t b = (uint8_t)*s;
    if (b < 0x80) {
        *used = 1;
        return b;
    }
    uint32_t cp;
    int n = (int)strnlen(s, 4);
    int l = utf8_next(s, n, &cp);
    if (cp == 0xFFFD && l == 1) {      /* legacy CP437 byte */
        *used = 1;
        return b;
    }
    *used = l;
    return glyph_index(f, cp);
}

int text_width(const struct font *f, const char *str)
{
    int w = 0, l;
    while (*str) {
        w += f->glyphs[str_glyph(f, str, &l)].adv;
        str += l;
    }
    return w;
}

int text_draw_a(struct surface *s, int x, int y, const struct font *f, const char *str, uint32_t c, int alpha)
{
    int x0 = x, l;
    while (*str) {
        int gi = str_glyph(f, str, &l);
        str += l;
        const struct glyph *g = &f->glyphs[gi];
        if (alpha >= 255) {
            draw_glyph_idx(s, x, y, f, gi, c);
        } else if (g->w) {
            const uint8_t *bits = f->bits + g->off;
            for (int r = 0; r < g->h; r++)
                for (int col = 0; col < g->w; col++)
                    gfx_blend_pixel(s, x + g->bx + col, y + g->by + r, c, bits[r * g->w + col] * alpha / 255);
        }
        x += g->adv;
    }
    return x - x0;
}

int text_draw(struct surface *s, int x, int y, const struct font *f, const char *str, uint32_t c)
{
    return text_draw_a(s, x, y, f, str, c, 255);
}

int text_draw_fit(struct surface *s, int x, int y, int maxw, const struct font *f, const char *str, uint32_t c)
{
    if (text_width(f, str) <= maxw)
        return text_draw(s, x, y, f, str, c);
    int dots = text_width(f, "...");
    int w = 0, x0 = x, l;
    while (*str) {
        int gi = str_glyph(f, str, &l);
        int adv = f->glyphs[gi].adv;
        if (w + adv + dots > maxw)
            break;
        draw_glyph_idx(s, x0 + w, y, f, gi, c);
        w += adv;
        str += l;
    }
    return w + text_draw(s, x0 + w, y, f, "...", c);
}

void text_draw_center(struct surface *s, struct rect r, const struct font *f, const char *str, uint32_t c)
{
    int w = text_width(f, str);
    text_draw(s, r.x + (r.w - w) / 2, r.y + (r.h - f->line_h) / 2, f, str, c);
}

/* ---- UTF-8 text ---- */

/* Reverse map: Unicode code point -> CP437 byte, for the bytes CP437 uses
 * above the ASCII range (0x01-0x1F control glyphs and the 0x80-0xFF upper
 * half). Every font (UI or extended) has these 256 glyphs, so any code
 * point in this table can be drawn regardless of which font is used.
 * U+00A0 (NBSP) is deliberately absent: it renders as an ordinary space. */
static const struct { uint16_t cp; uint8_t byte; } cp437_rev[158] = {
    {0x00A1,173}, {0x00A2,155}, {0x00A3,156}, {0x00A5,157}, {0x00A7,21}, {0x00AA,166},
    {0x00AB,174}, {0x00AC,170}, {0x00B0,248}, {0x00B1,241}, {0x00B2,253}, {0x00B5,230},
    {0x00B6,20}, {0x00B7,250}, {0x00BA,167}, {0x00BB,175}, {0x00BC,172}, {0x00BD,171},
    {0x00BF,168}, {0x00C4,142}, {0x00C5,143}, {0x00C6,146}, {0x00C7,128}, {0x00C9,144},
    {0x00D1,165}, {0x00D6,153}, {0x00DC,154}, {0x00DF,225}, {0x00E0,133}, {0x00E1,160},
    {0x00E2,131}, {0x00E4,132}, {0x00E5,134}, {0x00E6,145}, {0x00E7,135}, {0x00E8,138},
    {0x00E9,130}, {0x00EA,136}, {0x00EB,137}, {0x00EC,141}, {0x00ED,161}, {0x00EE,140},
    {0x00EF,139}, {0x00F1,164}, {0x00F2,149}, {0x00F3,162}, {0x00F4,147}, {0x00F6,148},
    {0x00F7,246}, {0x00F9,151}, {0x00FA,163}, {0x00FB,150}, {0x00FC,129}, {0x00FF,152},
    {0x0192,159}, {0x0393,226}, {0x0398,233}, {0x03A3,228}, {0x03A6,232}, {0x03A9,234},
    {0x03B1,224}, {0x03B4,235}, {0x03B5,238}, {0x03C0,227}, {0x03C3,229}, {0x03C4,231},
    {0x03C6,237}, {0x2022,7}, {0x203C,19}, {0x207F,252}, {0x20A7,158}, {0x2190,27},
    {0x2191,24}, {0x2192,26}, {0x2193,25}, {0x2194,29}, {0x2195,18}, {0x21A8,23},
    {0x2219,249}, {0x221A,251}, {0x221E,236}, {0x221F,28}, {0x2229,239}, {0x2248,247},
    {0x2261,240}, {0x2264,243}, {0x2265,242}, {0x2310,169}, {0x2320,244}, {0x2321,245},
    {0x2500,196}, {0x2502,179}, {0x250C,218}, {0x2510,191}, {0x2514,192}, {0x2518,217},
    {0x251C,195}, {0x2524,180}, {0x252C,194}, {0x2534,193}, {0x253C,197}, {0x2550,205},
    {0x2551,186}, {0x2552,213}, {0x2553,214}, {0x2554,201}, {0x2555,184}, {0x2556,183},
    {0x2557,187}, {0x2558,212}, {0x2559,211}, {0x255A,200}, {0x255B,190}, {0x255C,189},
    {0x255D,188}, {0x255E,198}, {0x255F,199}, {0x2560,204}, {0x2561,181}, {0x2562,182},
    {0x2563,185}, {0x2564,209}, {0x2565,210}, {0x2566,203}, {0x2567,207}, {0x2568,208},
    {0x2569,202}, {0x256A,216}, {0x256B,215}, {0x256C,206}, {0x2580,223}, {0x2584,220},
    {0x2588,219}, {0x258C,221}, {0x2590,222}, {0x2591,176}, {0x2592,177}, {0x2593,178},
    {0x25A0,254}, {0x25AC,22}, {0x25B2,30}, {0x25BA,16}, {0x25BC,31}, {0x25C4,17},
    {0x25CB,9}, {0x25D8,8}, {0x25D9,10}, {0x263A,1}, {0x263B,2}, {0x263C,15},
    {0x2640,12}, {0x2642,11}, {0x2660,6}, {0x2663,5}, {0x2665,3}, {0x2666,4},
    {0x266A,13}, {0x266B,14},
};

/* CP437 byte (>= 0x80, or a symbol >= 0x10) for a code point, 0 if CP437 has none; used by the terminal */
int cp437_from_cp(uint32_t cp)
{
    int lo = 0, hi = (int)(sizeof(cp437_rev) / sizeof(cp437_rev[0])) - 1;
    while (lo <= hi) {
        int mid = (lo + hi) / 2;
        if (cp437_rev[mid].cp == cp)
            return cp437_rev[mid].byte >= 0x10 ? cp437_rev[mid].byte : 0;
        if (cp437_rev[mid].cp < cp)
            lo = mid + 1;
        else
            hi = mid - 1;
    }
    return 0;
}

int utf8_next(const char *s, int n, uint32_t *cp)
{
    uint8_t b0 = (uint8_t)s[0];
    int len;
    uint32_t c;
    if (b0 < 0x80) {
        *cp = b0;
        return 1;
    } else if ((b0 & 0xE0) == 0xC0) {
        len = 2; c = b0 & 0x1F;
    } else if ((b0 & 0xF0) == 0xE0) {
        len = 3; c = b0 & 0x0F;
    } else if ((b0 & 0xF8) == 0xF0) {
        len = 4; c = b0 & 0x07;
    } else {
        *cp = 0xFFFD;
        return 1;
    }
    if (len > n) {
        *cp = 0xFFFD;
        return 1;
    }
    for (int i = 1; i < len; i++) {
        uint8_t b = (uint8_t)s[i];
        if ((b & 0xC0) != 0x80) {
            *cp = 0xFFFD;
            return 1;
        }
        c = (c << 6) | (b & 0x3F);
    }
    /* reject overlong encodings and surrogate/out-of-range code points */
    static const uint32_t min_cp[5] = { 0, 0, 0x80, 0x800, 0x10000 };
    if (c < min_cp[len] || (c >= 0xD800 && c <= 0xDFFF) || c > 0x10FFFF) {
        *cp = 0xFFFD;
        return 1;
    }
    *cp = c;
    return len;
}

/* Resolve a code point to a glyph index in font `f`. */
static int glyph_index(const struct font *f, uint32_t cp)
{
    if (cp == 0x00A0)                 /* NBSP renders as a plain space */
        cp = ' ';
    if (cp < 128)
        return (int)cp;
    int lo = 0, hi = (int)(sizeof(cp437_rev) / sizeof(cp437_rev[0])) - 1;
    while (lo <= hi) {
        int mid = (lo + hi) / 2;
        if (cp437_rev[mid].cp == cp)
            return cp437_rev[mid].byte;
        if (cp437_rev[mid].cp < cp)
            lo = mid + 1;
        else
            hi = mid - 1;
    }
    if (f->extra) {
        lo = 0;
        hi = f->nglyphs - 256 - 1;
        while (lo <= hi) {
            int mid = (lo + hi) / 2;
            if (f->extra[mid] == cp)
                return 256 + mid;
            if (f->extra[mid] < cp)
                lo = mid + 1;
            else
                hi = mid - 1;
        }
    }
    return '?';
}

int text_width_utf8(const struct font *f, const char *s, int n)
{
    int len = n < 0 ? (int)strlen(s) : n;
    int w = 0, i = 0;
    while (i < len) {
        uint32_t cp;
        i += utf8_next(s + i, len - i, &cp);
        w += f->glyphs[glyph_index(f, cp)].adv;
    }
    return w;
}

int text_draw_utf8(struct surface *s, int x, int y, const struct font *f, const char *str, int n, uint32_t c)
{
    int len = n < 0 ? (int)strlen(str) : n;
    int i = 0;
    while (i < len) {
        uint32_t cp;
        i += utf8_next(str + i, len - i, &cp);
        int gi = glyph_index(f, cp);
        draw_glyph_idx(s, x, y, f, gi, c);
        x += f->glyphs[gi].adv;
    }
    return x;
}

/* Like text_draw_fit but `str` is UTF-8 (window titles from Wayland clients). */
int text_draw_title_utf8(struct surface *s, int x, int y, int maxw, const struct font *f, const char *str, uint32_t c)
{
    if (text_width_utf8(f, str, -1) <= maxw)
        return text_draw_utf8(s, x, y, f, str, -1, c) - x;
    int dots = text_width(f, "...");
    int len = (int)strlen(str), i = 0, w = 0;
    while (i < len) {
        uint32_t cp;
        int l = utf8_next(str + i, len - i, &cp);
        int gi = glyph_index(f, cp);
        int adv = f->glyphs[gi].adv;
        if (w + adv + dots > maxw)
            break;
        draw_glyph_idx(s, x + w, y, f, gi, c);
        w += adv;
        i += l;
    }
    return w + text_draw(s, x + w, y, f, "...", c);
}

/* ---- the 8x16 VGA font ---- */

void gfx_char(struct surface *s, int x, int y, uint8_t ch, uint32_t fg, uint32_t bg)
{
    const uint8_t *g = font8x16[ch];
    if (x >= s->clip.x && y >= s->clip.y && x + 8 <= s->clip.x + s->clip.w && y + 16 <= s->clip.y + s->clip.h) {
        for (int r = 0; r < 16; r++) {
            uint32_t *p = &s->px[(y + r) * s->stride + x];
            uint8_t bits = g[r];
            for (int c = 0; c < 8; c++)
                p[c] = (bits & (0x80 >> c)) ? fg : bg;
        }
        return;
    }
    for (int r = 0; r < 16; r++)
        for (int c = 0; c < 8; c++)
            gfx_pixel(s, x + c, y + r, (g[r] & (0x80 >> c)) ? fg : bg);
}

void gfx_char_t(struct surface *s, int x, int y, uint8_t ch, uint32_t fg, int scale, int alpha)
{
    const uint8_t *g = font8x16[ch];
    for (int r = 0; r < 16; r++)
        for (int c = 0; c < 8; c++)
            if (g[r] & (0x80 >> c))
                gfx_blend(s, x + c * scale, y + r * scale, scale, scale, fg, alpha);
}

int gfx_text(struct surface *s, int x, int y, const char *str, uint32_t fg)
{
    int start = x;
    for (; *str; str++, x += 8)
        gfx_char_t(s, x, y, (uint8_t)*str, fg, 1, 255);
    return x - start;
}

int gfx_text_shadow(struct surface *s, int x, int y, const char *str, uint32_t fg)
{
    for (const char *p = str; *p; p++)
        gfx_char_t(s, x + 1 + (int)(p - str) * 8, y + 1, (uint8_t)*p, 0x000000, 1, 140);
    return gfx_text(s, x, y, str, fg);
}

/* ---- WP-232: LumOS logo and thick anti-aliased strokes (coordinates in 1/8 px) ---- */

/* Filled disc, centre (cx8,cy8), radius r8, all in 1/8 px; pixel (px,py) covers [px*8,px*8+8). */
void gfx_disc8(struct surface *s, int cx8, int cy8, int r8, uint32_t c, int alpha)
{
    if (r8 <= 0 || alpha <= 0)
        return;
    struct rect b = rect_intersect(s->clip, (struct rect){ ((cx8 - r8) >> 3) - 1, ((cy8 - r8) >> 3) - 1,
                                                           ((2 * r8) >> 3) + 3, ((2 * r8) >> 3) + 3 });
    for (int py = b.y; py < b.y + b.h; py++)
        for (int px = b.x; px < b.x + b.w; px++)
            cov_blend(&s->px[py * s->stride + px], c, alpha, disc_cov(px, py, cx8, cy8, r8));
}

/* Round-capped line of width w8 from (x0,y0) to (x1,y1); coverage from the distance to the segment. */
void gfx_capsule8(struct surface *s, int x0, int y0, int x1, int y1, int w8, uint32_t c, int alpha)
{
    if (w8 <= 0 || alpha <= 0)
        return;
    int r8 = w8 / 2;
    int bx0 = GMIN(x0, x1) - r8, bx1 = GMAX(x0, x1) + r8, by0 = GMIN(y0, y1) - r8, by1 = GMAX(y0, y1) + r8;
    struct rect b = rect_intersect(s->clip, (struct rect){ (bx0 >> 3) - 1, (by0 >> 3) - 1,
                                                           ((bx1 - bx0) >> 3) + 3, ((by1 - by0) >> 3) + 3 });
    int64_t dx = x1 - x0, dy = y1 - y0, len2 = dx * dx + dy * dy;
    int64_t in = r8 > 4 ? (int64_t)(r8 - 4) * (r8 - 4) : 0, out = (int64_t)(r8 + 4) * (r8 + 4);
    for (int py = b.y; py < b.y + b.h; py++)
        for (int px = b.x; px < b.x + b.w; px++) {
            int64_t ax = (int64_t)px * 8 + 4 - x0, ay = (int64_t)py * 8 + 4 - y0, d2;
            int64_t dot = ax * dx + ay * dy;
            if (len2 == 0 || dot <= 0) {
                d2 = ax * ax + ay * ay;
            } else if (dot >= len2) {
                int64_t ex = (int64_t)px * 8 + 4 - x1, ey = (int64_t)py * 8 + 4 - y1;
                d2 = ex * ex + ey * ey;
            } else {
                int64_t cr = ax * dy - ay * dx;
                d2 = cr * cr / len2;
            }
            if (d2 >= out)
                continue;
            int cov = d2 <= in ? 16 : (int)(16 * (out - d2) / (out - in));
            cov_blend(&s->px[py * s->stride + px], c, alpha, cov);
        }
}

/* The LumOS logo in a 200x200 viewBox of size8 (1/8 px) centred on (cx8,cy8): a maroon disc r=38
 * (scaled by core_q8/256) with a white disc r=29 on top; optionally 12 dots r=10 (#A81010) on a
 * ring of radius 70, clockwise from 12 o'clock, dot i scaled by dot_q8[i]/256 and drawn at
 * dot_alpha. core_q8 = 614 (2.4) gives the rail/icon version. */
void gfx_lumos_logo(struct surface *s, int cx8, int cy8, int size8, int core_q8, const int *dot_q8,
                    int dot_alpha, int alpha)
{
    static const int16_t sn[12] = { 0, 8192, 14189, 16384, 14189, 8192, 0, -8192, -14189, -16384, -14189, -8192 };
    static const int16_t cs[12] = { -16384, -14189, -8192, 0, 8192, 14189, 16384, 14189, 8192, 0, -8192, -14189 };
    if (dot_q8)
        for (int i = 0; i < 12; i++) {
            if (dot_q8[i] <= 0)
                continue;
            int px = cx8 + (int)((int64_t)70 * size8 * sn[i] / (200 * 16384));
            int py = cy8 + (int)((int64_t)70 * size8 * cs[i] / (200 * 16384));
            gfx_disc8(s, px, py, (int)((int64_t)10 * size8 * dot_q8[i] / (200 * 256)), 0xA81010, dot_alpha * alpha / 255);
        }
    gfx_disc8(s, cx8, cy8, (int)((int64_t)38 * size8 * core_q8 / (200 * 256)), 0x7A1F2B, alpha);
    gfx_disc8(s, cx8, cy8, (int)((int64_t)29 * size8 * core_q8 / (200 * 256)), 0xFFFFFF, alpha);
}
