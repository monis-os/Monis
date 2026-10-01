/* wl-demo: a tiny wl_shm Wayland client (WP-204 client 1). Animated gradient driven by frame
 * callbacks; a click draws a disc at the pointer, every key press appends a coloured square. */
#define _GNU_SOURCE
#include <math.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <unistd.h>
#include <wayland-client.h>
#include "xdg-shell-client-protocol.h"

static struct wl_compositor *comp; static struct wl_shm *shm; static struct xdg_wm_base *wm; static struct wl_seat *seat;
static struct wl_surface *surf; static struct xdg_surface *xs; static struct xdg_toplevel *tl;
static int W = 400, H = 300, cfg_w, cfg_h, running = 1, configured;
static int nkeys; static uint32_t keycol[64];
static struct { int x, y, r; uint32_t c; } discs[64]; static int ndiscs;
static struct wl_buffer *buf; static void *pool_data; static size_t pool_size;
static int ptr_x, ptr_y, frame_n; static int busy;

static void draw(uint32_t *px)
{
    for (int y = 0; y < H; y++)
        for (int x = 0; x < W; x++) {
            int r = (x * 255 / W + frame_n * 2) & 255, g = (y * 255 / H + frame_n) & 255, b = 160 + (int)(90 * sinf(frame_n * 0.05f + x * 0.01f));
            px[y * W + x] = 0xFF000000u | (uint32_t)r << 16 | (uint32_t)g << 8 | (uint32_t)b;
        }
    for (int i = 0; i < ndiscs; i++)
        for (int y = discs[i].y - discs[i].r; y <= discs[i].y + discs[i].r; y++)
            for (int x = discs[i].x - discs[i].r; x <= discs[i].x + discs[i].r; x++)
                if (x >= 0 && y >= 0 && x < W && y < H && (x - discs[i].x) * (x - discs[i].x) + (y - discs[i].y) * (y - discs[i].y) <= discs[i].r * discs[i].r)
                    px[y * W + x] = discs[i].c;
    for (int i = 0; i < nkeys; i++)
        for (int y = H - 30; y < H - 6; y++)
            for (int x = 8 + i * 28; x < 8 + i * 28 + 24 && x < W; x++) px[y * W + x] = keycol[i];
    for (int y = 0; y < 3; y++) for (int x = 0; x < W; x++) px[y * W + x] = 0xFFFFFFFFu;
}

static void buf_release(void *d, struct wl_buffer *b) { (void)d; (void)b; busy = 0; }
static const struct wl_buffer_listener buf_l = { buf_release };

static void make_buffer(void)
{
    if (buf) { wl_buffer_destroy(buf); munmap(pool_data, pool_size); }
    pool_size = (size_t)W * H * 4;
    int fd = memfd_create("wl-demo", 0);
    if (ftruncate(fd, (off_t)pool_size) < 0) { perror("ftruncate"); exit(1); }
    pool_data = mmap(NULL, pool_size, PROT_READ | PROT_WRITE, MAP_SHARED, fd, 0);
    if (pool_data == MAP_FAILED) { perror("mmap"); exit(1); }
    struct wl_shm_pool *pool = wl_shm_create_pool(shm, fd, (int)pool_size);
    buf = wl_shm_pool_create_buffer(pool, 0, W, H, W * 4, WL_SHM_FORMAT_ARGB8888);
    wl_shm_pool_destroy(pool);
    close(fd);
    wl_buffer_add_listener(buf, &buf_l, NULL);
    busy = 0;
}

static void frame_done(void *d, struct wl_callback *cb, uint32_t t);
static const struct wl_callback_listener frame_l = { frame_done };
static void redraw(void)
{
    if (busy) return;
    frame_n++;
    draw(pool_data);
    wl_surface_attach(surf, buf, 0, 0);
    wl_surface_damage_buffer(surf, 0, 0, W, H);
    struct wl_callback *cb = wl_surface_frame(surf);
    wl_callback_add_listener(cb, &frame_l, NULL);
    wl_surface_commit(surf);
    busy = 1;
}
static void frame_done(void *d, struct wl_callback *cb, uint32_t t) { (void)d; (void)t; wl_callback_destroy(cb); busy = 0; redraw(); }

static void xs_configure(void *d, struct xdg_surface *x, uint32_t serial)
{
    (void)d;
    xdg_surface_ack_configure(x, serial);
    if (cfg_w > 0 && cfg_h > 0 && (cfg_w != W || cfg_h != H)) { W = cfg_w; H = cfg_h; make_buffer(); }
    if (!configured) { configured = 1; redraw(); }
    else if (!busy) redraw();
}
static const struct xdg_surface_listener xs_l = { xs_configure };
static void tl_configure(void *d, struct xdg_toplevel *t, int32_t w, int32_t h, struct wl_array *s) { (void)d; (void)t; (void)s; cfg_w = w; cfg_h = h; }
static void tl_close(void *d, struct xdg_toplevel *t) { (void)d; (void)t; running = 0; }
static const struct xdg_toplevel_listener tl_l = { tl_configure, tl_close };
static void wm_ping(void *d, struct xdg_wm_base *w, uint32_t s) { (void)d; xdg_wm_base_pong(w, s); }
static const struct xdg_wm_base_listener wm_l = { wm_ping };

static void p_enter(void *d, struct wl_pointer *p, uint32_t s, struct wl_surface *sf, wl_fixed_t x, wl_fixed_t y) { (void)d; (void)p; (void)s; (void)sf; ptr_x = wl_fixed_to_int(x); ptr_y = wl_fixed_to_int(y); }
static void p_leave(void *d, struct wl_pointer *p, uint32_t s, struct wl_surface *sf) { (void)d; (void)p; (void)s; (void)sf; }
static void p_motion(void *d, struct wl_pointer *p, uint32_t t, wl_fixed_t x, wl_fixed_t y) { (void)d; (void)p; (void)t; ptr_x = wl_fixed_to_int(x); ptr_y = wl_fixed_to_int(y); }
static void p_button(void *d, struct wl_pointer *p, uint32_t s, uint32_t t, uint32_t b, uint32_t st)
{
    (void)d; (void)p; (void)s; (void)t;
    if (st == WL_POINTER_BUTTON_STATE_PRESSED && ndiscs < 64) {
        discs[ndiscs].x = ptr_x; discs[ndiscs].y = ptr_y; discs[ndiscs].r = 14;
        discs[ndiscs].c = b == 0x110 ? 0xFFFF2020u : 0xFF20FF20u; ndiscs++;
    }
}
static void p_axis(void *d, struct wl_pointer *p, uint32_t t, uint32_t a, wl_fixed_t v) { (void)d; (void)p; (void)t; (void)a; (void)v; }
static void p_nop1(void *d, struct wl_pointer *p) { (void)d; (void)p; }
static void p_src(void *d, struct wl_pointer *p, uint32_t s) { (void)d; (void)p; (void)s; }
static void p_stop(void *d, struct wl_pointer *p, uint32_t t, uint32_t a) { (void)d; (void)p; (void)t; (void)a; }
static void p_disc(void *d, struct wl_pointer *p, uint32_t a, int32_t v) { (void)d; (void)p; (void)a; (void)v; }
static const struct wl_pointer_listener p_l = { p_enter, p_leave, p_motion, p_button, p_axis, p_nop1, p_src, p_stop, p_disc };

static void k_keymap(void *d, struct wl_keyboard *k, uint32_t f, int fd, uint32_t sz) { (void)d; (void)k; (void)f; (void)sz; close(fd); }
static void k_enter(void *d, struct wl_keyboard *k, uint32_t s, struct wl_surface *sf, struct wl_array *a) { (void)d; (void)k; (void)s; (void)sf; (void)a; }
static void k_leave(void *d, struct wl_keyboard *k, uint32_t s, struct wl_surface *sf) { (void)d; (void)k; (void)s; (void)sf; }
static void k_key(void *d, struct wl_keyboard *k, uint32_t s, uint32_t t, uint32_t key, uint32_t st)
{
    (void)d; (void)k; (void)s; (void)t;
    if (st == WL_KEYBOARD_KEY_STATE_PRESSED) {
        if (nkeys >= 24) nkeys = 0;
        keycol[nkeys++] = 0xFF000000u | (key * 2654435761u & 0xFFFFFF) | 0x404040;
    }
}
static void k_mod(void *d, struct wl_keyboard *k, uint32_t s, uint32_t a, uint32_t b, uint32_t c, uint32_t g) { (void)d; (void)k; (void)s; (void)a; (void)b; (void)c; (void)g; }
static void k_rep(void *d, struct wl_keyboard *k, int32_t r, int32_t dl) { (void)d; (void)k; (void)r; (void)dl; }
static const struct wl_keyboard_listener k_l = { k_keymap, k_enter, k_leave, k_key, k_mod, k_rep };

static void seat_caps(void *d, struct wl_seat *s, uint32_t caps)
{
    (void)d;
    if (caps & WL_SEAT_CAPABILITY_POINTER) wl_pointer_add_listener(wl_seat_get_pointer(s), &p_l, NULL);
    if (caps & WL_SEAT_CAPABILITY_KEYBOARD) wl_keyboard_add_listener(wl_seat_get_keyboard(s), &k_l, NULL);
}
static void seat_name(void *d, struct wl_seat *s, const char *n) { (void)d; (void)s; (void)n; }
static const struct wl_seat_listener seat_l = { seat_caps, seat_name };

static void reg_global(void *d, struct wl_registry *r, uint32_t name, const char *iface, uint32_t v)
{
    (void)d;
    if (!strcmp(iface, "wl_compositor")) comp = wl_registry_bind(r, name, &wl_compositor_interface, 4);
    else if (!strcmp(iface, "wl_shm")) shm = wl_registry_bind(r, name, &wl_shm_interface, 1);
    else if (!strcmp(iface, "xdg_wm_base")) wm = wl_registry_bind(r, name, &xdg_wm_base_interface, 1);
    else if (!strcmp(iface, "wl_seat")) { seat = wl_registry_bind(r, name, &wl_seat_interface, v < 5 ? v : 5); wl_seat_add_listener(seat, &seat_l, NULL); }
}
static void reg_remove(void *d, struct wl_registry *r, uint32_t n) { (void)d; (void)r; (void)n; }
static const struct wl_registry_listener reg_l = { reg_global, reg_remove };

int main(void)
{
    struct wl_display *dpy = wl_display_connect(NULL);
    if (!dpy) { fprintf(stderr, "wl-demo: cannot connect to the Wayland display\n"); return 1; }
    struct wl_registry *reg = wl_display_get_registry(dpy);
    wl_registry_add_listener(reg, &reg_l, NULL);
    wl_display_roundtrip(dpy);
    wl_display_roundtrip(dpy);
    if (!comp || !shm || !wm) { fprintf(stderr, "wl-demo: missing globals\n"); return 1; }
    xdg_wm_base_add_listener(wm, &wm_l, NULL);
    surf = wl_compositor_create_surface(comp);
    xs = xdg_wm_base_get_xdg_surface(wm, surf);
    xdg_surface_add_listener(xs, &xs_l, NULL);
    tl = xdg_surface_get_toplevel(xs);
    xdg_toplevel_add_listener(tl, &tl_l, NULL);
    xdg_toplevel_set_title(tl, "wl-demo");
    xdg_toplevel_set_app_id(tl, "wl-demo");
    make_buffer();
    wl_surface_commit(surf);
    int limit = getenv("WL_DEMO_FRAMES") ? atoi(getenv("WL_DEMO_FRAMES")) : 0;
    while (running && wl_display_dispatch(dpy) != -1)
        if (limit && frame_n >= limit) break;
    fprintf(stderr, "wl-demo: done, %d frames, %d discs, %d keys\n", frame_n, ndiscs, nkeys);
    return 0;
}
