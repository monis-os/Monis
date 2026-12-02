#pragma once
#include "types.h"
#include <monis/gfx.h>

extern const uint32_t term_palette[16];

/* fb.c: the linear framebuffer handed over by GRUB */
bool fb_early_init(void);                    /* true if a usable RGB framebuffer exists */
void fb_init(void);                          /* after paging: write-combining map + back buffer */
bool fb_present(void);
int fb_width(void);
int fb_height(void);
int fb_bpp(void);
struct surface *fb_backbuffer(void);
bool pat_init_cpu(void);                     /* IA32_PAT: PA1 = write-combining; call on every CPU */
void fb_bench(void);                         /* boot: framebuffer throughput + MTRR WC fallback */
extern bool fb_tune_old;
void fb_blit(struct rect r);                 /* back buffer -> screen */
void fb_blit_src(const uint32_t *src_base, int src_stride, int sx, int sy, struct rect dst); /* direct WC blit -> screen */
void fb_blit_src_scaled(const uint32_t *src_base, int src_stride, int sx, int sy, int sw, int sh, int dx, int dy, int scale); /* 2x/3x integer WC upscale -> screen */
void fb_set_brightness(int b);               /* 200..1000 display brightness scaling */
int  fb_get_brightness(void);
void fb_set_night_light(bool on);            /* warm amber color temperature filter */
bool fb_get_night_light(void);
int fb_get_brightness(void);
void fb_fill_front(int x, int y, int w, int h, uint32_t rgb);
void fb_glyph_front(int x, int y, uint8_t ch, uint32_t fg, uint32_t bg);
int fb_set_resolution(int new_w, int new_h); /* WP-305: runtime display resolution switch */
