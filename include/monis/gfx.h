/* Monis graphics: 32-bit surfaces, anti-aliased shapes and text, icons.
 * Shared by the kernel desktop and GUI programs. */
#ifndef MONIS_GFX_H
#define MONIS_GFX_H

#include <stdint.h>
#include <stdbool.h>
#include <stddef.h>

struct rect {
    int x, y, w, h;
};

/* 0x00RRGGBB pixels; all drawing is clipped to `clip` */
struct surface {
    uint32_t *px;
    int w, h, stride;
    struct rect clip;
};

/* 0xAARRGGBB pixels with straight alpha; (hx, hy) is a cursor's hotspot */
struct image {
    int w, h, hx, hy;
    const uint32_t *px;
};

struct glyph {
    uint32_t off;
    uint8_t w, h;
    int8_t bx, by;              /* offset from the pen position / line top */
    uint8_t adv;
};

/* Anti-aliased font, indexed by code page 437 byte for glyphs 0..255.
 * Extended (UTF-8 capable) fonts additionally carry `nglyphs` > 256 glyphs
 * and a sorted `extra` table of the Unicode code points for glyph indices
 * 256.. (see utf8_next / text_draw_utf8). CP437-only fonts have
 * nglyphs == 256 and extra == NULL. */
struct font {
    int size, ascent, descent, line_h;
    const struct glyph *glyphs;
    const uint8_t *bits;
    int nglyphs;
    const uint32_t *extra;
};

enum {
    ICON_TERMINAL, ICON_MONITOR, ICON_EDITOR, ICON_CALC, ICON_SNAKE, ICON_INFO, ICON_LOGO,
    ICON_REBOOT, ICON_POWER, ICON_FILES, ICON_SETTINGS, ICON_BROWSER, ICON_FOLDER, ICON_FILE,
    ICON_FILE_TEXT, ICON_APP, ICON_USER, ICON_NETWORK,
    ICON_SEARCH, ICON_CLOSE, ICON_MINIMISE, ICON_MAXIMISE,
    ICON_WIFI0, ICON_WIFI1, ICON_WIFI2, ICON_WIFI3,
    ICON_BATTERY, ICON_VOLUME, ICON_MOON, ICON_BACK, ICON_FORWARD, ICON_RELOAD, ICON_HOME, ICON_PLUS,
    ICON_DOWNLOAD, ICON_IMAGE, ICON_MUSIC, ICON_TRASH, ICON_PALETTE, ICON_APPS, ICON_CLOCK,
    ICON_ACCESS, ICON_DISPLAY, ICON_LIST, ICON_TILES, ICON_UP, ICON_CHIP, ICON_CHECK, ICON_SORT,
    ICON_MINES, ICON_CARDS, ICON_TILES2048, ICON_BLUETOOTH, ICON_PLANE,
    ICON_COUNT
};
/* Historical slot names: actual rendered pixel sizes are 28/24/20/16 (the
 * Rail spec's rail/command-bar sizes), see scripts/gen_icons.py SIZES. */
enum { ICON_48, ICON_40, ICON_32, ICON_16 };
enum { CURSOR_ARROW, CURSOR_RESIZE_H, CURSOR_RESIZE_V, CURSOR_RESIZE_NWSE, CURSOR_RESIZE_NESW,
       CURSOR_TEXT, CURSOR_HAND, CURSOR_MOVE, CURSOR_WAIT, CURSOR_COUNT };

#define CORNER_TL  1
#define CORNER_TR  2
#define CORNER_BL  4
#define CORNER_BR  8
#define CORNER_ALL 15

extern const struct image icons[ICON_COUNT][4];  /* indexed by ICON_48/ICON_40/ICON_32/ICON_16 */
/* WP-232: colour app icons (28/24/20/16 like icons[]) looked up by Wayland app id */
struct app_icon { const char *id; struct image img[4]; };
extern const struct app_icon app_icons[];
extern const int app_icons_n;
extern const struct image cursors[CURSOR_COUNT];
extern const struct image cursor_wait_frames[8];   /* spinner animation, 8 frames */
extern const struct font font_ui, font_ui_bold, font_title, font_large, font_huge, font_mono;
extern const struct font font_caps, font_section, font_clock;         /* Inter: 11 caps, 20 section, 72 lock clock */
/* kernel-only big Inter faces (build/gen/bigfonts.c): digit/ASCII subsets for the desktop and lock-screen clock and date */
extern const struct font font_big102, font_big75, font_big54, font_date30, font_date22, font_date20;
extern const struct font font_jbm11, font_jbm13, font_jbm15;         /* JetBrains Mono: rail time/day, numeric UI */
/* Extended UTF-8 web fonts (build/gen/webfonts.c, libgui.a only -- the
 * kernel does not link them). */
extern const struct font font_text, font_text_bold, font_text_italic, font_text_mono;
extern const struct font font_h1, font_h2, font_h3;
extern const uint8_t font8x16[256][16];

/* rectangles and colors */
struct rect rect_intersect(struct rect a, struct rect b);
struct rect rect_union(struct rect a, struct rect b);
struct rect rect_inset(struct rect r, int d);
bool rect_empty(struct rect r);
bool rect_contains(struct rect r, int x, int y);
uint32_t rgb_mix(uint32_t a, uint32_t b, int t);            /* t = 0..255 */

/* basic shapes (alpha = 0..255) */
void gfx_pixel(struct surface *s, int x, int y, uint32_t c);
void gfx_blend_pixel(struct surface *s, int x, int y, uint32_t c, int alpha);
void gfx_fill(struct surface *s, int x, int y, int w, int h, uint32_t c);
void gfx_blend(struct surface *s, int x, int y, int w, int h, uint32_t c, int alpha);
void gfx_frame(struct surface *s, int x, int y, int w, int h, uint32_t c);
void gfx_vgradient(struct surface *s, int x, int y, int w, int h, uint32_t top, uint32_t bottom);
void gfx_round_rect(struct surface *s, int x, int y, int w, int h, int r, uint32_t c);
void gfx_circle(struct surface *s, int cx, int cy, int r, uint32_t c);
void gfx_copy(struct surface *dst, int dx, int dy, const struct surface *src);

/* anti-aliased shapes */
void gfx_rrect(struct surface *s, int x, int y, int w, int h, int r, uint32_t c, int alpha);
void gfx_rrect_ex(struct surface *s, int x, int y, int w, int h, int r, uint32_t top, uint32_t bottom,
                  int alpha, int corners);
void gfx_rrect_outline(struct surface *s, int x, int y, int w, int h, int r, uint32_t c, int alpha);
void gfx_circle_aa(struct surface *s, int cx, int cy, int r, uint32_t c, int alpha);
void gfx_line_aa(struct surface *s, int x0, int y0, int x1, int y1, uint32_t c, int alpha);
/* WP-232: sub-pixel shapes (coordinates in 1/8 px) and the LumOS logo (200x200 viewBox) */
void gfx_disc8(struct surface *s, int cx8, int cy8, int r8, uint32_t c, int alpha);
void gfx_capsule8(struct surface *s, int x0, int y0, int x1, int y1, int w8, uint32_t c, int alpha);
void gfx_lumos_logo(struct surface *s, int cx8, int cy8, int size8, int core_q8, const int *dot_q8,
                    int dot_alpha, int alpha);
#define LOGO_ICON_Q8 614                      /* core scale 2.4: the rail/icon version */
void gfx_shadow(struct surface *s, int x, int y, int w, int h, int r, int size, int alpha);
void gfx_image(struct surface *s, int x, int y, const struct image *img, int alpha);
void gfx_image_tint(struct surface *s, int x, int y, const struct image *img, uint32_t tint, int alpha);
void gfx_copy_rounded(struct surface *dst, int x, int y, const struct surface *src, int r, int corners);
void gfx_blend_surface(struct surface *dst, int x, int y, const struct surface *src, int alpha, int r);

/* anti-aliased text; y is the top of the line */
int text_width(const struct font *f, const char *s);
int text_draw(struct surface *s, int x, int y, const struct font *f, const char *str, uint32_t c);
int text_draw_a(struct surface *s, int x, int y, const struct font *f, const char *str, uint32_t c, int alpha);
int text_draw_title_utf8(struct surface *s, int x, int y, int maxw, const struct font *f, const char *str, uint32_t c);
int text_draw_fit(struct surface *s, int x, int y, int maxw, const struct font *f, const char *str, uint32_t c);
void text_draw_center(struct surface *s, struct rect r, const struct font *f, const char *str, uint32_t c);
void text_glyph(struct surface *s, int x, int y, const struct font *f, uint8_t ch, uint32_t c);

/* UTF-8 text (extended fonts resolve non-CP437 code points via f->extra;
 * any font can be used, but only extended fonts have glyphs past ASCII/CP437). */
int utf8_next(const char *s, int n, uint32_t *cp);   /* one UTF-8 sequence from s (n >= 1 bytes
                                                       * available); returns bytes consumed (>= 1);
                                                       * invalid/truncated -> consumes 1 byte, yields U+FFFD */
int cp437_from_cp(uint32_t cp);                     /* terminal: CP437 glyph byte for a code point, 0 if none */
int text_width_utf8(const struct font *f, const char *s, int n);    /* n < 0: NUL-terminated */
int text_draw_utf8(struct surface *s, int x, int y, const struct font *f, const char *str, int n,
                    uint32_t c);                     /* y = line top; returns x after the text */

/* the 8x16 VGA font (terminal box drawing, fallback text) */
void gfx_char(struct surface *s, int x, int y, uint8_t ch, uint32_t fg, uint32_t bg);
void gfx_char_t(struct surface *s, int x, int y, uint8_t ch, uint32_t fg, int scale, int alpha);
int gfx_text(struct surface *s, int x, int y, const char *str, uint32_t fg);
int gfx_text_shadow(struct surface *s, int x, int y, const char *str, uint32_t fg);

#endif
