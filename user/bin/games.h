/* user/bin/games.h - helpers shared by the built-in games (Mines, Solitaire, 2048).
 * Header-only on purpose: every game stays one self-contained program on libgui.
 * Look: docs/design/rail.md (graphite surfaces, one amber accent, Inter text). */
#ifndef GAMES_H
#define GAMES_H

#include <gui.h>
#include <monis.h>
#include <string.h>
#include <stdlib.h>
#include <stdio.h>
#include <unistd.h>
#include <fcntl.h>
#include <math.h>
#include <sys/stat.h>
#include <monis.h>

/* Sound hooks. TODO(WP-228): when libc grows sound_play(), call it here behind a
 * check. The games never build their own audio. */
enum { SND_REVEAL = 1, SND_FLAG, SND_WIN, SND_LOSE, SND_MOVE, SND_MERGE };
static inline void game_sound(int ev)   /* WP-228: Rail system sounds */
{
    sound_play(ev == SND_WIN ? "wifi" : ev == SND_LOSE ? "error" : "tick");
}

/* ---- palette shortcuts (Rail tokens) ---- */
#define G_BG       THEME_SURFACE_WINDOW
#define G_RAISED   THEME_SURFACE_RAISED
#define G_RAIL     THEME_SURFACE_RAIL
#define G_LINE     THEME_LINE
#define G_TEXT_HI  THEME_TEXT_HI
#define G_TEXT     THEME_TEXT
#define G_DIM      THEME_TEXT_DIM
#define G_FAINT    THEME_TEXT_FAINT
#define G_ACCENT   THEME_ACCENT

/* ---- persistence: /home/.games/<name>, a line of integers ---- */
#define GAMES_DIR "/home/.games"

static inline int games_load(const char *name, int *v, int n)
{
    char path[64], buf[128];
    snprintf(path, sizeof path, GAMES_DIR "/%s", name);
    int fd = open(path, O_RDONLY);
    if (fd < 0)
        return 0;
    int len = (int)read(fd, buf, sizeof buf - 1);
    close(fd);
    if (len <= 0)
        return 0;
    buf[len] = 0;
    int got = 0;
    const char *p = buf;
    while (got < n && *p) {
        while (*p == ' ' || *p == '\n')
            p++;
        if (!*p)
            break;
        int neg = 0, x = 0;
        if (*p == '-') { neg = 1; p++; }
        while (*p >= '0' && *p <= '9')
            x = x * 10 + (*p++ - '0');
        v[got++] = neg ? -x : x;
    }
    return got;
}

static inline void games_save(const char *name, const int *v, int n)
{
    char path[64], buf[128];
    mkdir(GAMES_DIR, 0777);
    snprintf(path, sizeof path, GAMES_DIR "/%s", name);
    int len = 0;
    for (int i = 0; i < n && len < (int)sizeof buf - 12; i++)
        len += snprintf(buf + len, sizeof buf - (size_t)len, "%d%c", v[i], i + 1 < n ? ' ' : '\n');
    int fd = open(path, O_WRONLY | O_CREAT | O_TRUNC, 0644);
    if (fd < 0)
        return;
    if (write(fd, buf, (size_t)len) < 0) { /* best effort */ }
    close(fd);
}

/* ---- tiny xorshift RNG (seeded from the clock) ---- */
static uint32_t g_rng = 2463534242u;
static inline void g_seed(void)
{
    g_rng ^= (uint32_t)uptime_ms() * 2654435761u;
    struct rtc_time tm;
    int64_t t = gettime(&tm);
    g_rng ^= (uint32_t)t * 40503u;
    if (!g_rng)
        g_rng = 1;
}
static inline uint32_t g_rand(void)
{
    g_rng ^= g_rng << 13;
    g_rng ^= g_rng >> 17;
    g_rng ^= g_rng << 5;
    return g_rng;
}

static inline int g_min(int a, int b) { return a < b ? a : b; }
static inline int g_max(int a, int b) { return a > b ? a : b; }
static inline int g_clamp(int v, int lo, int hi) { return v < lo ? lo : v > hi ? hi : v; }
static inline bool g_in(struct rect r, int x, int y) { return x >= r.x && y >= r.y && x < r.x + r.w && y < r.y + r.h; }

/* ease-out cubic, t and result in 0..1000 */
static inline int g_ease(int t)
{
    if (t <= 0) return 0;
    if (t >= 1000) return 1000;
    int u = 1000 - t;
    return 1000 - (u * u / 1000) * u / 1000;
}

/* ---- cursor shape, sent only when it changes ---- */
static inline void g_cursor(struct window *w, int *cur, int shape)
{
    if (*cur != shape) {
        *cur = shape;
        sys_win_ctl(w->id, WINCTL_CURSOR, (unsigned long)shape);
    }
}

/* ---- text ---- */
static inline void g_text_right(struct surface *s, int xr, int y, const struct font *f, const char *str, uint32_t c)
{
    text_draw(s, xr - text_width(f, str), y, f, str, c);
}

/* ---- controls (hand-rolled so the games can drain events and redraw once) ---- */
static inline void g_button(struct surface *s, struct rect r, const char *label, bool hover, bool primary, bool enabled)
{
    uint32_t bg = primary ? G_ACCENT : G_RAISED;
    if (!enabled)
        bg = G_RAISED;
    else if (hover)
        bg = rgb_mix(bg, 0xFFFFFF, primary ? 28 : 16);
    gfx_rrect(s, r.x, r.y, r.w, r.h, THEME_RADIUS_CONTROL, bg, enabled ? 255 : 150);
    if (!primary)
        gfx_rrect_outline(s, r.x, r.y, r.w, r.h, THEME_RADIUS_CONTROL, G_LINE, 255);
    text_draw_center(s, r, &font_ui, label, !enabled ? G_FAINT : primary ? THEME_ACCENT_INK : G_TEXT);
}

/* a segmented choice chip: active = accent.soft with a hi label */
static inline void g_chip(struct surface *s, struct rect r, const char *label, bool active, bool hover)
{
    if (active) {
        gfx_rrect(s, r.x, r.y, r.w, r.h, r.h / 2, G_ACCENT, THEME_ACCENT_SOFT_A + 14);
        gfx_rrect_outline(s, r.x, r.y, r.w, r.h, r.h / 2, G_ACCENT, 150);
    } else if (hover) {
        gfx_rrect(s, r.x, r.y, r.w, r.h, r.h / 2, G_RAISED, 255);
    }
    text_draw_center(s, r, &font_ui, label, active ? G_TEXT_HI : hover ? G_TEXT : G_DIM);
}

/* ---- anti-aliased convex/concave polygon fill (even-odd), 4 sub-rows per pixel ---- */
#define G_POLY_MAX 64
static inline void g_fill_poly(struct surface *s, const float *xy, int n, uint32_t col)
{
    if (n < 3 || n > G_POLY_MAX)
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
            float xs[G_POLY_MAX];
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

/* ---- suit glyphs as vector shapes; r is the half extent in pixels ---- */
enum { SUIT_SPADE, SUIT_HEART, SUIT_DIAMOND, SUIT_CLUB };

static inline void g_suit(struct surface *s, int suit, int cx, int cy, int r, uint32_t col)
{
    float pts[G_POLY_MAX * 2];
    static float hx[28], hy[28];
    static bool ready;
    if (!ready) {
        for (int i = 0; i < 28; i++) {
            double t = 6.283185307 * i / 28.0;
            double sn = sin(t);
            hx[i] = (float)(sn * sn * sn);
            hy[i] = (float)(-(13.0 * cos(t) - 5.0 * cos(2 * t) - 2.0 * cos(3 * t) - cos(4 * t) + 2.5) / 17.0);
        }
        ready = true;
    }
    float k = (float)r;
    switch (suit) {
    case SUIT_DIAMOND: {
        float d[8] = { 0, -1.0f, 0.72f, 0, 0, 1.0f, -0.72f, 0 };
        for (int i = 0; i < 4; i++) { pts[2 * i] = cx + d[2 * i] * k; pts[2 * i + 1] = cy + d[2 * i + 1] * k; }
        g_fill_poly(s, pts, 4, col);
        break;
    }
    case SUIT_HEART:
        for (int i = 0; i < 28; i++) { pts[2 * i] = cx + hx[i] * k * 1.05f; pts[2 * i + 1] = cy + hy[i] * k * 1.1f; }
        g_fill_poly(s, pts, 28, col);
        break;
    case SUIT_SPADE: {
        for (int i = 0; i < 28; i++) { pts[2 * i] = cx + hx[i] * k * 1.0f; pts[2 * i + 1] = cy - hy[i] * k * 1.0f - 0.12f * k; }
        g_fill_poly(s, pts, 28, col);
        float st[8] = { -0.1f, 0.25f, -0.4f, 0.95f, 0.4f, 0.95f, 0.1f, 0.25f };
        for (int i = 0; i < 4; i++) { pts[2 * i] = cx + st[2 * i] * k; pts[2 * i + 1] = cy + st[2 * i + 1] * k; }
        g_fill_poly(s, pts, 4, col);
        break;
    }
    default: {
        int cr = (int)(k * 0.38f + 0.5f);
        gfx_circle_aa(s, cx, cy - (int)(k * 0.42f), cr, col, 255);
        gfx_circle_aa(s, cx - (int)(k * 0.44f), cy + (int)(k * 0.18f), cr, col, 255);
        gfx_circle_aa(s, cx + (int)(k * 0.44f), cy + (int)(k * 0.18f), cr, col, 255);
        gfx_circle_aa(s, cx, cy + (int)(k * 0.05f), (int)(k * 0.3f + 0.5f), col, 255);
        float st[8] = { -0.1f, 0.2f, -0.4f, 0.95f, 0.4f, 0.95f, 0.1f, 0.2f };
        for (int i = 0; i < 4; i++) { pts[2 * i] = cx + st[2 * i] * k; pts[2 * i + 1] = cy + st[2 * i + 1] * k; }
        g_fill_poly(s, pts, 4, col);
        break;
    }
    }
}

/* ---- event pump: block (or time out), then drain everything queued, then draw once ----
 * returns 0 when the window is closed. */
static inline int g_pump(struct window *w, int timeout_ms, void (*fn)(const struct win_event *))
{
    struct win_event ev;
    int r = win_wait(w, &ev, timeout_ms);
    if (r < 0)
        return 0;
    while (r > 0) {
        if (ev.type == WEV_CLOSE)
            return 0;
        fn(&ev);
        r = win_wait(w, &ev, 0);
        if (r < 0)
            return 0;
    }
    return 1;
}

static inline void g_min_size(struct window *w, int mw, int mh)
{
    sys_win_ctl(w->id, WINCTL_SET_MIN, ((unsigned long)mw << 16) | (unsigned long)mh);
}

/* Debug aids (forced win/lose states for screenshots) exist only when
 * GAMES_DEBUG is defined, which the build never does. */

#endif
