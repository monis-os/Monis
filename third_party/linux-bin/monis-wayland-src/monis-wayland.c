/* monis-wayland: a Wayland server (libwayland-server, MIT) for the Monis desktop.
 *
 * A Linux program that owns Monis windows through the private bridge syscalls
 * 0x4D00+n (kernel/linux/linux_ext.c; only this binary may use them). Each
 * xdg_toplevel is one Monis window (the Rail chrome frames it); wl_surface
 * commits are copied out of the client's wl_shm buffer and handed to
 * WIN_PRESENT; Monis window events become wl_pointer / wl_keyboard events.
 * xdg_popup surfaces (menus) are composited into their parent's window.
 * Build: build.sh in this directory. -DHOST_FAKE builds a variant for the WSL
 * host whose "windows" are PPM dumps and whose input comes from $MW_SCRIPT. */
#define _GNU_SOURCE
#include <errno.h>
#include <fcntl.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <sys/stat.h>
#include <sys/syscall.h>
#include <time.h>
#include <unistd.h>
#include <wayland-server.h>
#include "xdg-shell-server-protocol.h"
#include "xdg-decoration-unstable-v1-server-protocol.h"
#include "server-decoration-server-protocol.h"
#include "keymap_us.h"
#define KEYMAP_SIZE (sizeof keymap_text - 1)   /* text + one NUL */

/* ---- Monis window ABI (include/monis/abi.h) ---- */
#define WIN_RESIZABLE 0x1
#define WIN_BORDERLESS 0x2
struct win_desc { int32_t w, h; uint32_t flags; int32_t icon; char title[48]; };
struct win_blit { const uint32_t *pixels; int32_t stride; int32_t x, y, w, h; };
struct win_event { uint32_t type; int32_t x, y; uint32_t buttons; int32_t key; uint32_t mods; int32_t w, h; };
#define WEV_KEY 1
#define WEV_MOUSE_MOVE 2
#define WEV_MOUSE_DOWN 3
#define WEV_MOUSE_UP 4
#define WEV_WHEEL 5
#define WEV_RESIZE 6
#define WEV_CLOSE 7
#define WEV_FOCUS 8
#define WK_UP 0x101
#define WK_DOWN 0x102
#define WK_LEFT 0x103
#define WK_RIGHT 0x104
#define WK_HOME 0x105
#define WK_END 0x106
#define WK_PGUP 0x107
#define WK_PGDN 0x108
#define WK_DELETE 0x109
#define WK_INSERT 0x10A
#define MOD_SHIFT 1
#define MOD_CTRL 2
#define MOD_ALT 4
#define WINCTL_SET_TITLE 1
#define WINCTL_CLOSE 2
#define WINCTL_SCREEN 3
#define WINCTL_SET_APP_ID 10
#define WINCTL_BORDERLESS 11
#define WINCTL_MOVE 12
#define WINCTL_RESIZE 13
#define WINCTL_MAXIMIZE 14
#define WINCTL_MINIMIZE 15
#define WSTATE_MAXIMIZED 1
#define WSTATE_TILED_L 2
#define WSTATE_TILED_R 4

#ifndef HOST_FAKE
static long br(long n, long a, long b, long c) { return syscall(0x4D00 + n, a, b, c); }
static int win_create(struct win_desc *d) { return (int)br(0, (long)d, 0, 0); }
static int win_present(int id, struct win_blit *b) { return (int)br(1, id, (long)b, 0); }
static int win_event(int id, struct win_event *e, int ms) { return (int)br(2, id, (long)e, ms); }
static int win_ctl(int id, int op, long arg) { return (int)br(3, id, op, arg); }
#else
/* ---- host fake: PPM dumps + scripted input ---- */
static struct { int w, h; uint32_t *px; int n; } fwin[16];
static int fnext = 1;
static int win_create(struct win_desc *d)
{
    int id = fnext++;
    fwin[id].w = d->w; fwin[id].h = d->h;
    fwin[id].px = calloc((size_t)d->w * d->h, 4);
    fprintf(stderr, "fake: win_create %d %dx%d '%s'\n", id, d->w, d->h, d->title);
    return id;
}
static void fake_dump(int id)
{
    char p[64];
    snprintf(p, sizeof p, "/tmp/mw_win%d.ppm", id);
    FILE *f = fopen(p, "wb");
    if (!f) return;
    fprintf(f, "P6\n%d %d\n255\n", fwin[id].w, fwin[id].h);
    for (int i = 0; i < fwin[id].w * fwin[id].h; i++) {
        uint32_t v = fwin[id].px[i];
        fputc(v >> 16, f); fputc(v >> 8, f); fputc(v, f);
    }
    fclose(f);
}
static int win_present(int id, struct win_blit *b)
{
    for (int y = b->y; y < b->y + b->h && y < fwin[id].h; y++)
        for (int x = b->x; x < b->x + b->w && x < fwin[id].w; x++)
            fwin[id].px[y * fwin[id].w + x] = b->pixels[y * b->stride + x];
    if (++fwin[id].n % 20 == 1) fake_dump(id);
    return 0;
}
static int win_ctl(int id, int op, long arg)
{
    if (op == WINCTL_SCREEN) return (1024 << 16) | 768;
    if (op == WINCTL_SET_TITLE) fprintf(stderr, "fake: title %d '%s'\n", id, (char *)arg);
    if (op == WINCTL_CLOSE) { fake_dump(id); fprintf(stderr, "fake: close %d\n", id); }
    return 0;
}
static FILE *script;
static struct timespec t0;
static long next_at = -1;
static char next_line[128];
static long now_rel(void) { struct timespec t; clock_gettime(CLOCK_MONOTONIC, &t); return (t.tv_sec - t0.tv_sec) * 1000 + (t.tv_nsec - t0.tv_nsec) / 1000000; }
static int win_event(int id, struct win_event *e, int ms)
{
    (void)ms;
    if (!script) { const char *s = getenv("MW_SCRIPT"); script = s ? fopen(s, "r") : fopen("/dev/null", "r"); clock_gettime(CLOCK_MONOTONIC, &t0); }
    if (id != 1) return 0;
    if (next_at < 0) { if (!fgets(next_line, sizeof next_line, script)) return 0; next_at = atol(next_line); }
    if (now_rel() < next_at) return 0;
    char *p = strchr(next_line, ' ');
    char c = p ? p[1] : 0;
    int a = 0, b = 0, d = 0;
    if (p) sscanf(p + 2, "%d %d %d", &a, &b, &d);
    memset(e, 0, sizeof *e);
    switch (c) {
    case 'M': e->type = WEV_MOUSE_MOVE; e->x = a; e->y = b; break;
    case 'D': e->type = WEV_MOUSE_DOWN; e->x = a; e->y = b; e->buttons = 1; break;
    case 'U': e->type = WEV_MOUSE_UP; e->x = a; e->y = b; break;
    case 'K': e->type = WEV_KEY; e->key = a; e->mods = (uint32_t)b; break;
    case 'R': e->type = WEV_RESIZE; e->w = a; e->h = b; break;
    case 'C': e->type = WEV_CLOSE; break;
    case 'W': e->type = WEV_WHEEL; e->y = a; break;
    }
    (void)d;
    next_at = -1;
    return 1;
}
#endif

/* ---- helpers ---- */
static uint32_t now_ms(void)
{
    struct timespec t;
    clock_gettime(CLOCK_MONOTONIC, &t);
    return (uint32_t)(t.tv_sec * 1000 + t.tv_nsec / 1000000);
}
static int imin(int a, int b) { return a < b ? a : b; }
static int imax(int a, int b) { return a > b ? a : b; }
static void noop(void) {}

struct surface;
struct toplevel;
struct popup;

struct frame_cb { struct wl_list link; struct wl_resource *res; };

enum { ROLE_NONE, ROLE_TOPLEVEL, ROLE_POPUP, ROLE_SUB, ROLE_CURSOR };

struct surface {
    struct wl_resource *res;
    struct wl_client *client;
    struct wl_resource *pend_buf;
    bool pend_attached;
    struct wl_listener pend_buf_destroy;
    struct wl_list pend_frames;
    int dmg[4];                     /* pending damage x0,y0,x1,y1 (surface coords) */
    bool has_dmg;
    int role;
    struct wl_resource *xdg;        /* xdg_surface resource */
    bool xdg_cfg_sent;
    struct toplevel *tl;
    struct popup *pu;
    int kde_mode;                   /* org_kde_kwin_server_decoration request: 0 none yet, 1 server, 2 client/none */
    struct wl_resource *kde;
    uint32_t *base;                 /* persistent copy of the committed content */
    int bw, bh;
    int gx, gy, gw, gh;             /* xdg window geometry (excludes client-side shadows) */
    bool mapped;
    bool xrgb;                      /* buffer is XRGB8888: the alpha byte is undefined, treat as opaque */
    struct surface *sub_parent;     /* wl_subsurface parent (ROLE_SUB) */
    int sx, sy;                     /* position in the parent surface coordinates */
    struct surface *kids[16];       /* subsurfaces, bottom to top */
    int nkids;
};

struct toplevel {
    struct surface *s;
    struct wl_resource *res;
    int win;                        /* Monis window id, 0 before the first buffer */
    int w, h;                       /* Monis client size */
    char title[48];
    char app_id[48];
    uint32_t buttons;
    uint32_t close_at;              /* ms deadline after WEV_CLOSE, 0 = none */
    int deco_mode;                  /* zxdg_toplevel_decoration_v1 request: 0 none, 1 server, 2 client */
    struct wl_resource *deco;
    bool borderless;                /* the Monis window has no Rail title bar (client-side decorations) */
    uint32_t wstate;                /* WSTATE_* from the last WEV_RESIZE */
    struct wl_list popups;
    uint32_t *out;                  /* composed buffer when popups are present */
    int ow, oh;
    struct wl_list link;
};

struct popup {
    struct surface *s;
    struct wl_resource *res;
    struct toplevel *parent;
    int x, y, w, h;
    struct wl_list link;
};

struct positioner {
    int w, h, rx, ry, rw, rh, anchor, gravity, ox, oy;
};

struct seat_res { struct wl_resource *res; struct wl_list link; };

static struct {
    struct wl_display *dpy;
    struct wl_event_loop *loop;
    struct wl_event_source *timer;
    int sw, sh;
    uint32_t serial;
    struct wl_list toplevels;
    struct wl_list frames;
    struct wl_list ptrs, kbds, dds;
    struct surface *ptr_surf;       /* pointer focus (toplevel or popup surface) */
    struct toplevel *ptr_tl;
    struct surface *kbd_surf;
    uint32_t kbd_mods;
    int keymap_fd;
    int tick_n;
} S;

static uint32_t next_serial(void) { return ++S.serial; }

/* ---- keyboard translation ---- */
static const char ks_lo[] = "`1234567890-=qwertyuiop[]\\asdfghjkl;'zxcvbnm,./";
static const char ks_hi[] = "~!@#$%^&*()_+QWERTYUIOP{}|ASDFGHJKL:\"ZXCVBNM<>?";
static const uint8_t ks_code[] = { 41, 2,3,4,5,6,7,8,9,10,11, 12,13, 16,17,18,19,20,21,22,23,24,25,26,27,43,
                                   30,31,32,33,34,35,36,37,38,39,40, 44,45,46,47,48,49,50,51,52,53 };

/* Monis key (ASCII or WK_*) + mods -> evdev code and X modifier mask (shift 1, ctrl 4, alt 8). */
static int key_to_evdev(int key, uint32_t mods, uint32_t *xm)
{
    *xm = ((mods & MOD_SHIFT) ? 1u : 0) | ((mods & MOD_CTRL) ? 4u : 0) | ((mods & MOD_ALT) ? 8u : 0);
    switch (key) {
    case WK_UP: return 103;  case WK_DOWN: return 108; case WK_LEFT: return 105; case WK_RIGHT: return 106;
    case WK_HOME: return 102; case WK_END: return 107; case WK_PGUP: return 104; case WK_PGDN: return 109;
    case WK_DELETE: return 111; case WK_INSERT: return 110;
    case 8: case 127: return 14;
    case 9: return 15;
    case 10: case 13: return 28;
    case 27: return 1;
    case ' ': return 57;
    }
    if (key >= 1 && key <= 26) { *xm |= 4; return 0; }
    for (int i = 0; ks_lo[i]; i++) if (ks_lo[i] == key) return ks_code[i];
    for (int i = 0; ks_hi[i]; i++) if (ks_hi[i] == key) { *xm |= 1; return ks_code[i]; }
    return 0;
}

/* ---- seat plumbing ---- */
static struct wl_resource *first_client_surface_res(struct surface *s) { return s->res; }

#define FOR_CLIENT_RES(list, s, r) \
    for (struct seat_res *sr_ = wl_container_of((list)->next, sr_, link); \
         &sr_->link != (list) && ((r) = sr_->res, 1); sr_ = wl_container_of(sr_->link.next, sr_, link)) \
        if (wl_resource_get_client(r) == (s)->client)

static void ptr_frame(struct surface *s)
{
    struct wl_resource *r;
    FOR_CLIENT_RES(&S.ptrs, s, r)
        if (wl_resource_get_version(r) >= 5) wl_pointer_send_frame(r);
}

static void kbd_set_mods(struct surface *s, uint32_t m)
{
    S.kbd_mods = m;
    struct wl_resource *r;
    FOR_CLIENT_RES(&S.kbds, s, r) wl_keyboard_send_modifiers(r, next_serial(), m, 0, 0, 0);
}

static void selection_to_focus(void);
static void kbd_focus(struct surface *s)
{
    if (S.kbd_surf == s) return;
    if (S.kbd_surf) {
        struct wl_resource *r;
        struct surface *o = S.kbd_surf;
        FOR_CLIENT_RES(&S.kbds, o, r) wl_keyboard_send_leave(r, next_serial(), o->res);
    }
    S.kbd_surf = s;
    S.kbd_mods = 0;
    if (s) {
        struct wl_resource *r;
        struct wl_array keys;
        wl_array_init(&keys);
        FOR_CLIENT_RES(&S.kbds, s, r) {
            wl_keyboard_send_enter(r, next_serial(), s->res, &keys);
            wl_keyboard_send_modifiers(r, next_serial(), 0, 0, 0, 0);
        }
        wl_array_release(&keys);
        selection_to_focus();
    }
}

static void ptr_leave(void)
{
    if (!S.ptr_surf) return;
    struct surface *o = S.ptr_surf;
    struct wl_resource *r;
    FOR_CLIENT_RES(&S.ptrs, o, r) wl_pointer_send_leave(r, next_serial(), o->res);
    ptr_frame(o);
    S.ptr_surf = NULL;
}

static void ptr_to(struct surface *s, int x, int y)
{
    if (S.ptr_surf != s) {
        ptr_leave();
        S.ptr_surf = s;
        struct wl_resource *r;
        FOR_CLIENT_RES(&S.ptrs, s, r)
            wl_pointer_send_enter(r, next_serial(), s->res, wl_fixed_from_int(x), wl_fixed_from_int(y));
    }
    struct wl_resource *r;
    FOR_CLIENT_RES(&S.ptrs, s, r) wl_pointer_send_motion(r, now_ms(), wl_fixed_from_int(x), wl_fixed_from_int(y));
    ptr_frame(s);
}

/* ---- window / present ---- */
static bool tree_has_kids(struct surface *s)
{
    for (int i = 0; i < s->nkids; i++)
        if (s->kids[i]->mapped && s->kids[i]->base) return true;
    return false;
}

/* Blends `ks` (origin ox,oy in the root surface coords) into `out` (root size ow x oh) over the
 * rectangle x0,y0,x1,y1, then its own subsurfaces on top. */
static void blend_tree(uint32_t *out, int ow, int oh, struct surface *ks, int ox, int oy, int x0, int y0, int x1, int y1)
{
    if (ks->base && ks->mapped) {
        int ax0 = imax(imax(x0, ox), 0), ay0 = imax(imax(y0, oy), 0);
        int ax1 = imin(imin(x1, ox + ks->bw), ow), ay1 = imin(imin(y1, oy + ks->bh), oh);
        for (int j = ay0; j < ay1; j++)
            for (int i = ax0; i < ax1; i++) {
                uint32_t sp = ks->base[(j - oy) * ks->bw + (i - ox)], a = ks->xrgb ? 255 : sp >> 24;
                uint32_t *dp = &out[j * ow + i];
                if (a == 255) *dp = sp | 0xFF000000u;
                else if (a) {
                    uint32_t d = *dp, ia = 255 - a, o = 0;
                    for (int sh = 0; sh < 24; sh += 8)
                        o |= (uint32_t)imin(255, (int)((sp >> sh) & 255) + (int)((((d >> sh) & 255) * ia) / 255)) << sh;
                    *dp = o | 0xFF000000u;
                }
            }
    }
    for (int i = 0; i < ks->nkids; i++)
        blend_tree(out, ow, oh, ks->kids[i], ox + ks->kids[i]->sx, oy + ks->kids[i]->sy, x0, y0, x1, y1);
}

static void present_rect(struct toplevel *t, int x, int y, int w, int h)
{
    struct surface *s = t->s;
    if (!t->win || !s->base) return;
    int gx = s->gx, gy = s->gy;
    int gw = s->gw > 0 ? s->gw : s->bw, gh = s->gh > 0 ? s->gh : s->bh;
    int x1 = imin(imin(x + w, s->bw), gx + gw), y1 = imin(imin(y + h, s->bh), gy + gh);
    x = imax(imax(x, 0), gx); y = imax(imax(y, 0), gy);
    if (x1 <= x || y1 <= y) return;
    uint32_t *px = s->base;
    if (!wl_list_empty(&t->popups) || tree_has_kids(s)) {
        if (!t->out || t->ow != s->bw || t->oh != s->bh) {
            free(t->out);
            t->out = malloc((size_t)s->bw * s->bh * 4);
            t->ow = s->bw; t->oh = s->bh;
            if (!t->out) return;
            memcpy(t->out, s->base, (size_t)s->bw * s->bh * 4);
        }
        for (int j = y; j < y1; j++) memcpy(&t->out[j * s->bw + x], &s->base[j * s->bw + x], (size_t)(x1 - x) * 4);
        for (int i = 0; i < s->nkids; i++)
            blend_tree(t->out, s->bw, s->bh, s->kids[i], s->kids[i]->sx, s->kids[i]->sy, x, y, x1, y1);
        struct popup *p;
        wl_list_for_each(p, &t->popups, link) {
            struct surface *ps = p->s;
            if (!ps->base) continue;
            int ox = p->x - ps->gx, oy = p->y - ps->gy;      /* popup surface origin in the parent's surface coords */
            int ax0 = imax(x, ox), ay0 = imax(y, oy);
            int ax1 = imin(x1, ox + ps->bw), ay1 = imin(y1, oy + ps->bh);
            for (int j = ay0; j < ay1; j++)
                for (int i = ax0; i < ax1; i++) {
                    uint32_t sp = ps->base[(j - oy) * ps->bw + (i - ox)], a = sp >> 24;
                    uint32_t *dp = &t->out[j * s->bw + i];
                    if (a == 255) *dp = sp;
                    else if (a) {       /* premultiplied ARGB over the parent */
                        uint32_t d = *dp, ia = 255 - a, o = 0;
                        for (int sh = 0; sh < 24; sh += 8)
                            o |= (uint32_t)imin(255, (int)((sp >> sh) & 255) + (int)((((d >> sh) & 255) * ia) / 255)) << sh;
                        *dp = o | 0xFF000000u;
                    }
                }
        }
        px = t->out;
    }
    struct win_blit b = { px + (size_t)gy * s->bw + gx, s->bw, x - gx, y - gy, x1 - x, y1 - y };
    win_present(t->win, &b);
}

static void toplevel_set_title(struct toplevel *t)
{
    if (!t->win) return;
    const char *n = t->title[0] ? t->title : t->app_id[0] ? t->app_id : "Wayland";
    win_ctl(t->win, WINCTL_SET_TITLE, (long)n);
}

/* WP-227: does this toplevel draw its own title bar? Explicit requests win: client_side via
 * zxdg_toplevel_decoration_v1 or none/client via the KDE server-decoration protocol means yes, server means
 * no. Known client-decorated apps (Firefox) are always client-side. Without any request, a window geometry
 * smaller than the buffer (client-drawn shadows) means CSD. */
static bool toplevel_wants_csd(struct toplevel *t)
{
    int req = t->deco_mode ? t->deco_mode : (t->s ? t->s->kde_mode : 0);
    const char *a = t->app_id;
    if (req == 2) return true;
    if (!strncmp(a, "firefox", 7) || !strncmp(a, "org.mozilla.", 12) || !strncmp(a, "thunderbird", 11)) return true;
    if (req == 1) return false;
    struct surface *s = t->s;
    if (s && s->gw > 0 && (s->gx || s->gy || s->gw < s->bw || s->gh < s->bh)) return true;
    return false;
}

static void toplevel_update_decor(struct toplevel *t)
{
    bool b = toplevel_wants_csd(t);
    fprintf(stderr, "monis-wayland: decor app_id='%s' deco=%d kde=%d -> %s\n", t->app_id, t->deco_mode,
            t->s ? t->s->kde_mode : -1, b ? "client-side (no Rail bar)" : "server-side (Rail bar)");
    if (!t->win || b == t->borderless) return;
    t->borderless = b;
    win_ctl(t->win, WINCTL_BORDERLESS, b);
}

static void toplevel_configure(struct toplevel *t, int w, int h)
{
    struct wl_array st;
    wl_array_init(&st);
    uint32_t *a = wl_array_add(&st, sizeof *a);
    *a = XDG_TOPLEVEL_STATE_ACTIVATED;
    if (t->wstate & WSTATE_MAXIMIZED) { a = wl_array_add(&st, sizeof *a); *a = XDG_TOPLEVEL_STATE_MAXIMIZED; }
    if (wl_resource_get_version(t->res) >= 2) {
        if (t->wstate & WSTATE_TILED_L) { a = wl_array_add(&st, sizeof *a); *a = XDG_TOPLEVEL_STATE_TILED_LEFT; }
        if (t->wstate & WSTATE_TILED_R) { a = wl_array_add(&st, sizeof *a); *a = XDG_TOPLEVEL_STATE_TILED_RIGHT; }
    }
    xdg_toplevel_send_configure(t->res, w, h, &st);
    wl_array_release(&st);
    xdg_surface_send_configure(t->s->xdg, next_serial());
}

static void toplevel_free(struct toplevel *t)
{
    struct surface *s = t->s;
    struct popup *p, *pn;
    wl_list_for_each_safe(p, pn, &t->popups, link) { p->parent = NULL; wl_list_remove(&p->link); wl_list_init(&p->link); }
    if (t->win) win_ctl(t->win, WINCTL_CLOSE, 0);
    if (t->res) wl_resource_set_user_data(t->res, NULL);
    if (t->deco) wl_resource_set_user_data(t->deco, NULL);
    wl_list_remove(&t->link);
    if (S.ptr_tl == t) S.ptr_tl = NULL;
    free(t->out);
    if (s) s->tl = NULL;
    free(t);
}

static void popups_dismiss(struct toplevel *t)
{
    struct popup *p, *pn;
    wl_list_for_each_safe(p, pn, &t->popups, link)
        if (p->res) xdg_popup_send_popup_done(p->res);
}

/* ---- wl_surface ---- */
static void pend_buf_gone(struct wl_listener *l, void *d)
{
    struct surface *s = wl_container_of(l, s, pend_buf_destroy);
    (void)d;
    s->pend_buf = NULL;
    wl_list_remove(&l->link);
    wl_list_init(&l->link);
}

static void surf_destroy_req(struct wl_client *c, struct wl_resource *r) { (void)c; wl_resource_destroy(r); }

static void surf_attach(struct wl_client *c, struct wl_resource *r, struct wl_resource *buf, int32_t x, int32_t y)
{
    (void)c; (void)x; (void)y;
    struct surface *s = wl_resource_get_user_data(r);
    wl_list_remove(&s->pend_buf_destroy.link);
    wl_list_init(&s->pend_buf_destroy.link);
    s->pend_buf = buf;
    s->pend_attached = true;
    if (buf) wl_resource_add_destroy_listener(buf, &s->pend_buf_destroy);
}

static void surf_damage(struct wl_client *c, struct wl_resource *r, int32_t x, int32_t y, int32_t w, int32_t h)
{
    (void)c;
    struct surface *s = wl_resource_get_user_data(r);
    if (w <= 0 || h <= 0) return;
    if (!s->has_dmg) { s->dmg[0] = x; s->dmg[1] = y; s->dmg[2] = x + w; s->dmg[3] = y + h; s->has_dmg = true; return; }
    s->dmg[0] = imin(s->dmg[0], x); s->dmg[1] = imin(s->dmg[1], y);
    s->dmg[2] = imax(s->dmg[2], x + w); s->dmg[3] = imax(s->dmg[3], y + h);
}

static void frame_cb_destroy(struct wl_resource *r)
{
    struct frame_cb *f = wl_resource_get_user_data(r);
    wl_list_remove(&f->link);
    free(f);
}

static void surf_frame(struct wl_client *c, struct wl_resource *r, uint32_t id)
{
    struct surface *s = wl_resource_get_user_data(r);
    struct frame_cb *f = calloc(1, sizeof *f);
    f->res = wl_resource_create(c, &wl_callback_interface, 1, id);
    if (!f->res) { free(f); wl_client_post_no_memory(c); return; }
    wl_resource_set_implementation(f->res, NULL, f, frame_cb_destroy);
    wl_list_insert(s->pend_frames.prev, &f->link);
}

static void surf_noop_region(struct wl_client *c, struct wl_resource *r, struct wl_resource *reg) { (void)c; (void)r; (void)reg; }
static void surf_transform(struct wl_client *c, struct wl_resource *r, int32_t t) { (void)c; (void)r; (void)t; }
static void surf_scale(struct wl_client *c, struct wl_resource *r, int32_t t) { (void)c; (void)r; (void)t; }
static void surf_offset(struct wl_client *c, struct wl_resource *r, int32_t x, int32_t y) { (void)c; (void)r; (void)x; (void)y; }

/* Copies the committed shm buffer into s->base and returns the damage rect. */
static bool surface_take_buffer(struct surface *s, int *rx, int *ry, int *rw, int *rh)
{
    struct wl_shm_buffer *sb = wl_shm_buffer_get(s->pend_buf);
    if (!sb) return false;
    int w = wl_shm_buffer_get_width(sb), h = wl_shm_buffer_get_height(sb), stride = wl_shm_buffer_get_stride(sb);
    s->xrgb = wl_shm_buffer_get_format(sb) == WL_SHM_FORMAT_XRGB8888;
    bool full = false;
    if (!s->base || s->bw != w || s->bh != h) {
        free(s->base);
        s->base = malloc((size_t)w * h * 4);
        if (!s->base) { s->bw = s->bh = 0; return false; }
        s->bw = w; s->bh = h;
        full = true;
    }
    int x0 = 0, y0 = 0, x1 = w, y1 = h;
    if (!full && s->has_dmg) {
        x0 = imax(0, s->dmg[0]); y0 = imax(0, s->dmg[1]);
        x1 = imin(w, s->dmg[2]); y1 = imin(h, s->dmg[3]);
    }
    if (x1 > x0 && y1 > y0) {
        wl_shm_buffer_begin_access(sb);
        const uint8_t *src = wl_shm_buffer_get_data(sb);
        for (int j = y0; j < y1; j++) memcpy(&s->base[j * w + x0], src + (size_t)j * stride + (size_t)x0 * 4, (size_t)(x1 - x0) * 4);
        wl_shm_buffer_end_access(sb);
    }
    *rx = x0; *ry = y0; *rw = x1 - x0; *rh = y1 - y0;
    return true;
}

static void popup_changed(struct popup *p, int x, int y, int w, int h)
{
    if (!p->parent) return;
    present_rect(p->parent, p->x - p->s->gx + x, p->y - p->s->gy + y, w, h);
}

/* A subsurface changed: repaint the affected rect of the root toplevel. */
static void sub_changed(struct surface *s, int x, int y, int w, int h)
{
    int ox = 0, oy = 0;
    struct surface *r = s;
    while (r->sub_parent) { ox += r->sx; oy += r->sy; r = r->sub_parent; }
    if (r->tl && r->tl->win)
        present_rect(r->tl, ox + x, oy + y, w, h);
}

static void surf_commit(struct wl_client *c, struct wl_resource *r)
{
    (void)c;
    struct surface *s = wl_resource_get_user_data(r);
    /* initial commit of an xdg role: send the first configure */
    if (s->xdg && !s->xdg_cfg_sent && !s->pend_buf) {
        if (s->role == ROLE_TOPLEVEL && s->tl) { s->xdg_cfg_sent = true; toplevel_configure(s->tl, 0, 0); }
        else if (s->role == ROLE_POPUP && s->pu) {
            s->xdg_cfg_sent = true;
            xdg_popup_send_configure(s->pu->res, s->pu->x - (s->pu->parent && s->pu->parent->s ? s->pu->parent->s->gx : 0), s->pu->y - (s->pu->parent && s->pu->parent->s ? s->pu->parent->s->gy : 0), s->pu->w, s->pu->h);
            xdg_surface_send_configure(s->xdg, next_serial());
        }
    }
    if (s->pend_attached) {
        s->pend_attached = false;
        if (!s->pend_buf) {
            /* null attach: unmap */
            if (s->role == ROLE_SUB && s->mapped) {
                s->mapped = false;
                sub_changed(s, 0, 0, s->bw, s->bh);
            }
            if (s->role == ROLE_POPUP && s->pu && s->mapped) {
                struct popup *p = s->pu;
                s->mapped = false;
                wl_list_remove(&p->link);
                wl_list_init(&p->link);
                if (p->parent) present_rect(p->parent, p->x - s->gx, p->y - s->gy, s->bw, s->bh);
            }
        } else {
            int x = 0, y = 0, w = 0, h = 0;
            bool ok = surface_take_buffer(s, &x, &y, &w, &h);
            if (ok) {
                if (s->role == ROLE_TOPLEVEL && s->tl) {
                    struct toplevel *t = s->tl;
                    if (!t->win) {
                        struct win_desc d;
                        memset(&d, 0, sizeof d);
                        d.w = s->gw > 0 ? s->gw : s->bw; d.h = s->gh > 0 ? s->gh : s->bh; d.flags = WIN_RESIZABLE; d.icon = -1;
                        t->borderless = toplevel_wants_csd(t);
                        if (t->borderless) d.flags |= WIN_BORDERLESS;
                        fprintf(stderr, "monis-wayland: window app_id='%s' deco=%d kde=%d borderless=%d\n", t->app_id, t->deco_mode, s->kde_mode, t->borderless);
                        const char *n = t->title[0] ? t->title : t->app_id[0] ? t->app_id : "Wayland";
                        snprintf(d.title, sizeof d.title, "%s", n);
                        int id = win_create(&d);
                        if (id > 0) {
                            t->win = id; t->w = d.w; t->h = d.h;
                            if (t->app_id[0]) win_ctl(id, WINCTL_SET_APP_ID, (long)t->app_id);
                            if (!S.kbd_surf || S.kbd_surf != s) kbd_focus(s);
                        } else fprintf(stderr, "monis-wayland: win_create failed %d\n", id);
                        x = 0; y = 0; w = s->bw; h = s->bh;
                    }
                    present_rect(t, x, y, w, h);
                } else if (s->role == ROLE_SUB && s->sub_parent) {
                    bool first = !s->mapped;
                    s->mapped = true;
                    if (first) { x = 0; y = 0; w = s->bw; h = s->bh; }
                    sub_changed(s, x, y, w, h);
                } else if (s->role == ROLE_POPUP && s->pu) {
                    struct popup *p = s->pu;
                    if (!s->mapped && p->parent) {
                        s->mapped = true;
                        wl_list_insert(p->parent->popups.prev, &p->link);
                        x = 0; y = 0; w = s->bw; h = s->bh;
                    }
                    popup_changed(p, x, y, w, h);
                }
            }
            wl_buffer_send_release(s->pend_buf);
            wl_list_remove(&s->pend_buf_destroy.link);
            wl_list_init(&s->pend_buf_destroy.link);
            s->pend_buf = NULL;
        }
    }
    s->has_dmg = false;
    /* frame callbacks fire on the next 16 ms tick */
    struct frame_cb *f, *fn;
    wl_list_for_each_safe(f, fn, &s->pend_frames, link) {
        wl_list_remove(&f->link);
        wl_list_insert(S.frames.prev, &f->link);
    }
}

static const struct wl_surface_interface surface_impl = {
    .destroy = surf_destroy_req, .attach = surf_attach, .damage = surf_damage, .frame = surf_frame,
    .set_opaque_region = surf_noop_region, .set_input_region = surf_noop_region, .commit = surf_commit,
    .set_buffer_transform = surf_transform, .set_buffer_scale = surf_scale, .damage_buffer = surf_damage,
    .offset = surf_offset,
};

static void surface_resource_destroy(struct wl_resource *r)
{
    struct surface *s = wl_resource_get_user_data(r);
    if (S.ptr_surf == s) S.ptr_surf = NULL;
    if (S.kbd_surf == s) S.kbd_surf = NULL;
    struct frame_cb *f, *fn;
    wl_list_for_each_safe(f, fn, &s->pend_frames, link) { wl_list_remove(&f->link); wl_list_init(&f->link); }
    if (s->sub_parent) {
        struct surface *par = s->sub_parent;
        bool was = s->mapped;
        int k = 0;
        for (int i = 0; i < par->nkids; i++) if (par->kids[i] != s) par->kids[k++] = par->kids[i];
        par->nkids = k;
        s->sub_parent = NULL;
        s->mapped = false;
        if (was) {
            struct surface *rt = par;
            int ox = s->sx, oy = s->sy;
            while (rt->sub_parent) { ox += rt->sx; oy += rt->sy; rt = rt->sub_parent; }
            if (rt->tl && rt->tl->win) present_rect(rt->tl, ox, oy, s->bw, s->bh);
        }
    }
    for (int i = 0; i < s->nkids; i++) s->kids[i]->sub_parent = NULL;
    s->nkids = 0;
    if (s->tl) { s->tl->s = NULL; toplevel_free(s->tl); }
    if (s->pu) {
        struct popup *p = s->pu;
        if (s->mapped && p->parent) {
            struct toplevel *par = p->parent;
            wl_list_remove(&p->link);
            wl_list_init(&p->link);
            present_rect(par, p->x - s->gx, p->y - s->gy, s->bw, s->bh);
        } else if (p->parent) wl_list_remove(&p->link);
        p->s = NULL;
        p->parent = NULL;
    }
    wl_list_remove(&s->pend_buf_destroy.link);
    if (s->xdg) wl_resource_set_user_data(s->xdg, NULL);
    if (s->kde) wl_resource_set_user_data(s->kde, NULL);
    free(s->base);
    free(s);
}

static void comp_create_surface(struct wl_client *c, struct wl_resource *r, uint32_t id)
{
    struct surface *s = calloc(1, sizeof *s);
    s->client = c;
    s->res = wl_resource_create(c, &wl_surface_interface, wl_resource_get_version(r), id);
    if (!s->res) { free(s); wl_client_post_no_memory(c); return; }
    wl_list_init(&s->pend_frames);
    s->pend_buf_destroy.notify = pend_buf_gone;
    wl_list_init(&s->pend_buf_destroy.link);
    wl_resource_set_implementation(s->res, &surface_impl, s, surface_resource_destroy);
}

static void region_op(struct wl_client *c, struct wl_resource *r, int32_t x, int32_t y, int32_t w, int32_t h) { (void)c; (void)r; (void)x; (void)y; (void)w; (void)h; }
static const struct wl_region_interface region_impl = { .destroy = surf_destroy_req, .add = region_op, .subtract = region_op };
static void comp_create_region(struct wl_client *c, struct wl_resource *r, uint32_t id)
{
    struct wl_resource *rr = wl_resource_create(c, &wl_region_interface, wl_resource_get_version(r), id);
    if (!rr) { wl_client_post_no_memory(c); return; }
    wl_resource_set_implementation(rr, &region_impl, NULL, NULL);
}
static const struct wl_compositor_interface compositor_impl = { .create_surface = comp_create_surface, .create_region = comp_create_region };
static void comp_bind(struct wl_client *c, void *d, uint32_t v, uint32_t id)
{
    (void)d;
    struct wl_resource *r = wl_resource_create(c, &wl_compositor_interface, imin((int)v, 4), id);
    if (!r) { wl_client_post_no_memory(c); return; }
    wl_resource_set_implementation(r, &compositor_impl, NULL, NULL);
}

/* ---- wl_subcompositor (minimal: roles are accepted, content is not composited) ---- */
static void sub_pos(struct wl_client *c, struct wl_resource *r, int32_t x, int32_t y)
{
    (void)c;
    struct surface *ss = wl_resource_get_user_data(r);
    if (!ss) return;
    ss->sx = x; ss->sy = y;
    if (ss->mapped) sub_changed(ss, 0, 0, ss->bw, ss->bh);
}
static void sub_place(struct surface *ss, struct wl_resource *o, bool above)
{
    struct surface *par = ss ? ss->sub_parent : NULL;
    if (!par) return;
    struct surface *sib = o ? wl_resource_get_user_data(o) : NULL;
    int from = -1, to = -1;
    for (int i = 0; i < par->nkids; i++) { if (par->kids[i] == ss) from = i; if (par->kids[i] == sib) to = i; }
    if (from < 0) return;
    for (int i = from; i < par->nkids - 1; i++) par->kids[i] = par->kids[i + 1];
    par->nkids--;
    if (sib == par || to < 0) to = above ? par->nkids : 0;
    else { if (to > from) to--; to = above ? to + 1 : to; }
    for (int i = par->nkids; i > to; i--) par->kids[i] = par->kids[i - 1];
    par->kids[to] = ss;
    par->nkids++;
    if (ss->mapped) sub_changed(ss, 0, 0, ss->bw, ss->bh);
}
static void sub_above(struct wl_client *c, struct wl_resource *r, struct wl_resource *o) { (void)c; sub_place(wl_resource_get_user_data(r), o, true); }
static void sub_below(struct wl_client *c, struct wl_resource *r, struct wl_resource *o) { (void)c; sub_place(wl_resource_get_user_data(r), o, false); }
static void sub_mode(struct wl_client *c, struct wl_resource *r) { (void)c; (void)r; }
static const struct wl_subsurface_interface subsurface_impl = {
    .destroy = surf_destroy_req, .set_position = sub_pos, .place_above = sub_above, .place_below = sub_below,
    .set_sync = sub_mode, .set_desync = sub_mode,
};
static void subc_get(struct wl_client *c, struct wl_resource *r, uint32_t id, struct wl_resource *surf, struct wl_resource *parent)
{
    struct surface *s = wl_resource_get_user_data(surf);
    struct surface *par = wl_resource_get_user_data(parent);
    s->role = ROLE_SUB;
    struct wl_resource *rr = wl_resource_create(c, &wl_subsurface_interface, wl_resource_get_version(r), id);
    if (!rr) { wl_client_post_no_memory(c); return; }
    wl_resource_set_implementation(rr, &subsurface_impl, s, NULL);
    if (par && par->nkids < 16) {
        s->sub_parent = par;
        par->kids[par->nkids++] = s;
    }
}
static const struct wl_subcompositor_interface subcompositor_impl = { .destroy = surf_destroy_req, .get_subsurface = subc_get };
static void subc_bind(struct wl_client *c, void *d, uint32_t v, uint32_t id)
{
    (void)d;
    struct wl_resource *r = wl_resource_create(c, &wl_subcompositor_interface, 1, id);
    (void)v;
    if (!r) { wl_client_post_no_memory(c); return; }
    wl_resource_set_implementation(r, &subcompositor_impl, NULL, NULL);
}

/* ---- wl_output ---- */
static void output_release(struct wl_client *c, struct wl_resource *r) { (void)c; wl_resource_destroy(r); }
static const struct wl_output_interface output_impl = { .release = output_release };
static void output_bind(struct wl_client *c, void *d, uint32_t v, uint32_t id)
{
    (void)d;
    struct wl_resource *r = wl_resource_create(c, &wl_output_interface, imin((int)v, 3), id);
    if (!r) { wl_client_post_no_memory(c); return; }
    wl_resource_set_implementation(r, &output_impl, NULL, NULL);
    wl_output_send_geometry(r, 0, 0, S.sw * 254 / 960, S.sh * 254 / 960, WL_OUTPUT_SUBPIXEL_UNKNOWN, "Monis", "Display", WL_OUTPUT_TRANSFORM_NORMAL);
    wl_output_send_mode(r, WL_OUTPUT_MODE_CURRENT | WL_OUTPUT_MODE_PREFERRED, S.sw, S.sh, 60000);
    if (wl_resource_get_version(r) >= 2) { wl_output_send_scale(r, 1); wl_output_send_done(r); }
}

/* ---- wl_seat ---- */
static void seat_res_destroy(struct wl_resource *r)
{
    struct seat_res *sr = wl_resource_get_user_data(r);
    wl_list_remove(&sr->link);
    free(sr);
}
static void ptr_set_cursor(struct wl_client *c, struct wl_resource *r, uint32_t s, struct wl_resource *surf, int32_t hx, int32_t hy)
{ (void)c; (void)r; (void)s; (void)hx; (void)hy; if (surf) { struct surface *sf = wl_resource_get_user_data(surf); if (sf->role == ROLE_NONE) sf->role = ROLE_CURSOR; } }
static const struct wl_pointer_interface pointer_impl = { .set_cursor = ptr_set_cursor, .release = surf_destroy_req };
static const struct wl_keyboard_interface keyboard_impl = { .release = surf_destroy_req };

static void seat_get_pointer(struct wl_client *c, struct wl_resource *r, uint32_t id)
{
    struct seat_res *sr = calloc(1, sizeof *sr);
    sr->res = wl_resource_create(c, &wl_pointer_interface, wl_resource_get_version(r), id);
    if (!sr->res) { free(sr); wl_client_post_no_memory(c); return; }
    wl_resource_set_implementation(sr->res, &pointer_impl, sr, seat_res_destroy);
    wl_list_insert(&S.ptrs, &sr->link);
}
static void seat_get_keyboard(struct wl_client *c, struct wl_resource *r, uint32_t id)
{
    struct seat_res *sr = calloc(1, sizeof *sr);
    sr->res = wl_resource_create(c, &wl_keyboard_interface, wl_resource_get_version(r), id);
    if (!sr->res) { free(sr); wl_client_post_no_memory(c); return; }
    wl_resource_set_implementation(sr->res, &keyboard_impl, sr, seat_res_destroy);
    wl_list_insert(&S.kbds, &sr->link);
    wl_keyboard_send_keymap(sr->res, WL_KEYBOARD_KEYMAP_FORMAT_XKB_V1, S.keymap_fd, KEYMAP_SIZE);
    if (wl_resource_get_version(sr->res) >= 4) wl_keyboard_send_repeat_info(sr->res, 0, 0);
}
static void seat_get_touch(struct wl_client *c, struct wl_resource *r, uint32_t id) { (void)c; (void)r; (void)id; }
static const struct wl_seat_interface seat_impl = { .get_pointer = seat_get_pointer, .get_keyboard = seat_get_keyboard, .get_touch = seat_get_touch, .release = surf_destroy_req };
static void seat_bind(struct wl_client *c, void *d, uint32_t v, uint32_t id)
{
    (void)d;
    struct wl_resource *r = wl_resource_create(c, &wl_seat_interface, imin((int)v, 7), id);
    if (!r) { wl_client_post_no_memory(c); return; }
    wl_resource_set_implementation(r, &seat_impl, NULL, NULL);
    wl_seat_send_capabilities(r, WL_SEAT_CAPABILITY_POINTER | WL_SEAT_CAPABILITY_KEYBOARD);
    if (wl_resource_get_version(r) >= 2) wl_seat_send_name(r, "seat0");
}

/* ---- xdg_shell ---- */
static void toplevel_resource_destroy(struct wl_resource *r)
{
    struct toplevel *t = wl_resource_get_user_data(r);
    if (!t) return;
    t->res = NULL;
    if (t->s) { t->s->tl = NULL; t->s->role = ROLE_NONE; t->s->mapped = false; }
    toplevel_free(t);
}
/* Window title for the Monis chrome: "Page title <dash> Mozilla Firefox" becomes "Page title" (the rail
 * already says which app it is); a short trailing " - app" / U+2014 / U+2013 suffix is dropped. The result
 * is cut on a UTF-8 boundary. */
static void clean_title(char *dst, size_t n, const char *src)
{
    static const char *const dashes[] = { " \xe2\x80\x94 ", " \xe2\x80\x93 ", " - " };
    char buf[256];
    snprintf(buf, sizeof buf, "%s", src);
    for (int i = 0; i < 3; i++) {
        size_t dl = strlen(dashes[i]);
        char *last = NULL;
        for (char *p = buf; (p = strstr(p, dashes[i])); p++) last = p;
        if (last && last != buf && strlen(last + dl) <= 24) { *last = 0; break; }
    }
    size_t l = strlen(buf);
    if (l >= n) {
        l = n - 1;
        while (l > 0 && ((unsigned char)buf[l] & 0xC0) == 0x80) l--;
    }
    memcpy(dst, buf, l);
    dst[l] = 0;
}

static void tl_set_title(struct wl_client *c, struct wl_resource *r, const char *title)
{
    (void)c;
    struct toplevel *t = wl_resource_get_user_data(r); if (!t) return;
    clean_title(t->title, sizeof t->title, title);
    toplevel_set_title(t);
}
static void tl_set_app_id(struct wl_client *c, struct wl_resource *r, const char *id)
{
    (void)c;
    struct toplevel *t = wl_resource_get_user_data(r); if (!t) return;
    strncpy(t->app_id, id, sizeof t->app_id - 1);
    if (t->win) win_ctl(t->win, WINCTL_SET_APP_ID, (long)t->app_id);
    toplevel_update_decor(t);
    if (!t->title[0]) toplevel_set_title(t);
}
static void tl_parent(struct wl_client *c, struct wl_resource *r, struct wl_resource *p) { (void)c; (void)r; (void)p; }
static void tl_menu(struct wl_client *c, struct wl_resource *r, struct wl_resource *seat, uint32_t s, int32_t x, int32_t y) { (void)c; (void)r; (void)seat; (void)s; (void)x; (void)y; }
static void tl_move(struct wl_client *c, struct wl_resource *r, struct wl_resource *seat, uint32_t s)
{
    (void)c; (void)seat; (void)s;
    struct toplevel *t = wl_resource_get_user_data(r);
    if (t && t->win) win_ctl(t->win, WINCTL_MOVE, 0);
}
static void tl_resize(struct wl_client *c, struct wl_resource *r, struct wl_resource *seat, uint32_t s, uint32_t e)
{
    (void)c; (void)seat; (void)s;
    struct toplevel *t = wl_resource_get_user_data(r);
    /* xdg edges: top 1, bottom 2, left 4, right 8 -> Monis edges: left 1, right 2, top 4, bottom 8 */
    long k = ((e & 4) ? 1 : 0) | ((e & 8) ? 2 : 0) | ((e & 1) ? 4 : 0) | ((e & 2) ? 8 : 0);
    if (t && t->win && k) win_ctl(t->win, WINCTL_RESIZE, k);
}
static void tl_maximize(struct wl_client *c, struct wl_resource *r)
{ (void)c; struct toplevel *t = wl_resource_get_user_data(r); if (t && t->win) win_ctl(t->win, WINCTL_MAXIMIZE, 1); }
static void tl_unmaximize(struct wl_client *c, struct wl_resource *r)
{ (void)c; struct toplevel *t = wl_resource_get_user_data(r); if (t && t->win) win_ctl(t->win, WINCTL_MAXIMIZE, 0); }
static void tl_minimize(struct wl_client *c, struct wl_resource *r)
{ (void)c; struct toplevel *t = wl_resource_get_user_data(r); if (t && t->win) win_ctl(t->win, WINCTL_MINIMIZE, 0); }
static void tl_size(struct wl_client *c, struct wl_resource *r, int32_t w, int32_t h) { (void)c; (void)r; (void)w; (void)h; }
static void tl_void(struct wl_client *c, struct wl_resource *r) { (void)c; (void)r; }
static void tl_fullscreen(struct wl_client *c, struct wl_resource *r, struct wl_resource *o) { (void)c; (void)r; (void)o; }
static const struct xdg_toplevel_interface toplevel_impl = {
    .destroy = surf_destroy_req, .set_parent = tl_parent, .set_title = tl_set_title, .set_app_id = tl_set_app_id,
    .show_window_menu = tl_menu, .move = tl_move, .resize = tl_resize, .set_max_size = tl_size, .set_min_size = tl_size,
    .set_maximized = tl_maximize, .unset_maximized = tl_unmaximize, .set_fullscreen = tl_fullscreen, .unset_fullscreen = tl_void,
    .set_minimized = tl_minimize,
};

static void popup_resource_destroy(struct wl_resource *r)
{
    struct popup *p = wl_resource_get_user_data(r);
    p->res = NULL;
    if (p->s) {
        p->s->pu = NULL;
        if (p->s->mapped && p->parent) {
            struct toplevel *par = p->parent;
            p->s->mapped = false;
            wl_list_remove(&p->link);
            wl_list_init(&p->link);
            present_rect(par, p->x - p->s->gx, p->y - p->s->gy, p->s->bw, p->s->bh);
        }
        p->s->role = ROLE_NONE;
    } else if (p->parent) wl_list_remove(&p->link);
    free(p);
}
static void popup_grab(struct wl_client *c, struct wl_resource *r, struct wl_resource *seat, uint32_t serial) { (void)c; (void)r; (void)seat; (void)serial; }
static void popup_reposition(struct wl_client *c, struct wl_resource *r, struct wl_resource *pos, uint32_t token)
{ (void)c; (void)pos; xdg_popup_send_repositioned(r, token); }
static const struct xdg_popup_interface popup_impl = { .destroy = surf_destroy_req, .grab = popup_grab, .reposition = popup_reposition };

static void xs_resource_destroy(struct wl_resource *r)
{
    struct surface *s = wl_resource_get_user_data(r);
    if (s) s->xdg = NULL;
}
static void xs_get_toplevel(struct wl_client *c, struct wl_resource *r, uint32_t id)
{
    struct surface *s = wl_resource_get_user_data(r);
    struct toplevel *t = calloc(1, sizeof *t);
    t->res = wl_resource_create(c, &xdg_toplevel_interface, wl_resource_get_version(r), id);
    if (!t->res) { free(t); wl_client_post_no_memory(c); return; }
    t->s = s;
    wl_list_init(&t->popups);
    wl_list_insert(&S.toplevels, &t->link);
    s->tl = t;
    s->role = ROLE_TOPLEVEL;
    wl_resource_set_implementation(t->res, &toplevel_impl, t, toplevel_resource_destroy);
}

static void pos_destroy(struct wl_resource *r) { free(wl_resource_get_user_data(r)); }
#define POSF(name, ...) static void pos_##name(struct wl_client *c, struct wl_resource *r, __VA_ARGS__)
POSF(size, int32_t w, int32_t h) { (void)c; struct positioner *p = wl_resource_get_user_data(r); p->w = w; p->h = h; }
POSF(anchor_rect, int32_t x, int32_t y, int32_t w, int32_t h) { (void)c; struct positioner *p = wl_resource_get_user_data(r); p->rx = x; p->ry = y; p->rw = w; p->rh = h; }
POSF(anchor, uint32_t a) { (void)c; struct positioner *p = wl_resource_get_user_data(r); p->anchor = (int)a; }
POSF(gravity, uint32_t g) { (void)c; struct positioner *p = wl_resource_get_user_data(r); p->gravity = (int)g; }
POSF(adjust, uint32_t a) { (void)c; (void)r; (void)a; }
POSF(offset, int32_t x, int32_t y) { (void)c; struct positioner *p = wl_resource_get_user_data(r); p->ox = x; p->oy = y; }
static void pos_void(struct wl_client *c, struct wl_resource *r) { (void)c; (void)r; }
static void pos_psize(struct wl_client *c, struct wl_resource *r, int32_t w, int32_t h) { (void)c; (void)r; (void)w; (void)h; }
static void pos_pcfg(struct wl_client *c, struct wl_resource *r, uint32_t s) { (void)c; (void)r; (void)s; }
static const struct xdg_positioner_interface positioner_impl = {
    .destroy = surf_destroy_req, .set_size = pos_size, .set_anchor_rect = pos_anchor_rect, .set_anchor = pos_anchor,
    .set_gravity = pos_gravity, .set_constraint_adjustment = pos_adjust, .set_offset = pos_offset,
    .set_reactive = pos_void, .set_parent_size = pos_psize, .set_parent_configure = pos_pcfg,
};

static void xs_get_popup(struct wl_client *c, struct wl_resource *r, uint32_t id, struct wl_resource *parent, struct wl_resource *posr)
{
    struct surface *s = wl_resource_get_user_data(r);
    struct positioner *ps = wl_resource_get_user_data(posr);
    struct surface *ps_par = parent ? wl_resource_get_user_data(parent) : NULL;
    struct popup *p = calloc(1, sizeof *p);
    p->res = wl_resource_create(c, &xdg_popup_interface, wl_resource_get_version(r), id);
    if (!p->res) { free(p); wl_client_post_no_memory(c); return; }
    wl_list_init(&p->link);
    p->s = s;
    s->pu = p;
    s->role = ROLE_POPUP;
    struct toplevel *tl = NULL;
    int bx = 0, by = 0;
    if (ps_par) {
        if (ps_par->tl) tl = ps_par->tl;
        else if (ps_par->pu && ps_par->pu->parent) { tl = ps_par->pu->parent; bx = ps_par->pu->x; by = ps_par->pu->y; }
    }
    p->parent = tl;
    int ax = ps->rx + ps->rw / 2, ay = ps->ry + ps->rh / 2;
    switch (ps->anchor) {
    case 3: case 5: case 6: ax = ps->rx; break;
    case 4: case 7: case 8: ax = ps->rx + ps->rw; break;
    }
    switch (ps->anchor) {
    case 1: case 5: case 7: ay = ps->ry; break;
    case 2: case 6: case 8: ay = ps->ry + ps->rh; break;
    }
    int x = ax - ps->w / 2, y = ay - ps->h / 2;
    switch (ps->gravity) { case 3: case 5: case 6: x = ax - ps->w; break; case 4: case 7: case 8: x = ax; break; }
    switch (ps->gravity) { case 1: case 5: case 7: y = ay - ps->h; break; case 2: case 6: case 8: y = ay; break; }
    x += ps->ox + bx; y += ps->oy + by;
    if (tl && tl->s) {
        x += tl->s->gx; y += tl->s->gy;
        if (x + ps->w > tl->s->gx + (tl->s->gw ? tl->s->gw : tl->s->bw)) x = tl->s->gx + (tl->s->gw ? tl->s->gw : tl->s->bw) - ps->w;
        if (y + ps->h > tl->s->gy + (tl->s->gh ? tl->s->gh : tl->s->bh)) y = tl->s->gy + (tl->s->gh ? tl->s->gh : tl->s->bh) - ps->h;
    }
    p->x = imax(0, x); p->y = imax(0, y); p->w = ps->w; p->h = ps->h;
    wl_resource_set_implementation(p->res, &popup_impl, p, popup_resource_destroy);
}
static void xs_set_geometry(struct wl_client *c, struct wl_resource *r, int32_t x, int32_t y, int32_t w, int32_t h)
{
    (void)c;
    struct surface *s = wl_resource_get_user_data(r);
    if (!s || w <= 0 || h <= 0) return;
    s->gx = x; s->gy = y; s->gw = w; s->gh = h;
}
static void xs_ack(struct wl_client *c, struct wl_resource *r, uint32_t serial) { (void)c; (void)r; (void)serial; }
static const struct xdg_surface_interface xdg_surface_impl = {
    .destroy = surf_destroy_req, .get_toplevel = xs_get_toplevel, .get_popup = xs_get_popup,
    .set_window_geometry = xs_set_geometry, .ack_configure = xs_ack,
};

static void wm_create_positioner(struct wl_client *c, struct wl_resource *r, uint32_t id)
{
    struct positioner *p = calloc(1, sizeof *p);
    struct wl_resource *pr = wl_resource_create(c, &xdg_positioner_interface, wl_resource_get_version(r), id);
    if (!pr) { free(p); wl_client_post_no_memory(c); return; }
    wl_resource_set_implementation(pr, &positioner_impl, p, pos_destroy);
}
static void wm_get_xdg_surface(struct wl_client *c, struct wl_resource *r, uint32_t id, struct wl_resource *surf)
{
    struct surface *s = wl_resource_get_user_data(surf);
    struct wl_resource *x = wl_resource_create(c, &xdg_surface_interface, wl_resource_get_version(r), id);
    if (!x) { wl_client_post_no_memory(c); return; }
    s->xdg = x;
    wl_resource_set_implementation(x, &xdg_surface_impl, s, xs_resource_destroy);
}
static void wm_pong(struct wl_client *c, struct wl_resource *r, uint32_t serial) { (void)c; (void)r; (void)serial; }
static const struct xdg_wm_base_interface wm_impl = {
    .destroy = surf_destroy_req, .create_positioner = wm_create_positioner, .get_xdg_surface = wm_get_xdg_surface, .pong = wm_pong,
};
static void wm_bind(struct wl_client *c, void *d, uint32_t v, uint32_t id)
{
    (void)d;
    struct wl_resource *r = wl_resource_create(c, &xdg_wm_base_interface, imin((int)v, 4), id);
    if (!r) { wl_client_post_no_memory(c); return; }
    wl_resource_set_implementation(r, &wm_impl, NULL, NULL);
}

/* ---- zxdg_decoration_manager_v1: server side (the Monis chrome) unless the client asks for client side ---- */
static void deco_set_mode(struct wl_client *c, struct wl_resource *r, uint32_t m)
{
    (void)c;
    struct toplevel *t = wl_resource_get_user_data(r);
    bool client = m == ZXDG_TOPLEVEL_DECORATION_V1_MODE_CLIENT_SIDE;
    if (t) { t->deco_mode = client ? 2 : 1; toplevel_update_decor(t); }
    zxdg_toplevel_decoration_v1_send_configure(r, client ? ZXDG_TOPLEVEL_DECORATION_V1_MODE_CLIENT_SIDE : ZXDG_TOPLEVEL_DECORATION_V1_MODE_SERVER_SIDE);
}
static void deco_unset(struct wl_client *c, struct wl_resource *r)
{
    (void)c;
    struct toplevel *t = wl_resource_get_user_data(r);
    if (t) { t->deco_mode = 0; toplevel_update_decor(t); }
    zxdg_toplevel_decoration_v1_send_configure(r, ZXDG_TOPLEVEL_DECORATION_V1_MODE_SERVER_SIDE);
}
static void deco_destroy(struct wl_resource *r)
{
    struct toplevel *t = wl_resource_get_user_data(r);
    if (t) t->deco = NULL;
}
static const struct zxdg_toplevel_decoration_v1_interface deco_impl = { .destroy = surf_destroy_req, .set_mode = deco_set_mode, .unset_mode = deco_unset };
static void dm_get(struct wl_client *c, struct wl_resource *r, uint32_t id, struct wl_resource *tl)
{
    struct toplevel *t = tl ? wl_resource_get_user_data(tl) : NULL;
    struct wl_resource *d = wl_resource_create(c, &zxdg_toplevel_decoration_v1_interface, wl_resource_get_version(r), id);
    if (!d) { wl_client_post_no_memory(c); return; }
    wl_resource_set_implementation(d, &deco_impl, t, deco_destroy);
    if (t) t->deco = d;
    zxdg_toplevel_decoration_v1_send_configure(d, ZXDG_TOPLEVEL_DECORATION_V1_MODE_SERVER_SIDE);
}
static const struct zxdg_decoration_manager_v1_interface decom_impl = { .destroy = surf_destroy_req, .get_toplevel_decoration = dm_get };
static void decom_bind(struct wl_client *c, void *d, uint32_t v, uint32_t id)
{
    (void)d; (void)v;
    struct wl_resource *r = wl_resource_create(c, &zxdg_decoration_manager_v1_interface, 1, id);
    if (!r) { wl_client_post_no_memory(c); return; }
    wl_resource_set_implementation(r, &decom_impl, NULL, NULL);
}

/* ---- org_kde_kwin_server_decoration_manager: GTK3 honours this one (not xdg-decoration);
 * we always answer Server so GTK stops drawing its own title bar ---- */
static void kde_req_mode(struct wl_client *c, struct wl_resource *r, uint32_t m)
{
    (void)c;
    struct surface *s = wl_resource_get_user_data(r);
    uint32_t mode = m == ORG_KDE_KWIN_SERVER_DECORATION_MODE_NONE || m == ORG_KDE_KWIN_SERVER_DECORATION_MODE_CLIENT ? m : ORG_KDE_KWIN_SERVER_DECORATION_MODE_SERVER;
    fprintf(stderr, "monis-wayland: kde request_mode %u\n", m);
    if (s) {
        s->kde_mode = mode == ORG_KDE_KWIN_SERVER_DECORATION_MODE_SERVER ? 1 : 2;
        if (s->tl) toplevel_update_decor(s->tl);
    }
    org_kde_kwin_server_decoration_send_mode(r, mode);
}
static void kde_destroy(struct wl_resource *r)
{
    struct surface *s = wl_resource_get_user_data(r);
    if (s) s->kde = NULL;
}
static const struct org_kde_kwin_server_decoration_interface kde_deco_impl = { .release = surf_destroy_req, .request_mode = kde_req_mode };
static void kde_create(struct wl_client *c, struct wl_resource *r, uint32_t id, struct wl_resource *surf)
{
    struct surface *ks = surf ? wl_resource_get_user_data(surf) : NULL;
    struct wl_resource *d = wl_resource_create(c, &org_kde_kwin_server_decoration_interface, 1, id);
    if (!d) { wl_client_post_no_memory(c); return; }
    wl_resource_set_implementation(d, &kde_deco_impl, ks, kde_destroy);
    if (ks) ks->kde = d;
    org_kde_kwin_server_decoration_send_mode(d, ORG_KDE_KWIN_SERVER_DECORATION_MODE_SERVER);
    (void)r;
}
static const struct org_kde_kwin_server_decoration_manager_interface kde_dm_impl = { .create = kde_create };
static void kde_dm_bind(struct wl_client *c, void *d, uint32_t v, uint32_t id)
{
    (void)d; (void)v;
    struct wl_resource *r = wl_resource_create(c, &org_kde_kwin_server_decoration_manager_interface, 1, id);
    if (!r) { wl_client_post_no_memory(c); return; }
    wl_resource_set_implementation(r, &kde_dm_impl, NULL, NULL);
    org_kde_kwin_server_decoration_manager_send_default_mode(r, ORG_KDE_KWIN_SERVER_DECORATION_MANAGER_MODE_SERVER);
}

/* ---- wl_data_device_manager: clipboard (selection) between clients; drag and drop is not supported ---- */
struct dsrc {
    struct wl_resource *res;
    char *mimes[16];
    int nmimes;
};
static struct dsrc *selection;           /* the current clipboard owner */

static void dsrc_destroy(struct wl_resource *r)
{
    struct dsrc *d = wl_resource_get_user_data(r);
    if (selection == d) {
        selection = NULL;
        selection_to_focus();
    }
    for (int i = 0; i < d->nmimes; i++) free(d->mimes[i]);
    free(d);
}
static void ds_offer(struct wl_client *c, struct wl_resource *r, const char *m)
{
    (void)c;
    struct dsrc *d = wl_resource_get_user_data(r);
    if (d->nmimes < 16) d->mimes[d->nmimes++] = strdup(m);
}
static void ds_actions(struct wl_client *c, struct wl_resource *r, uint32_t a) { (void)c; (void)r; (void)a; }
static const struct wl_data_source_interface ds_impl = { .offer = ds_offer, .destroy = surf_destroy_req, .set_actions = ds_actions };

static void do_accept(struct wl_client *c, struct wl_resource *r, uint32_t s, const char *m) { (void)c; (void)r; (void)s; (void)m; }
static void do_receive(struct wl_client *c, struct wl_resource *r, const char *mime, int32_t fd)
{
    (void)c;
    struct dsrc *d = wl_resource_get_user_data(r);
    if (d && d == selection) wl_data_source_send_send(d->res, mime, fd);
    close(fd);
}
static void do_finish(struct wl_client *c, struct wl_resource *r) { (void)c; (void)r; }
static void do_actions(struct wl_client *c, struct wl_resource *r, uint32_t a, uint32_t p) { (void)c; (void)r; (void)a; (void)p; }
static const struct wl_data_offer_interface offer_impl = { .accept = do_accept, .receive = do_receive, .destroy = surf_destroy_req,
                                                            .finish = do_finish, .set_actions = do_actions };

/* Tells every data device of the keyboard-focused client about the current selection. */
static void selection_to_focus(void)
{
    if (!S.kbd_surf) return;
    struct wl_client *cl = S.kbd_surf->client;
    struct seat_res *sr;
    wl_list_for_each(sr, &S.dds, link) {
        struct wl_resource *dev = sr->res;
        if (wl_resource_get_client(dev) != cl) continue;
        if (!selection) { wl_data_device_send_selection(dev, NULL); continue; }
        struct wl_resource *off = wl_resource_create(cl, &wl_data_offer_interface, wl_resource_get_version(dev), 0);
        if (!off) continue;
        wl_resource_set_implementation(off, &offer_impl, selection, NULL);
        wl_data_device_send_data_offer(dev, off);
        for (int i = 0; i < selection->nmimes; i++) wl_data_offer_send_offer(off, selection->mimes[i]);
        wl_data_device_send_selection(dev, off);
    }
}

static void dd_start(struct wl_client *c, struct wl_resource *r, struct wl_resource *src, struct wl_resource *origin, struct wl_resource *icon, uint32_t serial)
{ (void)c; (void)r; (void)src; (void)origin; (void)icon; (void)serial; }
static void dd_sel(struct wl_client *c, struct wl_resource *r, struct wl_resource *src, uint32_t serial)
{
    (void)c; (void)r; (void)serial;
    struct dsrc *n = src ? wl_resource_get_user_data(src) : NULL;
    if (selection && selection != n) wl_data_source_send_cancelled(selection->res);
    selection = n;
    selection_to_focus();
}
static const struct wl_data_device_interface dd_impl = { .start_drag = dd_start, .set_selection = dd_sel, .release = surf_destroy_req };
static void ddm_create_source(struct wl_client *c, struct wl_resource *r, uint32_t id)
{
    struct dsrc *d = calloc(1, sizeof *d);
    d->res = wl_resource_create(c, &wl_data_source_interface, wl_resource_get_version(r), id);
    if (!d->res) { free(d); wl_client_post_no_memory(c); return; }
    wl_resource_set_implementation(d->res, &ds_impl, d, dsrc_destroy);
}
static void ddm_get_device(struct wl_client *c, struct wl_resource *r, uint32_t id, struct wl_resource *seat)
{
    (void)seat;
    struct seat_res *sr = calloc(1, sizeof *sr);
    sr->res = wl_resource_create(c, &wl_data_device_interface, wl_resource_get_version(r), id);
    if (!sr->res) { free(sr); wl_client_post_no_memory(c); return; }
    wl_resource_set_implementation(sr->res, &dd_impl, sr, seat_res_destroy);
    wl_list_insert(&S.dds, &sr->link);
}
static const struct wl_data_device_manager_interface ddm_impl = { .create_data_source = ddm_create_source, .get_data_device = ddm_get_device };
static void ddm_bind(struct wl_client *c, void *d, uint32_t v, uint32_t id)
{
    (void)d;
    struct wl_resource *r = wl_resource_create(c, &wl_data_device_manager_interface, imin((int)v, 3), id);
    if (!r) { wl_client_post_no_memory(c); return; }
    wl_resource_set_implementation(r, &ddm_impl, NULL, NULL);
}

/* ---- input from Monis windows ---- */
static struct popup *popup_at(struct toplevel *t, int x, int y)
{
    struct popup *p, *hit = NULL;
    if (t->s) { x += t->s->gx; y += t->s->gy; }          /* window -> surface coordinates */
    wl_list_for_each(p, &t->popups, link)
        if (p->s && p->s->bw && x >= p->x && y >= p->y && x < p->x + (p->s->gw ? p->s->gw : p->s->bw) && y < p->y + (p->s->gh ? p->s->gh : p->s->bh)) hit = p;
    return hit;
}

static void pointer_at(struct toplevel *t, int x, int y)
{
    struct popup *p = popup_at(t, x, y);
    S.ptr_tl = t;
    int sx = x + (t->s ? t->s->gx : 0), sy = y + (t->s ? t->s->gy : 0);
    if (p) ptr_to(p->s, sx - p->x + p->s->gx, sy - p->y + p->s->gy);
    else if (t->s) ptr_to(t->s, sx, sy);
}

static void send_button(uint32_t code, bool down)
{
    if (!S.ptr_surf) return;
    struct wl_resource *r;
    uint32_t ser = next_serial(), ms = now_ms();
    struct surface *s = S.ptr_surf;
    FOR_CLIENT_RES(&S.ptrs, s, r) wl_pointer_send_button(r, ser, ms, code, down ? WL_POINTER_BUTTON_STATE_PRESSED : WL_POINTER_BUTTON_STATE_RELEASED);
    ptr_frame(s);
}

static void do_key(struct toplevel *t, int key, uint32_t mods)
{
    if (!t->s) return;
    uint32_t xm;
    int code = key_to_evdev(key, mods, &xm);
    if (key >= 1 && key <= 26 && key != 8 && key != 9 && key != 10 && key != 13) {
        for (int i = 0; ks_lo[i]; i++) if (ks_lo[i] == key + 96) code = ks_code[i];
    }
    static int nlog;
    if (nlog++ < 40) fprintf(stderr, "mw: key %d mods %u -> evdev %d (kbd_focus %s, %d keyboards)\n", key, mods, code,
                             S.kbd_surf == t->s ? "same" : "other", wl_list_length(&S.kbds));
    if (!code) return;
    kbd_focus(t->s);
    struct surface *s = S.kbd_surf;
    if (!s) return;
    if (xm != S.kbd_mods) kbd_set_mods(s, xm);
    struct wl_resource *r;
    uint32_t ser = next_serial(), ms = now_ms();
    FOR_CLIENT_RES(&S.kbds, s, r) wl_keyboard_send_key(r, ser, ms, (uint32_t)(code), WL_KEYBOARD_KEY_STATE_PRESSED);
    ser = next_serial();
    FOR_CLIENT_RES(&S.kbds, s, r) wl_keyboard_send_key(r, ser, ms, (uint32_t)(code), WL_KEYBOARD_KEY_STATE_RELEASED);
    if (xm) kbd_set_mods(s, 0);
}

static void handle_event(struct toplevel *t, const struct win_event *e)
{
    switch (e->type) {
    case WEV_MOUSE_MOVE:
        pointer_at(t, e->x, e->y);
        break;
    case WEV_MOUSE_DOWN: {
        if (!popup_at(t, e->x, e->y) && !wl_list_empty(&t->popups)) { popups_dismiss(t); break; }
        pointer_at(t, e->x, e->y);
        kbd_focus(t->s);
        uint32_t nb = e->buttons ? e->buttons : (t->buttons | 1);
        if (nb == t->buttons) nb |= 1;
        uint32_t ch = nb & ~t->buttons;
        for (int b = 0; b < 3; b++)
            if (ch & (1u << b)) send_button(b == 0 ? 0x110 : b == 1 ? 0x111 : 0x112, true);
        t->buttons = nb;
        break;
    }
    case WEV_MOUSE_UP: {
        pointer_at(t, e->x, e->y);
        uint32_t nb = e->buttons;
        if (nb == t->buttons) nb = 0;
        uint32_t ch = t->buttons & ~nb;
        for (int b = 0; b < 3; b++)
            if (ch & (1u << b)) send_button(b == 0 ? 0x110 : b == 1 ? 0x111 : 0x112, false);
        t->buttons = nb;
        break;
    }
    case WEV_WHEEL:
        if (S.ptr_surf) {
            struct surface *s = S.ptr_surf;
            struct wl_resource *r;
            FOR_CLIENT_RES(&S.ptrs, s, r) {
                if (wl_resource_get_version(r) >= 5) wl_pointer_send_axis_source(r, WL_POINTER_AXIS_SOURCE_WHEEL);
                wl_pointer_send_axis(r, now_ms(), WL_POINTER_AXIS_VERTICAL_SCROLL, wl_fixed_from_int(-e->y * 10));
                if (wl_resource_get_version(r) >= 5) wl_pointer_send_axis_discrete(r, WL_POINTER_AXIS_VERTICAL_SCROLL, -e->y);
            }
            ptr_frame(s);
        }
        break;
    case WEV_KEY:
        do_key(t, e->key, e->mods);
        break;
    case WEV_RESIZE:
        t->w = e->w; t->h = e->h; t->wstate = e->buttons;
        if (t->s && t->s->xdg) toplevel_configure(t, e->w, e->h);
        break;
    case WEV_CLOSE:
        if (t->res) { xdg_toplevel_send_close(t->res); t->close_at = now_ms() + 1500; }
        break;
    }
}

static int tick(void *data)
{
    (void)data;
    uint32_t now = now_ms();
    struct toplevel *t, *tn;
    wl_list_for_each_safe(t, tn, &S.toplevels, link) {
        if (!t->win) continue;
        struct win_event e;
        for (int i = 0; i < 64; i++) {
            int r = win_event(t->win, &e, 0);
            if (r < 0) {            /* the Monis window is gone */
                t->win = 0;
                if (t->res) xdg_toplevel_send_close(t->res);
                break;
            }
            if (r == 0) break;
            handle_event(t, &e);
            if (!t->win) break;
        }
        if (t->close_at && (int32_t)(now - t->close_at) > 0) {
            struct wl_client *cl = t->res ? wl_resource_get_client(t->res) : NULL;
            t->close_at = 0;
            if (cl) wl_client_destroy(cl);
        }
    }
    if ((++S.tick_n & 3) == 0) {
        struct frame_cb *f, *fn;
        wl_list_for_each_safe(f, fn, &S.frames, link) {
            wl_callback_send_done(f->res, now);
            wl_resource_destroy(f->res);
        }
    }
    wl_event_source_timer_update(S.timer, 4);
    wl_display_flush_clients(S.dpy);
    return 0;
}

/* The keymap is sent as a regular file (clients mmap it MAP_PRIVATE, which Monis only
 * supports for files, not memfds). */
static int make_keymap_fd(const char *dir)
{
    char path[256];
    snprintf(path, sizeof path, "%s/.keymap", dir);
    int fd = open(path, O_RDWR | O_CREAT | O_TRUNC, 0644);
    if (fd < 0) { perror("keymap open"); exit(1); }
    if (write(fd, keymap_text, KEYMAP_SIZE) != (ssize_t)KEYMAP_SIZE) { perror("keymap write"); exit(1); }
    close(fd);
    fd = open(path, O_RDONLY);
    if (fd < 0) { perror("keymap reopen"); exit(1); }
    /* self-check: a private mapping of the file must show the same text (clients do exactly this) */
    void *m = mmap(NULL, KEYMAP_SIZE, PROT_READ, MAP_PRIVATE, fd, 0);
    fprintf(stderr, "monis-wayland: keymap %s (%zu bytes)\n",
            m != MAP_FAILED && !memcmp(m, keymap_text, KEYMAP_SIZE) ? "mmap ok" : "mmap MISMATCH/FAILED", (size_t)KEYMAP_SIZE);
    if (m != MAP_FAILED) munmap(m, KEYMAP_SIZE);
    return fd;
}

int main(void)
{
    (void)noop; (void)first_client_surface_res;
    const char *rt = getenv("XDG_RUNTIME_DIR");
    if (!rt) { setenv("XDG_RUNTIME_DIR", "/tmp/xdg", 1); rt = "/tmp/xdg"; }
    mkdir("/tmp", 0777);
    mkdir(rt, 0700);
    S.dpy = wl_display_create();
    if (!S.dpy) { fprintf(stderr, "monis-wayland: wl_display_create failed\n"); return 1; }
    S.loop = wl_display_get_event_loop(S.dpy);
    wl_list_init(&S.toplevels); wl_list_init(&S.frames); wl_list_init(&S.ptrs); wl_list_init(&S.kbds); wl_list_init(&S.dds);
    int sz = win_ctl(0, WINCTL_SCREEN, 0);
    S.sw = sz > 0 ? (sz >> 16) & 0xFFFF : 1024;
    S.sh = sz > 0 ? sz & 0xFFFF : 768;
    S.keymap_fd = make_keymap_fd(rt);
    mkdir("/tmp/fontconfig", 0777);
    wl_display_init_shm(S.dpy);
    wl_global_create(S.dpy, &wl_compositor_interface, 4, NULL, comp_bind);
    wl_global_create(S.dpy, &wl_subcompositor_interface, 1, NULL, subc_bind);
    wl_global_create(S.dpy, &wl_output_interface, 3, NULL, output_bind);
    wl_global_create(S.dpy, &wl_seat_interface, 7, NULL, seat_bind);
    wl_global_create(S.dpy, &xdg_wm_base_interface, 4, NULL, wm_bind);
    wl_global_create(S.dpy, &zxdg_decoration_manager_v1_interface, 1, NULL, decom_bind);
    wl_global_create(S.dpy, &wl_data_device_manager_interface, 3, NULL, ddm_bind);
    wl_global_create(S.dpy, &org_kde_kwin_server_decoration_manager_interface, 1, NULL, kde_dm_bind);
    const char *sock = getenv("WAYLAND_DISPLAY");
    if (wl_display_add_socket(S.dpy, sock ? sock : "wayland-0")) {
        fprintf(stderr, "monis-wayland: cannot create the socket in %s: %s\n", rt, strerror(errno));
        return 1;
    }
    S.timer = wl_event_loop_add_timer(S.loop, tick, NULL);
    wl_event_source_timer_update(S.timer, 4);
    fprintf(stderr, "monis-wayland: %dx%d, listening on %s/%s\n", S.sw, S.sh, rt, sock ? sock : "wayland-0");
    wl_display_run(S.dpy);
    wl_display_destroy(S.dpy);
    return 0;
}
