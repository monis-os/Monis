/* user/bin/vecfill.h - shared anti-aliased polygon filler (moved out of games.h in WP-274
 * so Solitaire's suits and the Files icons use the same code). Header-only. */
#ifndef VECFILL_H
#define VECFILL_H

#include <gui.h>
#include <math.h>

/* ---- anti-aliased convex/concave polygon fill (even-odd), 4 sub-rows per pixel ---- */
#define VEC_POLY_MAX 64
static inline void vec_fill_poly(struct surface *s, const float *xy, int n, uint32_t col)
{
    if (n < 3 || n > VEC_POLY_MAX)
        return;
    float miny = xy[1], maxy = xy[1], minx = xy[0], maxx = xy[0];
    for (int i = 1; i < n; i++) {
        if (xy[2 * i] < minx) minx = xy[2 * i];
        if (xy[2 * i] > maxx) maxx = xy[2 * i];
        if (xy[2 * i + 1] < miny) miny = xy[2 * i + 1];
        if (xy[2 * i + 1] > maxy) maxy = xy[2 * i + 1];
    }
    int x0 = (int)floorf(minx), x1 = (int)ceilf(maxx);
    int y0 = (int)floorf(miny), y1 = (int)ceilf(maxy);
    if (x0 < s->clip.x) x0 = s->clip.x;
    if (x1 > s->clip.x + s->clip.w) x1 = s->clip.x + s->clip.w;
    if (y0 < s->clip.y) y0 = s->clip.y;
    if (y1 > s->clip.y + s->clip.h) y1 = s->clip.y + s->clip.h;
    if (x1 - x0 <= 0 || x1 - x0 > 512)
        return;
    int cov[512];
    for (int y = y0; y < y1; y++) {
        for (int i = 0; i < x1 - x0; i++)
            cov[i] = 0;
        for (int k = 0; k < 4; k++) {
            float sy = (float)y + ((float)k + 0.5f) * 0.25f;
            float xs[VEC_POLY_MAX];
            int m = 0;
            for (int i = 0; i < n; i++) {
                int j = (i + 1) % n;
                float ay = xy[2 * i + 1], by = xy[2 * j + 1];
                if ((ay <= sy && by > sy) || (by <= sy && ay > sy)) {
                    float t = (sy - ay) / (by - ay);
                    float x = xy[2 * i] + t * (xy[2 * j] - xy[2 * i]);
                    int q = m++;
                    while (q > 0 && xs[q - 1] > x) { xs[q] = xs[q - 1]; q--; }
                    xs[q] = x;
                }
            }
            for (int i = 0; i + 1 < m; i += 2) {
                float xa = xs[i], xb = xs[i + 1];
                int ia = (int)floorf(xa), ib = (int)floorf(xb);
                if (ia < x0) { ia = x0; xa = (float)x0; }
                if (ib >= x1) { ib = x1 - 1; xb = (float)x1; }
                for (int px = ia; px <= ib && px < x1; px++) {
                    float l = xa > (float)px ? xa : (float)px;
                    float r = xb < (float)(px + 1) ? xb : (float)(px + 1);
                    if (r > l)
                        cov[px - x0] += (int)((r - l) * 64.0f);
                }
            }
        }
        for (int i = 0; i < x1 - x0; i++)
            if (cov[i] > 0)
                gfx_blend_pixel(s, x0 + i, y, col, cov[i] > 255 ? 255 : cov[i]);
    }
}

#endif
