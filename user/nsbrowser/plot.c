#include <stdbool.h>
#include "utils/errors.h"
/* plotter_table onto the current window's 32-bit surface (0x00RRGGBB,
 * struct surface from monis/gfx.h). NetSurf's `colour` type is 0x00BBGGRR;
 * ns_colour() below swaps R and B to Monis's 0x00RRGGBB. Only one window
 * exists in this frontend, so the plotters draw to a single global "current
 * surface" set by window.c immediately before calling browser_window_redraw
 * (a real multi-window frontend would thread the surface through
 * redraw_context.priv instead).
 *
 * Everything here clips against `cur->clip` (a monis/gfx.h struct surface
 * already carries its own clip rect that every gfx_* primitive honours) plus
 * an explicit `clip_rect` intersection kept here for the plotter's own
 * clip() call, so nothing ever writes outside the rectangle NetSurf asked
 * for.
 */
#include <stdint.h>
#include <stdlib.h>
#include <string.h>
#include <math.h>
#include <ttf.h>
#include "netsurf/plotters.h"
#include "netsurf/bitmap.h"
#include "monis_shim.h"

struct surface *ns_plot_surface; /* set by window.c before each redraw */

static uint32_t ns_colour(colour c)
{
    uint32_t r = c & 0xff;
    uint32_t g = (c >> 8) & 0xff;
    uint32_t b = (c >> 16) & 0xff;
    return (r << 16) | (g << 8) | b;
}

static struct monis_rect clamp_rect(struct monis_rect r, struct surface *s)
{
    struct monis_rect full = { 0, 0, s->w, s->h };
    return rect_intersect(r, full);
}

static nserror ns_clip(const struct redraw_context *ctx, const struct rect *clip)
{
    (void)ctx;
    struct surface *s = ns_plot_surface;
    struct monis_rect r = { clip->x0, clip->y0, clip->x1 - clip->x0, clip->y1 - clip->y0 };
    s->clip = clamp_rect(r, s);
    return NSERROR_OK;
}

static nserror ns_line(const struct redraw_context *ctx, const plot_style_t *pstyle,
                       const struct rect *line)
{
    (void)ctx;
    struct surface *s = ns_plot_surface;
    uint32_t c = ns_colour(pstyle->stroke_colour);
    gfx_line_aa(s, line->x0, line->y0, line->x1, line->y1, c, 255);
    return NSERROR_OK;
}

static void stroke_rect_outline(struct surface *s, int x, int y, int w, int h, int lw, uint32_t c)
{
    if (lw < 1) lw = 1;
    gfx_fill(s, x, y, w, lw, c);              /* top */
    gfx_fill(s, x, y + h - lw, w, lw, c);      /* bottom */
    gfx_fill(s, x, y, lw, h, c);               /* left */
    gfx_fill(s, x + w - lw, y, lw, h, c);      /* right */
}

static nserror ns_rectangle(const struct redraw_context *ctx, const plot_style_t *pstyle,
                             const struct rect *rectangle)
{
    (void)ctx;
    struct surface *s = ns_plot_surface;
    int x = rectangle->x0, y = rectangle->y0;
    int w = rectangle->x1 - x, h = rectangle->y1 - y;

    if (pstyle->fill_type != PLOT_OP_TYPE_NONE)
        gfx_fill(s, x, y, w, h, ns_colour(pstyle->fill_colour));

    if (pstyle->stroke_type != PLOT_OP_TYPE_NONE) {
        /* dotted/dashed drawn solid for now (documented gap) */
        int lw = pstyle->stroke_width / PLOT_STYLE_SCALE;
        stroke_rect_outline(s, x, y, w, h, lw, ns_colour(pstyle->stroke_colour));
    }
    return NSERROR_OK;
}

/* ---- anti-aliased polygon fill ----
 * Shapes are collected as a list of edges (all subpaths of a path together, so holes such as the
 * inside of an "o" work) and filled with the nonzero winding rule, the SVG and canvas default.
 * Each pixel row is sampled at SS sub-rows; span ends get fractional horizontal coverage. */

#define SS 4                                    /* vertical subsamples per pixel row */

struct edge {
    float x0, y0, x1, y1;                       /* y0 < y1 */
    int dir;                                    /* +1 downwards in the original path, -1 up */
};

struct edges {
    struct edge *e;
    int n, cap;
};

static void edge_add(struct edges *es, float x0, float y0, float x1, float y1)
{
    if (y0 == y1 || isnan(x0) || isnan(y0) || isnan(x1) || isnan(y1))
        return;
    if (es->n == es->cap) {
        int cap = es->cap ? es->cap * 2 : 64;
        struct edge *e = realloc(es->e, sizeof *e * (size_t)cap);
        if (!e)
            return;
        es->e = e;
        es->cap = cap;
    }
    struct edge *d = &es->e[es->n++];
    if (y0 < y1) {
        *d = (struct edge){ x0, y0, x1, y1, 1 };
    } else {
        *d = (struct edge){ x1, y1, x0, y0, -1 };
    }
}

struct cross {
    float x;
    int dir;
};

static int cross_cmp(const void *a, const void *b)
{
    float d = ((const struct cross *)a)->x - ((const struct cross *)b)->x;
    return d < 0 ? -1 : d > 0;
}

/* adds coverage (in 1/(SS*256) units of a pixel) for the span [xa, xb) of one sub-row */
static void span_cover(int *cov, int x0, int w, float xa, float xb)
{
    if (xb <= (float)x0 || xa >= (float)(x0 + w))
        return;
    if (xa < (float)x0)
        xa = (float)x0;
    if (xb > (float)(x0 + w))
        xb = (float)(x0 + w);
    int ia = (int)floorf(xa), ib = (int)floorf(xb);
    if (ia == ib) {
        cov[ia - x0] += (int)((xb - xa) * 256.0f);
        return;
    }
    cov[ia - x0] += (int)(((float)(ia + 1) - xa) * 256.0f);
    for (int x = ia + 1; x < ib; x++)
        cov[x - x0] += 256;
    if (ib < x0 + w)
        cov[ib - x0] += (int)((xb - (float)ib) * 256.0f);
}

static void fill_edges(struct surface *s, const struct edges *es, uint32_t c)
{
    if (!es->n)
        return;
    float miny = es->e[0].y0, maxy = es->e[0].y1, minx = es->e[0].x0, maxx = es->e[0].x0;
    for (int i = 0; i < es->n; i++) {
        const struct edge *e = &es->e[i];
        if (e->y0 < miny) miny = e->y0;
        if (e->y1 > maxy) maxy = e->y1;
        float lo = e->x0 < e->x1 ? e->x0 : e->x1, hi = e->x0 < e->x1 ? e->x1 : e->x0;
        if (lo < minx) minx = lo;
        if (hi > maxx) maxx = hi;
    }
    int y0 = (int)floorf(miny), y1 = (int)ceilf(maxy);
    int x0 = (int)floorf(minx), x1 = (int)ceilf(maxx) + 1;
    if (y0 < s->clip.y) y0 = s->clip.y;
    if (y1 > s->clip.y + s->clip.h) y1 = s->clip.y + s->clip.h;
    if (x0 < s->clip.x) x0 = s->clip.x;
    if (x1 > s->clip.x + s->clip.w) x1 = s->clip.x + s->clip.w;
    if (y0 >= y1 || x0 >= x1)
        return;
    int w = x1 - x0;
    int *cov = malloc(sizeof(int) * (size_t)w);
    struct cross *xs = malloc(sizeof *xs * (size_t)es->n);
    if (!cov || !xs) {
        free(cov);
        free(xs);
        return;
    }
    for (int y = y0; y < y1; y++) {
        memset(cov, 0, sizeof(int) * (size_t)w);
        bool any = false;
        for (int k = 0; k < SS; k++) {
            float sy = (float)y + ((float)k + 0.5f) / SS;
            int nx = 0;
            for (int i = 0; i < es->n; i++) {
                const struct edge *e = &es->e[i];
                if (sy < e->y0 || sy >= e->y1)
                    continue;
                float t = (sy - e->y0) / (e->y1 - e->y0);
                xs[nx].x = e->x0 + t * (e->x1 - e->x0);
                xs[nx].dir = e->dir;
                nx++;
            }
            if (nx < 2)
                continue;
            qsort(xs, (size_t)nx, sizeof *xs, cross_cmp);
            int wind = 0;
            for (int i = 0; i + 1 < nx; i++) {
                wind += xs[i].dir;
                if (wind != 0 && xs[i + 1].x > xs[i].x) {
                    span_cover(cov, x0, w, xs[i].x, xs[i + 1].x);
                    any = true;
                }
            }
        }
        if (!any)
            continue;
        for (int x = 0; x < w; x++) {
            int a = cov[x] / SS;
            if (a <= 0)
                continue;
            if (a >= 255)
                gfx_pixel(s, x0 + x, y, c);
            else
                gfx_blend_pixel(s, x0 + x, y, c, a);
        }
    }
    free(cov);
    free(xs);
}

static nserror ns_polygon(const struct redraw_context *ctx, const plot_style_t *pstyle,
                           const int *p, unsigned int n)
{
    (void)ctx;
    if (n < 3 || pstyle->fill_type == PLOT_OP_TYPE_NONE)
        return NSERROR_OK;
    struct edges es = { NULL, 0, 0 };
    for (unsigned int i = 0; i < n; i++) {
        unsigned int j = (i + 1) % n;
        edge_add(&es, (float)p[i * 2], (float)p[i * 2 + 1], (float)p[j * 2], (float)p[j * 2 + 1]);
    }
    fill_edges(ns_plot_surface, &es, ns_colour(pstyle->fill_colour));
    free(es.e);
    return NSERROR_OK;
}

/* a flattened path: points plus where each subpath starts and whether it was closed */
struct poly {
    float *pt;                                  /* x,y pairs */
    int n, cap;
    int *start;                                 /* first point of each subpath */
    bool *closed;
    int nsub, subcap;
};

static void poly_point(struct poly *pl, float x, float y)
{
    if (pl->n == pl->cap) {
        int cap = pl->cap ? pl->cap * 2 : 128;
        float *p = realloc(pl->pt, sizeof(float) * 2 * (size_t)cap);
        if (!p)
            return;
        pl->pt = p;
        pl->cap = cap;
    }
    pl->pt[pl->n * 2] = x;
    pl->pt[pl->n * 2 + 1] = y;
    pl->n++;
}

static void poly_subpath(struct poly *pl)
{
    if (pl->nsub == pl->subcap) {
        int cap = pl->subcap ? pl->subcap * 2 : 16;
        int *s = realloc(pl->start, sizeof(int) * (size_t)cap);
        bool *c = realloc(pl->closed, sizeof(bool) * (size_t)cap);
        if (s)
            pl->start = s;
        if (c)
            pl->closed = c;
        if (!s || !c)
            return;
        pl->subcap = cap;
    }
    pl->start[pl->nsub] = pl->n;
    pl->closed[pl->nsub] = false;
    pl->nsub++;
}

/* cubic bezier (already transformed) into line segments; the step count follows its size */
static void flatten_bezier(struct poly *pl, float x0, float y0, float x1, float y1,
                           float x2, float y2, float x3, float y3)
{
    float len = hypotf(x1 - x0, y1 - y0) + hypotf(x2 - x1, y2 - y1) + hypotf(x3 - x2, y3 - y2);
    int steps = (int)(len / 3.0f);
    if (steps < 4)
        steps = 4;
    if (steps > 100)
        steps = 100;
    for (int i = 1; i <= steps; i++) {
        float t = (float)i / (float)steps, u = 1 - t;
        poly_point(pl, u*u*u*x0 + 3*u*u*t*x1 + 3*u*t*t*x2 + t*t*t*x3,
                   u*u*u*y0 + 3*u*u*t*y1 + 3*u*t*t*y2 + t*t*t*y3);
    }
}

/* one stroke segment as a filled quad of the given width */
static void stroke_segment(struct edges *es, float ax, float ay, float bx, float by, float hw)
{
    float dx = bx - ax, dy = by - ay, l = hypotf(dx, dy);
    if (l < 0.001f)
        return;
    float nx = -dy / l * hw, ny = dx / l * hw;
    edge_add(es, ax + nx, ay + ny, bx + nx, by + ny);
    edge_add(es, bx + nx, by + ny, bx - nx, by - ny);
    edge_add(es, bx - nx, by - ny, ax - nx, ay - ny);
    edge_add(es, ax - nx, ay - ny, ax + nx, ay + ny);
}

static nserror ns_path(const struct redraw_context *ctx, const plot_style_t *pstyle,
                       const float *p, unsigned int n, const float transform[6])
{
    (void)ctx;
    if (n == 0)
        return NSERROR_OK;
    struct poly pl = { 0 };
    float cx = 0, cy = 0;                       /* current point, path space */

#define TX(x, y) (transform[0]*(x) + transform[2]*(y) + transform[4])
#define TY(x, y) (transform[1]*(x) + transform[3]*(y) + transform[5])

    unsigned int i = 0;
    while (i < n) {
        int cmd = (int)p[i];
        if (cmd == PLOTTER_PATH_MOVE && i + 2 < n) {
            cx = p[i + 1];
            cy = p[i + 2];
            poly_subpath(&pl);
            poly_point(&pl, TX(cx, cy), TY(cx, cy));
            i += 3;
        } else if (cmd == PLOTTER_PATH_LINE && i + 2 < n) {
            if (!pl.nsub) {
                poly_subpath(&pl);
                poly_point(&pl, TX(cx, cy), TY(cx, cy));
            }
            cx = p[i + 1];
            cy = p[i + 2];
            poly_point(&pl, TX(cx, cy), TY(cx, cy));
            i += 3;
        } else if (cmd == PLOTTER_PATH_BEZIER && i + 6 < n) {
            if (!pl.nsub) {
                poly_subpath(&pl);
                poly_point(&pl, TX(cx, cy), TY(cx, cy));
            }
            float x1 = p[i+1], y1 = p[i+2], x2 = p[i+3], y2 = p[i+4], x3 = p[i+5], y3 = p[i+6];
            flatten_bezier(&pl, TX(cx, cy), TY(cx, cy), TX(x1, y1), TY(x1, y1),
                           TX(x2, y2), TY(x2, y2), TX(x3, y3), TY(x3, y3));
            cx = x3;
            cy = y3;
            i += 7;
        } else if (cmd == PLOTTER_PATH_CLOSE) {
            if (pl.nsub) {
                pl.closed[pl.nsub - 1] = true;
                int s0 = pl.start[pl.nsub - 1];
                /* the current point goes back to the subpath start (in path space we don't
                 * have it, so invert nothing: the next command is almost always a MOVE) */
                (void)s0;
            }
            i += 1;
        } else {
            break;                              /* malformed */
        }
    }
#undef TX
#undef TY

    struct surface *s = ns_plot_surface;
    if (pstyle->fill_type != PLOT_OP_TYPE_NONE && pstyle->fill_colour != NS_TRANSPARENT) {
        struct edges es = { NULL, 0, 0 };
        for (int k = 0; k < pl.nsub; k++) {
            int a = pl.start[k], b = k + 1 < pl.nsub ? pl.start[k + 1] : pl.n;
            for (int j = a; j < b; j++) {
                int nj = j + 1 < b ? j + 1 : a;  /* fills always close the subpath */
                edge_add(&es, pl.pt[j*2], pl.pt[j*2+1], pl.pt[nj*2], pl.pt[nj*2+1]);
            }
        }
        fill_edges(s, &es, ns_colour(pstyle->fill_colour));
        free(es.e);
    }

    if (pstyle->stroke_type != PLOT_OP_TYPE_NONE && pstyle->stroke_colour != NS_TRANSPARENT) {
        float sw = (float)pstyle->stroke_width / (float)PLOT_STYLE_SCALE;
        /* scale the width like the shape (average of the transform's axis scales) */
        sw *= (hypotf(transform[0], transform[1]) + hypotf(transform[2], transform[3])) * 0.5f;
        if (sw < 1.0f)
            sw = 1.0f;
        struct edges es = { NULL, 0, 0 };
        for (int k = 0; k < pl.nsub; k++) {
            int a = pl.start[k], b = k + 1 < pl.nsub ? pl.start[k + 1] : pl.n;
            int last = pl.closed[k] ? b : b - 1;
            for (int j = a; j < last; j++) {
                int nj = j + 1 < b ? j + 1 : a;
                stroke_segment(&es, pl.pt[j*2], pl.pt[j*2+1], pl.pt[nj*2], pl.pt[nj*2+1], sw * 0.5f);
            }
        }
        fill_edges(s, &es, ns_colour(pstyle->stroke_colour));
        free(es.e);
    }

    free(pl.pt);
    free(pl.start);
    free(pl.closed);
    return NSERROR_OK;
}

static nserror ns_disc(const struct redraw_context *ctx, const plot_style_t *pstyle,
                        int x, int y, int radius)
{
    (void)ctx;
    struct surface *s = ns_plot_surface;
    if (pstyle->fill_type != PLOT_OP_TYPE_NONE)
        gfx_circle_aa(s, x, y, radius, ns_colour(pstyle->fill_colour), 255);
    if (pstyle->stroke_type != PLOT_OP_TYPE_NONE)
        gfx_circle(s, x, y, radius, ns_colour(pstyle->stroke_colour));
    return NSERROR_OK;
}

static nserror ns_arc(const struct redraw_context *ctx, const plot_style_t *pstyle,
                      int x, int y, int radius, int angle1, int angle2)
{
    (void)ctx;
    struct surface *s = ns_plot_surface;
    uint32_t c = ns_colour(pstyle->stroke_colour);
    int a0 = angle1, a1 = angle2;
    if (a1 < a0) a1 += 360;
    int prevx = x + (int)(radius * cosf(a0 * 3.14159265f / 180.0f));
    int prevy = y - (int)(radius * sinf(a0 * 3.14159265f / 180.0f));
    for (int a = a0 + 5; a <= a1; a += 5) {
        int nx = x + (int)(radius * cosf(a * 3.14159265f / 180.0f));
        int ny = y - (int)(radius * sinf(a * 3.14159265f / 180.0f));
        gfx_line_aa(s, prevx, prevy, nx, ny, c, 255);
        prevx = nx; prevy = ny;
    }
    return NSERROR_OK;
}

static nserror ns_bitmap(const struct redraw_context *ctx, struct bitmap *bitmap,
                          int x, int y, int width, int height, colour bg, bitmap_flags_t flags)
{
    (void)ctx; (void)bg;
    struct surface *s = ns_plot_surface;
    extern struct gui_bitmap_table ns_bitmap_table;
    unsigned char *buf = ns_bitmap_table.get_buffer(bitmap);
    int bw = ns_bitmap_table.get_width(bitmap);
    int bh = ns_bitmap_table.get_height(bitmap);
    if (!buf || bw <= 0 || bh <= 0 || width <= 0 || height <= 0)
        return NSERROR_OK;

    bool repeat_x = (flags & BITMAPF_REPEAT_X) != 0;
    bool repeat_y = (flags & BITMAPF_REPEAT_Y) != 0;

    int x0 = s->clip.x, y0 = s->clip.y;
    int x1 = s->clip.x + s->clip.w, y1 = s->clip.y + s->clip.h;
    int dx0 = x, dy0 = y, dx1 = x + width, dy1 = y + height;
    if (!repeat_x) { if (dx0 < x0) dx0 = x0; if (dx1 > x1) dx1 = x1; }
    else { dx0 = x0; dx1 = x1; }
    if (!repeat_y) { if (dy0 < y0) dy0 = y0; if (dy1 > y1) dy1 = y1; }
    else { dy0 = y0; dy1 = y1; }

    /* sy/sx/index computed in 64-bit throughout: with a 3.11 core, tiled
     * background images can hand this plotter a source bitmap much
     * smaller (or larger) than the destination tile than 3.9 ever did,
     * and doing the sy*bw+sx index arithmetic in `int` could overflow
     * (or, combined with a stale/otherwise-out-of-range sx/sy, walk off
     * the end of the buffer) -- seen as a hard-to-reproduce page fault
     * inside this loop under -O2. size_t arithmetic plus an explicit
     * total-buffer-size clamp makes every read provably in-bounds. */
    size_t buf_len = (size_t)bw * (size_t)bh * 4;

    for (int py = dy0; py < dy1; py++) {
        int ry = py - y;                       /* relative to tile origin */
        if (repeat_y) ry = ((ry % height) + height) % height;
        else if (ry < 0 || ry >= height) continue;
        int64_t sy = (int64_t)ry * bh / height;
        if (sy >= bh) sy = bh - 1;
        if (sy < 0) sy = 0;

        for (int px = dx0; px < dx1; px++) {
            int rx = px - x;
            if (repeat_x) rx = ((rx % width) + width) % width;
            else if (rx < 0 || rx >= width) continue;
            int64_t sx = (int64_t)rx * bw / width;
            if (sx >= bw) sx = bw - 1;
            if (sx < 0) sx = 0;

            size_t idx = ((size_t)sy * (size_t)bw + (size_t)sx) * 4;
            if (idx + 4 > buf_len)
                continue;
            const unsigned char *sp = buf + idx;
            uint32_t c = ((uint32_t)sp[0] << 16) | ((uint32_t)sp[1] << 8) | sp[2];
            int alpha = sp[3];
            if (alpha == 0)
                continue;
            if (alpha == 255)
                gfx_pixel(s, px, py, c);
            else
                gfx_blend_pixel(s, px, py, c, alpha);
        }
    }
    return NSERROR_OK;
}

static nserror ns_text(const struct redraw_context *ctx, const plot_font_style_t *fstyle,
                        int x, int y, const char *text, size_t length)
{
    (void)ctx;
    struct surface *s = ns_plot_surface;
    extern struct ttf_font *ns_font_for(const plot_font_style_t *fstyle);
    struct ttf_font *f = ns_font_for(fstyle);
    if (!f)
        return NSERROR_OK;
    /* NetSurf gives the text baseline y directly; ttf_draw wants the same. */
    struct monis_rect c = s->clip;
    ttf_draw(f, s->px, s->stride, c.x, c.y, c.x + c.w, c.y + c.h,
             x, y, text, length, ns_colour(fstyle->foreground));
    return NSERROR_OK;
}

static nserror ns_group_start(const struct redraw_context *ctx, const char *name)
{ (void)ctx; (void)name; return NSERROR_OK; }
static nserror ns_group_end(const struct redraw_context *ctx)
{ (void)ctx; return NSERROR_OK; }

struct plotter_table ns_plotters = {
    .clip = ns_clip,
    .arc = ns_arc,
    .disc = ns_disc,
    .line = ns_line,
    .rectangle = ns_rectangle,
    .polygon = ns_polygon,
    .path = ns_path,
    .bitmap = ns_bitmap,
    .text = ns_text,
    .group_start = ns_group_start,
    .group_end = ns_group_end,
    .flush = NULL,
    .option_knockout = false,
};
