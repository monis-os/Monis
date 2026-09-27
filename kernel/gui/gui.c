/* The Monis desktop: a compositing window manager with anti-aliased text,
 * rounded windows with soft shadows, open/close/minimise animations,
 * resizable and maximisable windows, a centred taskbar and a searchable start
 * menu. Every terminal window runs on its own tty.
 * Everything here runs with interrupts disabled (IRQ handlers, syscalls). */
#include "gui.h"
#include "gfx.h"
#include "term.h"
#include "tty.h"
#include "drivers.h"
#include "sched.h"
#include "mm.h"
#include "lib.h"
#include "arch.h"
#include "persist.h"
#include "net.h"
#include <monis/theme.h>

/* ---- theme (tokens live in include/monis/theme.h; these are the local
 * short names the drawing code below uses) ---- */
#define ACCENT       THEME_ACCENT
#define ACCENT_HOVER THEME_ACCENT_HOVER
#define TITLE_FOCUS  THEME_BG_TITLE_FOCUS
#define TITLE_BLUR   THEME_BG_TITLE_BLUR
#define EDGE_FOCUS   THEME_EDGE_FOCUS
#define EDGE_BLUR    THEME_EDGE_BLUR
#define EDGE_PANEL   THEME_EDGE_PANEL
#define TEXT         THEME_TEXT
#define TEXT_DIM     THEME_TEXT_DIM
#define TITLE_TEXT_FOCUS THEME_TITLE_TEXT_FOCUS
#define TITLE_TEXT_BLUR  THEME_TITLE_TEXT_BLUR
#define TERM_BG      THEME_BG_TERM
#define PANEL_BG     THEME_BG_PANEL
#define HOVER        THEME_HOVER
#define CLOSE_HOT    THEME_CLOSE_HOT
#define CTRL_RADIUS  THEME_RADIUS_CONTROL
#define PANEL_RADIUS THEME_RADIUS_PANEL
#define DOCK_RADIUS  THEME_RADIUS_DOCK

/* ---- geometry ---- */
#define MAXWIN       16
#define TITLE_H      36
#define RADIUS       THEME_RADIUS_WINDOW
#define SHADOW       THEME_SHADOW_SIZE
#define PAD_X        8
#define PAD_Y        6
#define BTN_W        46
#define DOCK_H       THEME_DOCK_H
#define DOCK_MARGIN  THEME_DOCK_MARGIN
#define DOCK_SIDE    THEME_DOCK_SIDE
#define DOCK_ICON    THEME_DOCK_ICON
#define DOCK_GAP     THEME_DOCK_GAP
#define TRAY_W       196    /* fixed-width tray pill: wifi + volume glyphs + time/date */
#define TASKBAR_H    (THEME_DOCK_H + THEME_DOCK_MARGIN * 2)   /* reserved bottom band */
#define BAND         5
#define MIN_W        360
#define MIN_H        220
#define HIST         400
#define FRAME_MS     16
#define ANIM_MS      170
#define MENU_ANIM_MS 150
#define BLINK_MS     530
#define MENU_W       560
#define MENU_H       470
#define MENU_COLS    5
#define DBLCLICK_MS  500
#define NUM_WALLPAPERS 6   /* 0 = Bloom (default), 1..5 = the original presets */

enum { WIN_TERM, WIN_APP };
#define EVQ 64
enum { ANIM_NONE, ANIM_OPEN, ANIM_CLOSE, ANIM_MIN, ANIM_RESTORE };
enum { T_NONE, T_DESKTOP, T_ICON, T_WIN, T_START, T_TASKWIN, T_TASKBAR, T_MENU, T_MENU_ITEM,
       T_POWER, T_POPUP, T_SEARCH, T_TRAY, T_QS, T_QS_WIFI, T_QS_THEME, T_QS_BRIGHT, T_QS_POWER };
enum { P_CLIENT, P_TITLE, P_CLOSE, P_MAX, P_MIN, P_EDGE };
enum { DRAG_NONE, DRAG_MOVE, DRAG_RESIZE };
#define EDGE_L 1
#define EDGE_R 2
#define EDGE_T 4
#define EDGE_B 8

struct gwin {
    bool used, minimized, maximized, closing, hidden, destroy_after;
    int snapped;                      /* 0 none, 1 left half, 2 right half */
    int kind, icon, app;
    int x, y, w, h;
    int nx, ny, nw, nh;
    char title[48];
    struct surface content;
    struct term term;
    uint16_t *cells, *hist;
    struct tty *tty;
    uint64_t dirty[4];
    int cur_row;
    int pid;
    int anim;
    uint64_t anim_t0;
    struct surface layer;
    bool presented;                  /* WIN_APP: has the owning app ever presented a frame? */
    int owner_pid;                   /* GUI programs */
    uint32_t flags;
    struct win_event evq[EVQ];
    int evh, evn;
};

struct target {
    int kind, index, part, edges;
    struct rect r;
};

struct app_def {
    const char *name, *path, *arg1, *arg2;
    int icon;
    bool gui;                        /* opens its own window */
};

static const struct app_def apps[APP_COUNT] = {
    [APP_TERMINAL] = { "Terminal",       "/bin/sh",         NULL, NULL, ICON_TERMINAL, false },
    [APP_BROWSER]  = { "Web Browser",    "/bin/browser",    NULL, NULL, ICON_BROWSER,  true },
    [APP_FILES]    = { "Files",          "/bin/files",      NULL, NULL, ICON_FILES,    true },
    [APP_NOTES]    = { "Notes",          "/bin/notes",      NULL, NULL, ICON_EDITOR,   true },
    [APP_CALC]     = { "Calculator",     "/bin/calculator", NULL, NULL, ICON_CALC,     true },
    [APP_MONITOR]  = { "System Monitor", "/bin/monitor",    NULL, NULL, ICON_MONITOR,  true },
    [APP_SETTINGS] = { "Settings",       "/bin/settings",   NULL, NULL, ICON_SETTINGS, true },
    [APP_SNAKE]    = { "Snake",          "/bin/snake",      NULL, NULL, ICON_SNAKE,    false },
    [APP_INFO]     = { "System Info",    "/bin/sh",         "-c", "fetch; sh", ICON_INFO, false },
};

static struct gwin wins[MAXWIN];
static int zorder[MAXWIN];
static int nz;
static bool active;
static struct surface *back;
static uint32_t *wallpaper;
static uint32_t *dock_blur, *dock_scratch;   /* blurred+tinted-ready dock backdrop cache */
static int dock_blur_w, dock_blur_h;         /* dims dock_blur was last built for */
static uint32_t *tray_blur, *tray_scratch;   /* blurred backdrop cache for the tray pill */
static uint32_t *menu_blur, *menu_scratch;   /* blurred backdrop cache for the start menu */
static uint32_t *qs_blur, *qs_scratch;       /* blurred backdrop cache for the quick-settings panel */
static int qs_blur_w, qs_blur_h;
static bool locked = true;                   /* plain sign-in screen shown until Enter/click */
static uint32_t *lock_blur;                  /* one-time blurred copy of the wallpaper, full screen */
static bool show_desktop_icons;              /* Settings > Appearance > "Show desktop icons" (off by default) */
static bool dark_theme = true;               /* Quick Settings dark/light tile (visual toggle only for now) */
static int brightness = 80;                  /* Quick Settings brightness slider (visual only) */
static int W, H;

static struct rect damage;
static bool damaged, need_render;
static uint64_t last_frame, last_minute = ~0ULL, last_blink;
static bool blink_on = true;

static int mx, my;
static uint8_t mbuttons;
static int cursor_shape = CURSOR_ARROW;
static struct target hot;
static int drag_mode, drag_win, drag_dx, drag_dy, drag_edges, drag_mx, drag_my;
static struct rect drag_start, drag_rect;
static int snap_preview;   /* 0 none, 1 left, 2 right, 3 top (maximize), during DRAG_MOVE */
#define SNAP_MARGIN 6
static struct target last_click;
static uint64_t last_click_tick;
static int selected_icon = -1;
static int capture = -1;
static int wallpaper_preset;

static bool menu_open, power_popup;
static bool tray_open;
static uint64_t menu_t0;
static bool menu_closing;
static uint64_t menu_close_t0;
static char search[32];
static int search_len, menu_sel;
static int filtered[APP_COUNT], nfiltered;
static int cascade;

static int clampi(int v, int lo, int hi)
{
    return v < lo ? lo : v > hi ? hi : v;
}

bool gui_active(void)    { return active; }
bool gui_menu_open(void) { return menu_open; }

static void add_damage(struct rect r)
{
    r = rect_intersect(r, (struct rect){ 0, 0, W, H });
    if (rect_empty(r))
        return;
    damage = damaged ? rect_union(damage, r) : r;
    damaged = true;
    need_render = true;
}

/* ---- geometry ---- */

static struct rect win_rect(const struct gwin *w)    { return (struct rect){ w->x, w->y, w->w, w->h }; }
static struct rect win_outer(const struct gwin *w)
{
    int sh = THEME_SHADOW_SIZE_FOCUS + THEME_SHADOW_YOFF;
    return (struct rect){ w->x - sh - 2, w->y - sh - 2, w->w + 2 * sh + 4, w->h + 2 * sh + 8 };
}
static struct rect client_rect(const struct gwin *w) { return (struct rect){ w->x, w->y + TITLE_H, w->w, w->h - TITLE_H }; }
static struct rect button_rect(const struct gwin *w, int k)
{
    return (struct rect){ w->x + w->w - (k + 1) * BTN_W, w->y, BTN_W, TITLE_H };
}
static int taskbar_windows(int *list);

/* target geometry for a snap side: 1 = left half, 2 = right half, 3 = full (maximize) */
static struct rect snap_target(int side)
{
    int avail_h = H - TASKBAR_H;
    if (side == 1)
        return (struct rect){ 0, 0, W / 2, avail_h };
    if (side == 2)
        return (struct rect){ W / 2, 0, W - W / 2, avail_h };
    return (struct rect){ 0, 0, W, avail_h };
}

/* the floating dock: a CENTRED pill sized to its content (start button +
 * one slot per open app), never full-width. */
static struct rect taskbar_rect(void)
{
    int list[MAXWIN];
    int n = taskbar_windows(list);
    int items = 1 + n;
    int content = items * DOCK_ICON + (items - 1) * DOCK_GAP;
    int w = content + 2 * DOCK_MARGIN;
    return (struct rect){ (W - w) / 2, H - DOCK_H - DOCK_MARGIN, w, DOCK_H };
}
/* the separate system-tray pill, bottom right: wifi + volume + time/date */
static struct rect tray_rect(void)
{
    return (struct rect){ W - TRAY_W - DOCK_SIDE, H - DOCK_H - DOCK_MARGIN, TRAY_W, DOCK_H };
}
static struct rect icon_rect(int i)
{
    int per = MAX(1, (H - TASKBAR_H - 14) / 96);
    return (struct rect){ 14 + (i / per) * 100, 14 + (i % per) * 96, 92, 88 };
}
static struct rect menu_rect(void)    { return (struct rect){ (W - MENU_W) / 2, H - TASKBAR_H - MENU_H - 10, MENU_W, MENU_H }; }
static struct rect menu_outer(void)
{
    struct rect m = menu_rect();
    return (struct rect){ m.x - 20, m.y - 20, m.w + 40, m.h + 44 };
}
static struct rect search_rect(void)
{
    struct rect m = menu_rect();
    return (struct rect){ m.x + 24, m.y + 20, m.w - 48, 38 };
}
static struct rect menu_item_rect(int k)
{
    struct rect m = menu_rect();
    int x0 = m.x + (MENU_W - MENU_COLS * 100) / 2;
    return (struct rect){ x0 + (k % MENU_COLS) * 100, m.y + 104 + (k / MENU_COLS) * 92, 100, 88 };
}
static struct rect power_rect(void)
{
    struct rect m = menu_rect();
    return (struct rect){ m.x + m.w - 64, m.y + m.h - 54, 44, 44 };
}
static struct rect popup_rect(void)
{
    struct rect p = power_rect();
    return (struct rect){ p.x - 132, p.y - 96, 176, 90 };
}
static struct rect popup_item_rect(int i)
{
    struct rect p = popup_rect();
    return (struct rect){ p.x + 6, p.y + 6 + i * 40, p.w - 12, 38 };
}

/* ---- quick settings (opens above the tray pill) ---- */
#define QS_W 260
#define QS_WIFI_H   56
#define QS_THEME_H  48
#define QS_BRIGHT_H 48
#define QS_POWER_H  48
#define QS_H (16 + QS_WIFI_H + 8 + QS_THEME_H + 8 + QS_BRIGHT_H + 10 + QS_POWER_H + 12)

static struct rect qs_rect(void)
{
    struct rect tr = tray_rect();
    return (struct rect){ tr.x + tr.w - QS_W, tr.y - 10 - QS_H, QS_W, QS_H };
}
static struct rect qs_wifi_rect(void)
{
    struct rect q = qs_rect();
    return (struct rect){ q.x + 12, q.y + 12, q.w - 24, QS_WIFI_H };
}
static struct rect qs_theme_rect(void)
{
    struct rect w = qs_wifi_rect();
    return (struct rect){ w.x, w.y + w.h + 8, w.w, QS_THEME_H };
}
static struct rect qs_bright_rect(void)
{
    struct rect t = qs_theme_rect();
    return (struct rect){ t.x, t.y + t.h + 8, t.w, QS_BRIGHT_H };
}
static struct rect qs_power_button_rect(int i)
{
    struct rect b = qs_bright_rect();
    int y = b.y + b.h + 10;
    int bw = (b.w - 10) / 2;
    return (struct rect){ b.x + i * (bw + 10), y, bw, QS_POWER_H };
}

static int taskbar_windows(int *list)
{
    int n = 0;
    for (int i = 0; i < MAXWIN; i++)
        if (wins[i].used && !wins[i].closing)
            list[n++] = i;
    return n;
}

static struct rect task_item_rect(int k, int n)
{
    int items = n + 1;
    int content = items * DOCK_ICON + (items - 1) * DOCK_GAP;
    struct rect tb = taskbar_rect();
    (void)content;
    return (struct rect){ tb.x + DOCK_MARGIN + k * (DOCK_ICON + DOCK_GAP), tb.y + (DOCK_H - DOCK_ICON) / 2,
                          DOCK_ICON, DOCK_ICON };
}

/* ---- stacking and focus ---- */

static bool shown(const struct gwin *w)
{
    return w->used && !w->minimized && !w->hidden;
}

static int focused(void)
{
    for (int i = nz - 1; i >= 0; i--) {
        struct gwin *w = &wins[zorder[i]];
        if (shown(w) && !w->closing)
            return zorder[i];
    }
    return -1;
}

static void z_remove(int wi)
{
    for (int i = 0; i < nz; i++) {
        if (zorder[i] == wi) {
            memmove(&zorder[i], &zorder[i + 1], (size_t)(nz - i - 1) * sizeof zorder[0]);
            nz--;
            return;
        }
    }
}

static void dirty_row(struct gwin *w, int row)
{
    if (row >= 0 && row < 256)
        w->dirty[row >> 6] |= 1ULL << (row & 63);
    need_render = true;
}

static void dirty_all(struct gwin *w)
{
    for (int i = 0; i < 4; i++)
        w->dirty[i] = ~0ULL;
    need_render = true;
}

static void mark_cursor(struct gwin *w)
{
    if (w->kind == WIN_TERM) {
        dirty_row(w, w->cur_row);
        dirty_row(w, w->term.cy);
    }
}

static void focus(int wi)
{
    int old = focused();
    z_remove(wi);
    zorder[nz++] = wi;
    if (old == wi)
        return;
    if (old >= 0) {
        add_damage(win_outer(&wins[old]));
        mark_cursor(&wins[old]);
    }
    add_damage(win_outer(&wins[wi]));
    mark_cursor(&wins[wi]);
    add_damage(taskbar_rect());
    blink_on = true;
}

struct tty *gui_focus_tty(void)
{
    int f = focused();
    return f >= 0 ? wins[f].tty : NULL;
}

/* ---- terminal windows ---- */

static void wt_draw(struct term *t, int x, int y)
{
    dirty_row(t->ctx, y);
}

static void wt_refresh(struct term *t)
{
    dirty_all(t->ctx);
}

static void wt_cursor(struct term *t)
{
    struct gwin *w = t->ctx;
    mark_cursor(w);
    blink_on = true;
}

static const struct term_ops win_term_ops = { wt_draw, wt_refresh, wt_cursor };

static void render_cell(struct gwin *w, int col, int row, bool cursor)
{
    uint16_t c = term_view_cell(&w->term, col, row);
    uint8_t ch = (uint8_t)c;
    uint32_t fg = term_palette[(c >> 8) & 15], bg = term_palette[(c >> 12) & 15];
    if (cursor) {
        fg = TERM_BG;
        bg = 0xD8DCE4;
    }
    int px = PAD_X + col * 8, py = PAD_Y + row * 16;
    gfx_fill(&w->content, px, py, 8, 16, bg);
    if (ch >= 0xB0 && ch <= 0xDF) {
        gfx_char_t(&w->content, px, py, ch, fg, 1, 255);        /* box drawing: pixel exact */
    } else if (ch > ' ') {
        text_glyph(&w->content, px, py, &font_mono, ch, fg);
    }
}

static void render_rows(struct gwin *w, bool has_focus)
{
    int lo = -1, hi = -1;
    bool cur_vis = has_focus && blink_on && term_cursor_visible(&w->term);
    for (int r = 0; r < w->term.rows; r++) {
        if (!(w->dirty[r >> 6] & (1ULL << (r & 63))))
            continue;
        for (int col = 0; col < w->term.cols; col++)
            render_cell(w, col, r, cur_vis && r == w->term.cy && col == w->term.cx);
        if (lo < 0)
            lo = r;
        hi = r;
    }
    memset(w->dirty, 0, sizeof w->dirty);
    if (cur_vis)
        w->cur_row = w->term.cy;
    if (lo >= 0 && shown(w)) {
        struct rect c = client_rect(w);
        add_damage((struct rect){ c.x, c.y + PAD_Y + lo * 16, c.w, (hi - lo + 1) * 16 });
    }
}

static void render_windows(void)
{
    int f = focused();
    for (int i = 0; i < MAXWIN; i++)
        if (wins[i].used && wins[i].kind == WIN_TERM)
            render_rows(&wins[i], i == f);
}

static bool alloc_term_buffers(struct gwin *w, int cw, int ch, bool resize)
{
    int cols = clampi((cw - 2 * PAD_X) / 8, 20, 250);
    int rows = clampi((ch - 2 * PAD_Y) / 16, 5, 250);
    uint16_t *cells = kmalloc((size_t)cols * rows * 2);
    uint16_t *hist = kmalloc((size_t)HIST * cols * 2);
    uint32_t *px = kmalloc((size_t)cw * ch * 4);
    if (!cells || !hist || !px) {
        kfree(cells);
        kfree(hist);
        kfree(px);
        return false;
    }
    if (resize) {
        term_resize(&w->term, cols, rows, cells, hist, HIST);
        kfree(w->cells);
        kfree(w->hist);
        kfree(w->content.px);
    } else {
        term_init(&w->term, cols, rows, cells, hist, HIST, &win_term_ops, w);
    }
    w->cells = cells;
    w->hist = hist;
    w->content = (struct surface){ px, cw, ch, cw, { 0, 0, cw, ch } };
    gfx_fill(&w->content, 0, 0, cw, ch, TERM_BG);
    dirty_all(w);
    return true;
}

/* ---- animations ---- */

static void start_anim(struct gwin *w, int kind)
{
    w->anim = kind;
    w->anim_t0 = timer_ticks();
    if (!w->layer.px || w->layer.w != w->w || w->layer.h != w->h) {
        kfree(w->layer.px);
        w->layer.px = kmalloc((size_t)w->w * w->h * 4);
        w->layer = (struct surface){ w->layer.px, w->w, w->h, w->w, { 0, 0, w->w, w->h } };
    }
    if (!w->layer.px)
        w->anim = ANIM_NONE;
    need_render = true;
}

/* 0..256, eased out */
static int anim_progress(const struct gwin *w)
{
    uint64_t t = timer_ticks() - w->anim_t0;
    int p = t >= ANIM_MS ? 256 : (int)(t * 256 / ANIM_MS);
    return 256 - (256 - p) * (256 - p) / 256;
}

static struct rect anim_area(const struct gwin *w)
{
    struct rect o = win_outer(w);
    o.h += 44;
    return o;
}

/* ---- events for GUI programs ---- */

static bool resizable(const struct gwin *w)
{
    return w->kind == WIN_TERM || (w->flags & WIN_RESIZABLE);
}

static void push_event(struct gwin *w, const struct win_event *ev)
{
    if (w->kind != WIN_APP)
        return;
    if (ev->type == WEV_MOUSE_MOVE && w->evn) {
        struct win_event *last = &w->evq[(w->evh + w->evn - 1) % EVQ];
        if (last->type == WEV_MOUSE_MOVE) {
            *last = *ev;
            return;
        }
    }
    if (w->evn == EVQ) {
        w->evh = (w->evh + 1) % EVQ;
        w->evn--;
    }
    w->evq[(w->evh + w->evn) % EVQ] = *ev;
    w->evn++;
    wakeup(w);
}

static void push_simple(struct gwin *w, uint32_t type, int x, int y)
{
    struct win_event ev;
    memset(&ev, 0, sizeof ev);
    ev.type = type;
    ev.x = x;
    ev.y = y;
    ev.buttons = mbuttons;
    ev.mods = (uint32_t)keyboard_mods();
    push_event(w, &ev);
}

static bool app_resize(struct gwin *w, int cw, int ch)
{
    uint32_t *px = kmalloc((size_t)cw * ch * 4);
    if (!px)
        return false;
    kfree(w->content.px);
    w->content = (struct surface){ px, cw, ch, cw, { 0, 0, cw, ch } };
    gfx_fill(&w->content, 0, 0, cw, ch, THEME_BG_PANEL);
    w->presented = false;
    struct win_event ev;
    memset(&ev, 0, sizeof ev);
    ev.type = WEV_RESIZE;
    ev.w = cw;
    ev.h = ch;
    push_event(w, &ev);
    return true;
}

/* ---- window lifetime ---- */

static void win_destroy(int wi)
{
    struct gwin *w = &wins[wi];
    if (!w->used)
        return;
    add_damage(anim_area(w));
    add_damage(taskbar_rect());
    z_remove(wi);
    if (w->tty)
        tty_detach(w->tty);
    kfree(w->content.px);
    kfree(w->cells);
    kfree(w->hist);
    kfree(w->layer.px);
    if (drag_win == wi)
        drag_mode = DRAG_NONE;
    if (capture == wi)
        capture = -1;
    if ((hot.kind == T_WIN || hot.kind == T_TASKWIN) && hot.index == wi)
        hot.kind = T_NONE;
    wakeup(w);
    memset(w, 0, sizeof *w);
    int f = focused();
    if (f >= 0) {
        add_damage(win_outer(&wins[f]));
        mark_cursor(&wins[f]);
    }
}

void gui_owner_exited(void *win)
{
    struct gwin *w = win;
    if (w < wins || w >= wins + MAXWIN || !w->used)
        return;
    int wi = (int)(w - wins);
    if (w->hidden || w->minimized) {
        win_destroy(wi);
        return;
    }
    w->destroy_after = true;
    if (!w->closing) {
        w->closing = true;
        start_anim(w, ANIM_CLOSE);
        if (w->anim == ANIM_NONE)
            win_destroy(wi);
    }
    add_damage(taskbar_rect());
}

static void close_window(int wi)
{
    struct gwin *w = &wins[wi];
    if (w->closing)
        return;
    bool alive = false;
    if (w->tty) {
        for (struct task *t = task_list; t; t = t->next) {
            if (t->tty == w->tty && t->state != TASK_ZOMBIE && t->pid > 1) {
                proc_kill(t->pid, 129);
                alive = true;
            }
        }
    }
    if (drag_win == wi)
        drag_mode = DRAG_NONE;
    w->closing = true;
    w->destroy_after = !alive;
    start_anim(w, ANIM_CLOSE);
    if (w->anim == ANIM_NONE) {
        if (w->destroy_after)
            win_destroy(wi);
        else
            w->hidden = true;
    }
    add_damage(taskbar_rect());
}

static void set_geometry(int wi, int x, int y, int ww, int wh)
{
    struct gwin *w = &wins[wi];
    add_damage(win_outer(w));
    if (ww != w->w || wh != w->h) {
        if (w->kind == WIN_APP) {
            if (!app_resize(w, ww, wh - TITLE_H))
                return;
        } else if (!alloc_term_buffers(w, ww, wh - TITLE_H, true)) {
            return;
        }
    }
    w->x = x;
    w->y = y;
    w->w = ww;
    w->h = wh;
    add_damage(win_outer(w));
}

static void toggle_max(int wi)
{
    struct gwin *w = &wins[wi];
    if (!resizable(w))
        return;
    if (!w->maximized) {
        if (!w->snapped) {
            w->nx = w->x;
            w->ny = w->y;
            w->nw = w->w;
            w->nh = w->h;
        }
        w->snapped = 0;
        w->maximized = true;
        set_geometry(wi, 0, 0, W, H - TASKBAR_H);
    } else {
        w->maximized = false;
        set_geometry(wi, w->nx, w->ny, w->nw, w->nh);
    }
}

static void minimize(int wi)
{
    struct gwin *w = &wins[wi];
    start_anim(w, ANIM_MIN);
    if (w->anim == ANIM_NONE)
        w->minimized = true;
    int f = -1;
    for (int i = nz - 1; i >= 0; i--)
        if (zorder[i] != wi && shown(&wins[zorder[i]]) && !wins[zorder[i]].closing) {
            f = zorder[i];
            break;
        }
    z_remove(wi);
    memmove(&zorder[1], &zorder[0], (size_t)nz * sizeof zorder[0]);   /* to the bottom */
    zorder[0] = wi;
    nz++;
    if (f >= 0)
        mark_cursor(&wins[f]);
    add_damage(taskbar_rect());
}

static void restore(int wi)
{
    struct gwin *w = &wins[wi];
    if (w->minimized) {
        w->minimized = false;
        start_anim(w, ANIM_RESTORE);
    }
    focus(wi);
    add_damage(win_outer(w));
}

int gui_launch(int app)
{
    if (!active || app < 0 || app >= APP_COUNT)
        return -1;
    if (apps[app].gui) {
        char *argv[2] = { (char *)apps[app].path, NULL };
        return proc_spawn(apps[app].path, argv, 1, tty_console(), 1) < 0 ? -1 : 0;
    }
    int wi = -1;
    for (int i = 0; i < MAXWIN; i++)
        if (!wins[i].used) {
            wi = i;
            break;
        }
    if (wi < 0)
        return -1;
    struct gwin *w = &wins[wi];
    memset(w, 0, sizeof *w);
    int cw = 80 * 8 + 2 * PAD_X, ch = 25 * 16 + 2 * PAD_Y;
    if (!alloc_term_buffers(w, cw, ch, false))
        return -1;
    w->used = true;
    w->kind = WIN_TERM;
    w->app = app;
    w->icon = apps[app].icon;
    strlcpy(w->title, apps[app].name, sizeof w->title);
    w->w = cw;
    w->h = ch + TITLE_H;
    int n = cascade++ % 6;
    w->x = clampi((W - w->w) / 2 - 70 + n * 30, 0, MAX(0, W - w->w));
    w->y = clampi(36 + n * 30, 0, MAX(0, H - TASKBAR_H - w->h));
    w->tty = tty_alloc(&w->term, w);
    if (!w->tty) {
        win_destroy(wi);
        return -1;
    }
    zorder[nz++] = wi;
    focus(wi);
    start_anim(w, ANIM_OPEN);
    add_damage(taskbar_rect());

    const struct app_def *a = &apps[app];
    char *argv[4];
    int argc = 0;
    argv[argc++] = (char *)a->path;
    if (a->arg1)
        argv[argc++] = (char *)a->arg1;
    if (a->arg2)
        argv[argc++] = (char *)a->arg2;
    argv[argc] = NULL;
    int pid = proc_spawn(a->path, argv, argc, w->tty, 1);
    if (pid < 0) {
        char msg[96];
        int len = ksnprintf(msg, sizeof msg, "\x1b[1;31mCannot start %s (error %d)\x1b[0m\r\n", a->path, pid);
        term_write(&w->term, msg, (size_t)len);
        return wi;
    }
    w->pid = pid;
    w->tty->owner_pid = pid;
    w->tty->fg_pgid = pid;
    return wi;
}

void gui_cycle_focus(void)
{
    if (!active)
        return;
    for (int i = 0; i < nz; i++) {
        struct gwin *w = &wins[zorder[i]];
        if (w->used && !w->closing && !w->hidden && zorder[i] != focused()) {
            restore(zorder[i]);
            return;
        }
    }
}

void gui_close_focused(void)
{
    int f = focused();
    if (!active || f < 0)
        return;
    if (wins[f].kind == WIN_APP)
        push_simple(&wins[f], WEV_CLOSE, 0, 0);
    else
        close_window(f);
}

/* ---- the start menu ---- */

static bool contains_ci(const char *hay, const char *needle)
{
    for (; *hay; hay++) {
        const char *h = hay, *n = needle;
        while (*h && *n && (*h | 0x20) == (*n | 0x20)) {
            h++;
            n++;
        }
        if (!*n)
            return true;
    }
    return !*needle;
}

static void refilter(void)
{
    nfiltered = 0;
    for (int i = 0; i < APP_COUNT; i++)
        if (contains_ci(apps[i].name, search))
            filtered[nfiltered++] = i;
    menu_sel = nfiltered ? 0 : -1;
}

static void set_menu(bool open)
{
    if (menu_open == open)
        return;
    menu_open = open;
    if (open) {
        menu_closing = false;
        power_popup = false;
        search_len = 0;
        search[0] = 0;
        refilter();
        menu_t0 = timer_ticks();
    } else {
        menu_closing = true;                 /* fade out instead of vanishing instantly */
        menu_close_t0 = timer_ticks();
    }
    add_damage(menu_outer());
    add_damage(taskbar_rect());
}

static void build_qs_blur(void);

static void set_tray(bool open)
{
    if (tray_open == open)
        return;
    tray_open = open;
    if (open)
        build_qs_blur();
    add_damage(qs_rect());
    add_damage((struct rect){ qs_rect().x - 20, qs_rect().y - 20, qs_rect().w + 40, qs_rect().h + 40 });
    add_damage(tray_rect());
}

void gui_toggle_menu(void)
{
    if (active && !locked)
        set_menu(!menu_open);
}

static void message_screen(const char *line1, const char *line2)
{
    struct surface *s = back;
    s->clip = (struct rect){ 0, 0, W, H };
    gfx_vgradient(s, 0, 0, W, H, 0x141B2E, 0x0B0E17);
    gfx_image(s, W / 2 - 24, H / 2 - 90, &icons[ICON_LOGO][ICON_48], 255);
    text_draw_center(s, (struct rect){ 0, H / 2 - 20, W, 30 }, &font_large, line1, TEXT);
    if (line2)
        text_draw_center(s, (struct rect){ 0, H / 2 + 16, W, 20 }, &font_ui, line2, TEXT_DIM);
    fb_blit((struct rect){ 0, 0, W, H });
}

static void power_action(int which)
{
    if (which == 0) {
        message_screen("Restarting...", "Saving your files");
        persist_save();
        power_reboot();
    }
    message_screen("Shutting down...", "Saving your files");
    persist_save();
    power_off();
    message_screen("It is now safe to turn off your computer.", "Hold the power button for a few seconds");
    cli();
    for (;;)
        hlt();
}

static void launch_selected(void)
{
    if (menu_sel >= 0 && menu_sel < nfiltered) {
        int app = filtered[menu_sel];
        set_menu(false);
        gui_launch(app);
    }
}

void gui_menu_key(int key)
{
    if (!menu_open)
        return;
    int old = menu_sel;
    switch (key) {
    case MENU_KEY_ESC:
        if (power_popup) {
            power_popup = false;
            add_damage(menu_outer());
        } else {
            set_menu(false);
        }
        return;
    case MENU_KEY_ENTER:
        launch_selected();
        return;
    case MENU_KEY_LEFT:  if (menu_sel > 0) menu_sel--; break;
    case MENU_KEY_RIGHT: if (menu_sel + 1 < nfiltered) menu_sel++; break;
    case MENU_KEY_UP:    if (menu_sel >= MENU_COLS) menu_sel -= MENU_COLS; break;
    case MENU_KEY_DOWN:  if (menu_sel + MENU_COLS < nfiltered) menu_sel += MENU_COLS; break;
    }
    if (old != menu_sel)
        add_damage(menu_rect());
}

void gui_menu_char(char c)
{
    if (!menu_open)
        return;
    if (c == '\b' || c == 0x7F) {
        if (search_len)
            search[--search_len] = 0;
    } else if ((uint8_t)c >= 32 && (uint8_t)c < 127 && search_len < (int)sizeof search - 1) {
        search[search_len++] = c;
        search[search_len] = 0;
    } else {
        return;
    }
    refilter();
    add_damage(menu_rect());
}

/* ---- drawing ---- */

/* Blurs the wallpaper pixels under the dock into dock_blur (a naive
 * separable box blur -- cheap, and only ever recomputed when the
 * wallpaper changes, never per frame). */
static void box_blur_line(const uint32_t *src, uint32_t *dst, int n, int stride, int r)
{
    for (int i = 0; i < n; i++) {
        int rs = 0, gs = 0, bs = 0, cnt = 0;
        for (int k = -r; k <= r; k++) {
            int j = clampi(i + k, 0, n - 1);
            uint32_t c = src[(size_t)j * stride];
            rs += (int)((c >> 16) & 0xFF);
            gs += (int)((c >> 8) & 0xFF);
            bs += (int)(c & 0xFF);
            cnt++;
        }
        dst[(size_t)i * stride] = ((uint32_t)(rs / cnt) << 16) | ((uint32_t)(gs / cnt) << 8) | (uint32_t)(bs / cnt);
    }
}

/* Blurs the wallpaper under rect `rr` into dst (via scratch), an acrylic
 * backdrop: cheap, and only ever recomputed when its rect or the wallpaper
 * changes -- never per frame. dst/scratch must hold at least rr.w*rr.h px. */
static void blur_region(uint32_t *dst, uint32_t *scratch, struct rect rr, int radius)
{
    if (!dst || !scratch || rr.w <= 0 || rr.h <= 0)
        return;
    int w = rr.w, h = rr.h;
    for (int y = 0; y < h; y++)
        memcpy(&scratch[(size_t)y * w], &wallpaper[(size_t)(rr.y + y) * W + rr.x], (size_t)w * 4);
    for (int y = 0; y < h; y++)
        box_blur_line(&scratch[(size_t)y * w], &dst[(size_t)y * w], w, 1, radius);
    for (int x = 0; x < w; x++)
        box_blur_line(&dst[x], &scratch[x], h, w, radius);
    memcpy(dst, scratch, (size_t)w * h * 4);
}

static void build_dock_blur(void)
{
    struct rect tb = taskbar_rect();
    if (tb.w == dock_blur_w && tb.h == dock_blur_h)
        return;
    dock_blur_w = tb.w;
    dock_blur_h = tb.h;
    blur_region(dock_blur, dock_scratch, tb, 10);
}

static void build_tray_blur(void)
{
    blur_region(tray_blur, tray_scratch, tray_rect(), 10);
}

static void build_menu_blur(void)
{
    blur_region(menu_blur, menu_scratch, menu_rect(), 12);
}

/* Recomputed only when the quick-settings panel actually opens (a size/
 * visibility change), not per frame. */
static void build_qs_blur(void)
{
    struct rect q = qs_rect();
    if (q.w == qs_blur_w && q.h == qs_blur_h && qs_blur)
        return;
    qs_blur_w = q.w;
    qs_blur_h = q.h;
    blur_region(qs_blur, qs_scratch, q, 12);
}

/* cheap deterministic per-pixel noise, used only to dither the bloom
 * wallpaper's smooth gradients by +-1 LSB so they don't band */
static uint32_t bloom_hash(int x, int y)
{
    uint32_t h = (uint32_t)(x * 374761393 + y * 668265263);
    h = (h ^ (h >> 13)) * 1274126177u;
    return h ^ (h >> 16);
}

/* Preset 0 (default): a macOS/Windows-11-style "bloom" wallpaper -- a deep
 * navy base with 4-5 large, heavily soft colour blobs and +-1 LSB dithering
 * against banding. */
static void build_bloom_wallpaper(void)
{
    const uint32_t base_top = 0x0B1020, base_bot = 0x060811;
    struct { int x, y, r; uint32_t c; int strength; } blob[5] = {
        { W * 22 / 100, H * 18 / 100, H * 95 / 100,  0x4F46E5, 60 },   /* indigo  */
        { W * 82 / 100, H * 12 / 100, H * 90 / 100,  0x7C3AED, 58 },   /* violet  */
        { W * 12 / 100, H * 82 / 100, H * 100 / 100, 0x0EA5E9, 52 },   /* teal    */
        { W * 88 / 100, H * 80 / 100, H * 95 / 100,  0xDB2777, 40 },   /* magenta */
        { W * 50 / 100, H * 50 / 100, H * 135 / 100, 0x7C3AED, 26 },   /* soft centre wash */
    };
    for (int y = 0; y < H; y++) {
        uint32_t base = rgb_mix(base_top, base_bot, y * 255 / (H - 1));
        for (int x = 0; x < W; x++) {
            int r = (base >> 16) & 0xFF, g = (base >> 8) & 0xFF, b = base & 0xFF;
            for (int k = 0; k < 5; k++) {
                int64_t dx = x - blob[k].x, dy = y - blob[k].y;
                int64_t d2 = dx * dx + dy * dy, r2 = (int64_t)blob[k].r * blob[k].r;
                if (d2 >= r2)
                    continue;
                int t = (int)(256 - d2 * 256 / r2);
                t = t * t >> 8;                          /* heavy soft falloff: a "blur" without a blur pass */
                int s = t * blob[k].strength >> 8;
                r += (int)((blob[k].c >> 16) & 0xFF) * s >> 8;
                g += (int)((blob[k].c >> 8) & 0xFF) * s >> 8;
                b += (int)(blob[k].c & 0xFF) * s >> 8;
            }
            int n = (int)(bloom_hash(x, y) & 3) - 1;     /* -1..2, biased dither */
            r = clampi(r + n, 0, 255);
            g = clampi(g + n, 0, 255);
            b = clampi(b + n, 0, 255);
            wallpaper[(size_t)y * W + x] = ((uint32_t)r << 16) | ((uint32_t)g << 8) | (uint32_t)b;
        }
    }
}

static void build_wallpaper(void)
{
    static const uint32_t palettes[NUM_WALLPAPERS - 1][5] = {
        { 0x141B2E, 0x0A0D16, 0x3D6BD8, 0x7B4FD1, 0x1FA6A0 },   /* night    */
        { 0x2A1628, 0x120A12, 0xE0703A, 0xC0306A, 0x6A3FD0 },   /* sunset   */
        { 0x0F2420, 0x07110F, 0x2FA36B, 0x1F7FA6, 0x9BC53D },   /* forest   */
        { 0x1A1533, 0x0A0818, 0x6C5CE7, 0xE84393, 0x00CEC9 },   /* aurora   */
        { 0x101827, 0x090D14, 0x2563EB, 0x38BDF8, 0x818CF8 },   /* modern blue */
    };
    if (wallpaper_preset == 0) {
        build_bloom_wallpaper();
    } else {
    const uint32_t *pal = palettes[wallpaper_preset - 1];
    struct { int x, y, r; uint32_t c; int strength; } glow[3] = {
        { W * 3 / 4, H / 4, H * 9 / 10, pal[2], 150 },
        { W / 5, H * 4 / 5, H * 7 / 10, pal[3], 110 },
        { W / 2, H + H / 5, H * 6 / 10, pal[4], 80 },
    };
    for (int y = 0; y < H; y++) {
        uint32_t base = rgb_mix(pal[0], pal[1], y * 255 / (H - 1));
        for (int x = 0; x < W; x++) {
            int r = (base >> 16) & 0xFF, g = (base >> 8) & 0xFF, b = base & 0xFF;
            for (int k = 0; k < 3; k++) {
                int64_t dx = x - glow[k].x, dy = y - glow[k].y;
                int64_t d2 = dx * dx + dy * dy, r2 = (int64_t)glow[k].r * glow[k].r;
                if (d2 >= r2)
                    continue;
                int t = (int)(256 - d2 * 256 / r2);
                t = t * t >> 8;
                int s = t * glow[k].strength >> 8;
                r += (int)((glow[k].c >> 16) & 0xFF) * s >> 8;
                g += (int)((glow[k].c >> 8) & 0xFF) * s >> 8;
                b += (int)(glow[k].c & 0xFF) * s >> 8;
            }
            wallpaper[(size_t)y * W + x] = ((uint32_t)MIN(r, 255) << 16) | ((uint32_t)MIN(g, 255) << 8) | (uint32_t)MIN(b, 255);
        }
    }
    }
    struct surface ws = { wallpaper, W, H, W, { 0, 0, W, H } };
    const char *mark = "Monis";
    text_draw_a(&ws, W - text_width(&font_large, mark) - 28, H - TASKBAR_H - 56, &font_large, mark, 0xFFFFFF, 60);
    dock_blur_w = dock_blur_h = 0;   /* force a rebuild: the wallpaper under the dock/tray/menu changed */
    build_dock_blur();
    build_tray_blur();
    build_menu_blur();
}

/* Built once (the wallpaper is static for the session): a heavily blurred
 * full-screen copy for the plain sign-in screen. */
static void build_lock_blur(void)
{
    if (lock_blur)
        return;
    lock_blur = kmalloc((size_t)W * H * 4);
    if (!lock_blur)
        return;
    /* Blur a downsampled (1/4 size) copy -- box_blur_line is O(n*radius),
     * so blurring the full 1920x1080 screen directly is far too slow for
     * a one-time boot step. Blur small, then nearest-upscale back out. */
    int dw = MAX(1, W / 4), dh = MAX(1, H / 4);
    uint32_t *down = kmalloc((size_t)dw * dh * 4);
    uint32_t *scratch = kmalloc((size_t)dw * dh * 4);
    if (!down || !scratch) {
        kfree(down);
        kfree(scratch);
        kfree(lock_blur);
        lock_blur = NULL;
        return;
    }
    for (int y = 0; y < dh; y++)
        for (int x = 0; x < dw; x++)
            down[(size_t)y * dw + x] = wallpaper[(size_t)MIN(y * 4, H - 1) * W + MIN(x * 4, W - 1)];
    for (int y = 0; y < dh; y++)
        box_blur_line(&down[(size_t)y * dw], &scratch[(size_t)y * dw], dw, 1, 6);
    for (int x = 0; x < dw; x++)
        box_blur_line(&scratch[x], &down[x], dh, dw, 6);
    for (int y = 0; y < H; y++) {
        int sy = MIN(y / 4, dh - 1);
        for (int x = 0; x < W; x++)
            lock_blur[(size_t)y * W + x] = down[(size_t)sy * dw + MIN(x / 4, dw - 1)];
    }
    kfree(down);
    kfree(scratch);
}

/* Plain placeholder sign-in screen: blurred wallpaper, a clock, the date,
 * and "Press Enter or click to sign in". No password, no further styling --
 * this is a stand-in until the new design language lands. */
static void draw_lock_screen(struct surface *s)
{
    if (lock_blur) {
        for (int y = 0; y < H; y++)
            memcpy(&s->px[(size_t)y * s->stride], &lock_blur[(size_t)y * W], (size_t)W * 4);
    } else {
        for (int y = 0; y < H; y++)
            memcpy(&s->px[(size_t)y * s->stride], &wallpaper[(size_t)y * W], (size_t)W * 4);
    }
    gfx_rrect(s, 0, 0, W, H, 0, 0x000000, 90);

    struct rtc_time tm;
    rtc_to_time(rtc_now(), &tm);
    char hm[8], date[24];
    ksnprintf(hm, sizeof hm, "%02u:%02u", tm.hour, tm.minute);
    ksnprintf(date, sizeof date, "%02u.%02u.%04u", tm.day, tm.month, tm.year);

    int cy = H / 2 - 100;
    text_draw_center(s, (struct rect){ 0, cy, W, font_large.line_h }, &font_large, hm, 0xFFFFFF);
    text_draw_center(s, (struct rect){ 0, cy + font_large.line_h + 8, W, 20 }, &font_ui, date, 0xD8DCE6);
    text_draw_center(s, (struct rect){ 0, H / 2 + 60, W, 20 }, &font_ui,
                      "Press Enter or click to sign in", 0xB8BEC9);
}

static void shadow_text(struct surface *s, int x, int y, const struct font *f, const char *str, uint32_t c)
{
    text_draw_a(s, x + 1, y + 1, f, str, 0x000000, 150);
    text_draw(s, x, y, f, str, c);
}

static void draw_icon_label(struct surface *s, struct rect r, int y, const char *name)
{
    int w = text_width(&font_ui, name);
    if (w <= r.w - 4) {
        shadow_text(s, r.x + (r.w - w) / 2, y, &font_ui, name, TEXT);
        return;
    }
    const char *sp = strchr(name, ' ');
    char first[24];
    int fl = sp ? MIN((int)(sp - name), 23) : MIN((int)strlen(name), 23);
    memcpy(first, name, (size_t)fl);
    first[fl] = 0;
    shadow_text(s, r.x + (r.w - text_width(&font_ui, first)) / 2, y, &font_ui, first, TEXT);
    if (sp)
        shadow_text(s, r.x + (r.w - text_width(&font_ui, sp + 1)) / 2, y + 15, &font_ui, sp + 1, TEXT);
}

static void draw_icons(struct surface *s)
{
    if (!show_desktop_icons)
        return;
    for (int i = 0; i < APP_COUNT; i++) {
        struct rect r = icon_rect(i);
        if (rect_empty(rect_intersect(r, s->clip)))
            continue;
        bool sel = selected_icon == i, hv = hot.kind == T_ICON && hot.index == i;
        if (sel)
            gfx_rrect(s, r.x, r.y, r.w, r.h, 8, ACCENT, 70);
        else if (hv)
            gfx_rrect(s, r.x, r.y, r.w, r.h, 8, 0xFFFFFF, 30);
        gfx_image(s, r.x + (r.w - 48) / 2, r.y + 6, &icons[apps[i].icon][ICON_48], 255);
        draw_icon_label(s, r, r.y + 56, apps[i].name);
    }
}

/* Windows 11-style caption buttons: 46x36 hit areas, 10px glyphs drawn with
 * 1px lines. Hover: white @8% for minimise/maximise; close hovers solid red
 * with a white glyph. */
static void title_button(struct surface *s, struct rect r, int part, bool hotb, bool fcs, bool maxed, bool last)
{
    uint32_t glyph = fcs ? TITLE_TEXT_FOCUS : TITLE_TEXT_BLUR;
    if (hotb) {
        if (part == P_CLOSE) {
            gfx_rrect_ex(s, r.x, r.y, r.w, r.h, last ? RADIUS : 0, CLOSE_HOT, CLOSE_HOT, 255, CORNER_TR);
            glyph = 0xFFFFFF;
        } else {
            gfx_rrect_ex(s, r.x, r.y, r.w, r.h, 0, 0xFFFFFF, 0xFFFFFF, THEME_HOVER_A, 0);
        }
    }
    int cx = r.x + r.w / 2, cy = r.y + r.h / 2;
    if (part == P_CLOSE) {
        gfx_line_aa(s, cx - 5, cy - 5, cx + 5, cy + 5, glyph, 255);
        gfx_line_aa(s, cx + 5, cy - 5, cx - 5, cy + 5, glyph, 255);
    } else if (part == P_MAX) {
        if (maxed) {
            gfx_rrect_outline(s, cx - 3, cy - 6, 9, 9, 1, glyph, 255);
            gfx_fill(s, cx - 6, cy - 3, 9, 9, fcs ? TITLE_FOCUS : TITLE_BLUR);
            gfx_rrect_outline(s, cx - 6, cy - 3, 9, 9, 1, glyph, 255);
        } else {
            gfx_rrect_outline(s, cx - 5, cy - 5, 11, 11, 2, glyph, 255);
        }
    } else {
        gfx_fill(s, cx - 5, cy, 11, 1, glyph);
    }
}

/* Draws window wi with its top-left corner at (ox, oy). shadow_alpha <= 0
 * disables the shadow (used when drawing into the offscreen anim layer,
 * whose own shadow is cast separately so it can fade with the window). */
static void draw_window_at(struct surface *s, int wi, int ox, int oy, bool fcs, int shadow_alpha)
{
    struct gwin *w = &wins[wi];
    int r = w->maximized ? 0 : RADIUS;
    if (shadow_alpha > 0 && !w->maximized) {
        int size = fcs ? THEME_SHADOW_SIZE_FOCUS : THEME_SHADOW_SIZE_BLUR;
        gfx_shadow(s, ox, oy + THEME_SHADOW_YOFF, w->w, w->h, r, size, shadow_alpha);
    }
    uint32_t tb = fcs ? TITLE_FOCUS : TITLE_BLUR;
    gfx_rrect_ex(s, ox, oy, w->w, TITLE_H, r, tb, tb, 255, CORNER_TL | CORNER_TR);
    gfx_image(s, ox + 12, oy + (TITLE_H - 16) / 2, &icons[w->icon][ICON_16], fcs ? 255 : 170);
    text_draw_fit(s, ox + 36, oy + (TITLE_H - font_ui_bold.line_h) / 2, w->w - 36 - 3 * BTN_W - 8,
                  &font_ui_bold, w->title, fcs ? TITLE_TEXT_FOCUS : TITLE_TEXT_BLUR);
    static const int parts[3] = { P_CLOSE, P_MAX, P_MIN };
    for (int k = 0; k < 3; k++) {
        struct rect br = { ox + w->w - (k + 1) * BTN_W, oy, BTN_W, TITLE_H };
        bool hb = hot.kind == T_WIN && hot.index == wi && hot.part == parts[k];
        title_button(s, br, parts[k], hb, fcs, w->maximized, k == 0 && !w->maximized);
    }
    /* B1 fix: a WIN_APP window that has never presented a frame (just
     * opened, or mid-resize waiting on its owner) must show a solid surface
     * colour instead of whatever the compositor last blitted underneath --
     * copying its (possibly stale/garbage) content buffer let the desktop
     * show through. Once gui_app_present() runs at least once, draw the
     * real content as before. */
    if (w->kind == WIN_APP && !w->presented)
        gfx_rrect_ex(s, ox, oy + TITLE_H, w->w, w->h - TITLE_H, r, THEME_BG_PANEL, THEME_BG_PANEL, 255,
                     CORNER_BL | CORNER_BR);
    else
        gfx_copy_rounded(s, ox, oy + TITLE_H, &w->content, r, CORNER_BL | CORNER_BR);
    gfx_rrect_outline(s, ox, oy, w->w, w->h, r, THEME_EDGE_WINDOW, THEME_EDGE_WINDOW_A);
}

static void draw_animated(struct surface *s, int wi, bool fcs)
{
    struct gwin *w = &wins[wi];
    int e = anim_progress(w);
    int alpha, dy;
    switch (w->anim) {
    case ANIM_OPEN:    alpha = e;       dy = (256 - e) * 18 / 256; break;
    case ANIM_RESTORE: alpha = e;       dy = (256 - e) * 40 / 256; break;
    case ANIM_MIN:     alpha = 256 - e; dy = e * 40 / 256;         break;
    default:           alpha = 256 - e; dy = e * 12 / 256;         break;
    }
    alpha = clampi(alpha, 0, 255);
    w->layer.clip = (struct rect){ 0, 0, w->w, w->h };
    draw_window_at(&w->layer, wi, 0, 0, fcs, 0);
    if (!w->maximized) {
        int size = fcs ? THEME_SHADOW_SIZE_FOCUS : THEME_SHADOW_SIZE_BLUR;
        int base = fcs ? THEME_SHADOW_ALPHA_FOCUS : THEME_SHADOW_ALPHA_BLUR;
        gfx_shadow(s, w->x, w->y + dy + THEME_SHADOW_YOFF, w->w, w->h, RADIUS, size, base * alpha / 255);
    }
    gfx_blend_surface(s, w->x, w->y + dy, &w->layer, alpha, w->maximized ? 0 : RADIUS);
}

/* An icon "lifts" a few px and gets a soft rounded highlight on hover --
 * the little bit of motion that makes a dock feel alive instead of flat. */
static int hover_lift(bool hv) { return hv ? -3 : 0; }

/* A small rounded pill above an icon showing its name, on hover. */
static void draw_tooltip(struct surface *s, int cx, int bottom_y, const char *label)
{
    int tw = text_width(&font_ui, label);
    struct rect r = { cx - tw / 2 - 10, bottom_y - 30, tw + 20, 24 };
    gfx_shadow(s, r.x, r.y + 2, r.w, r.h, 8, 8, 90);
    gfx_rrect(s, r.x, r.y, r.w, r.h, 8, 0x22242B, 235);
    gfx_rrect_outline(s, r.x, r.y, r.w, r.h, 8, EDGE_PANEL, 255);
    text_draw(s, r.x + 10, r.y + (r.h - font_ui.line_h) / 2, &font_ui, label, TEXT);
}

static void draw_taskbar(struct surface *s)
{
    build_dock_blur();
    struct rect tb = taskbar_rect();
    if (rect_empty(rect_intersect(tb, s->clip)))
        return;

    /* acrylic: a cached blurred copy of the desktop behind the pill,
     * tinted dark, rounded on all four corners */
    if (dock_blur) {
        struct surface bs = { .px = dock_blur, .w = tb.w, .h = tb.h, .stride = tb.w, .clip = { 0, 0, tb.w, tb.h } };
        gfx_copy_rounded(s, tb.x, tb.y, &bs, DOCK_RADIUS, CORNER_ALL);
    }
    gfx_rrect(s, tb.x, tb.y, tb.w, tb.h, DOCK_RADIUS, THEME_BG_DOCK, THEME_DOCK_TINT_A);
    gfx_rrect_outline(s, tb.x, tb.y, tb.w, tb.h, DOCK_RADIUS, 0xFFFFFF, 20);

    int list[MAXWIN];
    int n = taskbar_windows(list);
    int f = focused();
    struct rect sr = task_item_rect(0, n);
    bool start_hv = hot.kind == T_START;
    int sdy = hover_lift(start_hv || menu_open);
    if (menu_open || start_hv)
        gfx_rrect(s, sr.x, sr.y, sr.w, sr.h, CTRL_RADIUS, 0xFFFFFF, menu_open ? 34 : 22);
    gfx_image(s, sr.x + (sr.w - DOCK_ICON) / 2, sr.y + sdy + (sr.h - DOCK_ICON) / 2, &icons[ICON_LOGO][ICON_40], 255);
    if (start_hv && !menu_open)
        draw_tooltip(s, sr.x + sr.w / 2, tb.y, "Start");
    for (int k = 0; k < n; k++) {
        struct rect r = task_item_rect(k + 1, n);
        struct gwin *w = &wins[list[k]];
        bool is_focus = list[k] == f;
        bool hv = hot.kind == T_TASKWIN && hot.index == list[k];
        int dy = hover_lift(hv);
        if (is_focus || hv)
            gfx_rrect(s, r.x, r.y, r.w, r.h, CTRL_RADIUS, 0xFFFFFF, is_focus ? 26 : 18);
        gfx_image(s, r.x + (r.w - DOCK_ICON) / 2, r.y + dy + (r.h - DOCK_ICON) / 2 - 2, &icons[w->icon][ICON_40],
                  w->minimized ? 160 : 255);
        /* small running-indicator dot: accent + a touch bigger when focused */
        gfx_circle_aa(s, r.x + r.w / 2, r.y + r.h - 4, is_focus ? 3 : 2, is_focus ? ACCENT : 0xB6BEC9, is_focus ? 255 : 190);
        if (hv)
            draw_tooltip(s, r.x + r.w / 2, tb.y, w->title);
    }
}

/* The separate system-tray pill (bottom right): Wi-Fi + volume glyphs and
 * the clock. Clicking it opens Quick Settings above it. */
static void draw_tray(struct surface *s)
{
    struct rect tr = tray_rect();
    if (rect_empty(rect_intersect(tr, s->clip)))
        return;
    if (tray_blur) {
        struct surface bs = { .px = tray_blur, .w = tr.w, .h = tr.h, .stride = tr.w, .clip = { 0, 0, tr.w, tr.h } };
        gfx_copy_rounded(s, tr.x, tr.y, &bs, DOCK_RADIUS, CORNER_ALL);
    }
    gfx_rrect(s, tr.x, tr.y, tr.w, tr.h, DOCK_RADIUS, THEME_BG_DOCK, THEME_DOCK_TINT_A);
    if (hot.kind == T_TRAY || tray_open)
        gfx_rrect(s, tr.x, tr.y, tr.w, tr.h, DOCK_RADIUS, 0xFFFFFF, tray_open ? 26 : 16);
    gfx_rrect_outline(s, tr.x, tr.y, tr.w, tr.h, DOCK_RADIUS, 0xFFFFFF, 20);

    int x = tr.x + 16;
    gfx_image(s, x, tr.y + (DOCK_H - 16) / 2, &icons[ICON_NETWORK][ICON_16], 215);
    x += 30;
    /* a small procedural volume glyph: a speaker body + two sound arcs */
    int vy = tr.y + DOCK_H / 2;
    gfx_fill(s, x, vy - 4, 5, 8, TEXT_DIM);
    gfx_line_aa(s, x + 5, vy - 4, x + 10, vy - 8, TEXT_DIM, 220);
    gfx_line_aa(s, x + 5, vy + 4, x + 10, vy + 8, TEXT_DIM, 220);
    gfx_line_aa(s, x + 10, vy - 8, x + 10, vy + 8, TEXT_DIM, 220);
    gfx_circle_aa(s, x + 16, vy, 4, TEXT_DIM, 130);
    gfx_circle_aa(s, x + 16, vy, 7, TEXT_DIM, 70);

    struct rtc_time tm;
    rtc_to_time(rtc_now(), &tm);
    char hm[8], date[16];
    ksnprintf(hm, sizeof hm, "%02u:%02u", tm.hour, tm.minute);
    ksnprintf(date, sizeof date, "%02u.%02u.%04u", tm.day, tm.month, tm.year);
    int cx = tr.x + tr.w - 14;
    text_draw(s, cx - text_width(&font_ui, hm), tr.y + 12, &font_ui, hm, TEXT);
    text_draw(s, cx - text_width(&font_ui, date), tr.y + 30, &font_ui, date, TEXT_DIM);
}

static void qtile(struct surface *s, struct rect r, bool hv)
{
    gfx_rrect(s, r.x, r.y, r.w, r.h, CTRL_RADIUS, hv ? 0x2E323C : 0x262930, 255);
    gfx_rrect_outline(s, r.x, r.y, r.w, r.h, CTRL_RADIUS, EDGE_PANEL, 255);
}

static void draw_quick_settings(struct surface *s)
{
    struct rect q = qs_rect();
    if (rect_empty(rect_intersect(q, s->clip)))
        return;
    gfx_shadow(s, q.x, q.y + 4, q.w, q.h, PANEL_RADIUS, 16, 110);
    if (qs_blur && qs_blur_w == q.w && qs_blur_h == q.h) {
        struct surface bs = { .px = qs_blur, .w = q.w, .h = q.h, .stride = q.w, .clip = { 0, 0, q.w, q.h } };
        gfx_copy_rounded(s, q.x, q.y, &bs, PANEL_RADIUS, CORNER_ALL);
    }
    gfx_rrect(s, q.x, q.y, q.w, q.h, PANEL_RADIUS, PANEL_BG, 238);
    gfx_rrect_outline(s, q.x, q.y, q.w, q.h, PANEL_RADIUS, EDGE_PANEL, 255);

    struct wifi_status wst;
    memset(&wst, 0, sizeof wst);
    wifi_ctl(WIFI_STATUS, &wst, 1);
    struct rect wr = qs_wifi_rect();
    qtile(s, wr, hot.kind == T_QS_WIFI);
    gfx_image(s, wr.x + 14, wr.y + 14, &icons[ICON_NETWORK][ICON_16], 220);
    text_draw(s, wr.x + 40, wr.y + 8, &font_ui_bold, "Wi-Fi", TEXT);
    const char *sub = wst.state == WIFI_S_CONNECTED ? wst.ssid :
                      wst.state == WIFI_S_SCANNING  ? "Scanning..." :
                      wst.state == WIFI_S_NONE      ? "Unavailable" : "Not connected";
    text_draw(s, wr.x + 40, wr.y + 28, &font_ui, sub, TEXT_DIM);

    struct rect th = qs_theme_rect();
    qtile(s, th, hot.kind == T_QS_THEME);
    text_draw(s, th.x + 14, th.y + (th.h - font_ui.line_h) / 2, &font_ui, dark_theme ? "Dark" : "Light", TEXT);
    struct rect sw = { th.x + th.w - 56, th.y + (th.h - 24) / 2, 44, 24 };
    gfx_rrect(s, sw.x, sw.y, sw.w, sw.h, 12, dark_theme ? ACCENT : 0x50545E, 255);
    gfx_circle_aa(s, sw.x + (dark_theme ? sw.w - 12 : 12), sw.y + sw.h / 2, 9, 0xFFFFFF, 255);

    struct rect br = qs_bright_rect();
    text_draw(s, br.x, br.y, &font_ui, "Brightness", TEXT_DIM);
    struct rect track = { br.x, br.y + 22, br.w, 6 };
    gfx_rrect(s, track.x, track.y, track.w, track.h, 3, 0x33363F, 255);
    int fillw = track.w * brightness / 100;
    gfx_rrect(s, track.x, track.y, fillw, track.h, 3, ACCENT, 255);
    gfx_circle_aa(s, track.x + fillw, track.y + 3, 7, 0xFFFFFF, 255);

    static const char *const plabels[2] = { "Restart", "Shut down" };
    static const int picons[2] = { ICON_REBOOT, ICON_POWER };
    for (int i = 0; i < 2; i++) {
        struct rect pr = qs_power_button_rect(i);
        qtile(s, pr, hot.kind == T_QS_POWER && hot.index == i);
        gfx_image(s, pr.x + 10, pr.y + (pr.h - 16) / 2, &icons[picons[i]][ICON_16], 220);
        text_draw(s, pr.x + 34, pr.y + (pr.h - font_ui.line_h) / 2, &font_ui, plabels[i], TEXT);
    }
}

static void draw_menu(struct surface *s)
{
    if (rect_empty(rect_intersect(menu_outer(), s->clip)))
        return;
    struct rect m = menu_rect();
    int e, dy;
    if (menu_open) {
        uint64_t t = timer_ticks() - menu_t0;
        int p = t >= MENU_ANIM_MS ? 256 : (int)(t * 256 / MENU_ANIM_MS);
        e = 256 - (256 - p) * (256 - p) / 256;
        dy = (256 - e) * 14 / 256;
    } else {                                 /* closing: fade only, no slide */
        uint64_t t = timer_ticks() - menu_close_t0;
        int p = t >= MENU_ANIM_MS ? 256 : (int)(t * 256 / MENU_ANIM_MS);
        e = 256 - p;
        dy = 0;
    }
    m.y += dy;
    if (menu_blur && e > 0) {
        struct surface bs = { .px = menu_blur, .w = m.w, .h = m.h, .stride = m.w, .clip = { 0, 0, m.w, m.h } };
        gfx_copy_rounded(s, m.x, m.y, &bs, PANEL_RADIUS, CORNER_ALL);
    }
    gfx_shadow(s, m.x, m.y + 4, m.w, m.h, PANEL_RADIUS, 16, e * 120 / 256);
    gfx_rrect(s, m.x, m.y, m.w, m.h, PANEL_RADIUS, PANEL_BG, e * 248 / 256);
    gfx_rrect_outline(s, m.x, m.y, m.w, m.h, PANEL_RADIUS, EDGE_PANEL, e * 255 / 256);

    struct rect sb = search_rect();
    sb.y += dy;
    gfx_rrect(s, sb.x, sb.y, sb.w, sb.h, CTRL_RADIUS, 0x2A2D35, 255);
    gfx_rrect_outline(s, sb.x, sb.y, sb.w, sb.h, CTRL_RADIUS, search_len ? ACCENT : EDGE_PANEL, 255);
    gfx_circle_aa(s, sb.x + 20, sb.y + 17, 6, TEXT_DIM, 255);
    gfx_circle_aa(s, sb.x + 20, sb.y + 17, 4, 0x2A2D35, 255);
    gfx_line_aa(s, sb.x + 24, sb.y + 21, sb.x + 28, sb.y + 25, TEXT_DIM, 255);
    int ty = sb.y + (sb.h - font_ui.line_h) / 2;
    if (search_len) {
        int tw = text_draw(s, sb.x + 40, ty, &font_ui, search, TEXT);
        if (blink_on)
            gfx_fill(s, sb.x + 41 + tw, ty + 1, 1, font_ui.line_h - 1, TEXT);
    } else {
        text_draw(s, sb.x + 40, ty, &font_ui, "Type to search apps", TEXT_DIM);
    }

    text_draw(s, m.x + 36, m.y + 76, &font_ui_bold, search_len ? "Results" : "Pinned", TEXT);
    for (int k = 0; k < nfiltered; k++) {
        struct rect r = menu_item_rect(k);
        r.y += dy;
        bool hv = hot.kind == T_MENU_ITEM && hot.index == k;
        if (k == menu_sel || hv)
            gfx_rrect(s, r.x + 4, r.y, r.w - 8, r.h, 8, 0xFFFFFF, k == menu_sel ? 28 : 18);
        const struct app_def *a = &apps[filtered[k]];
        gfx_image(s, r.x + (r.w - 32) / 2, r.y + 12, &icons[a->icon][ICON_32], 255);
        int lw = text_width(&font_ui, a->name);
        if (lw <= r.w - 8)
            text_draw(s, r.x + (r.w - lw) / 2, r.y + 54, &font_ui, a->name, TEXT);
        else
            text_draw_fit(s, r.x + 4, r.y + 54, r.w - 8, &font_ui, a->name, TEXT);
    }
    if (!nfiltered)
        text_draw_center(s, (struct rect){ m.x, m.y + 180, m.w, 30 }, &font_ui, "No apps match your search", TEXT_DIM);

    int by = m.y + m.h - 64;
    gfx_blend(s, m.x + 1, by, m.w - 2, 1, 0xFFFFFF, 18);
    gfx_image(s, m.x + 28, by + 16, &icons[ICON_USER][ICON_32], 255);
    text_draw(s, m.x + 70, by + 16, &font_ui_bold, "root", TEXT);
    text_draw(s, m.x + 70, by + 32, &font_ui, "Monis " MONIS_VERSION, TEXT_DIM);
    struct rect pr = power_rect();
    pr.y += dy;
    if (hot.kind == T_POWER || power_popup)
        gfx_rrect(s, pr.x, pr.y, pr.w, pr.h, 8, 0xFFFFFF, 26);
    gfx_image(s, pr.x + 6, pr.y + 6, &icons[ICON_POWER][ICON_32], 255);

    if (power_popup) {
        struct rect pp = popup_rect();
        gfx_shadow(s, pp.x, pp.y + 3, pp.w, pp.h, PANEL_RADIUS, 10, 120);
        gfx_rrect(s, pp.x, pp.y, pp.w, pp.h, PANEL_RADIUS, 0x262930, 255);
        gfx_rrect_outline(s, pp.x, pp.y, pp.w, pp.h, PANEL_RADIUS, EDGE_PANEL, 255);
        static const char *const labels[2] = { "Restart", "Shut down" };
        static const int picons[2] = { ICON_REBOOT, ICON_POWER };
        for (int i = 0; i < 2; i++) {
            struct rect ir = popup_item_rect(i);
            if (hot.kind == T_POPUP && hot.index == i)
                gfx_rrect(s, ir.x, ir.y, ir.w, ir.h, 6, 0xFFFFFF, 24);
            gfx_image(s, ir.x + 10, ir.y + 11, &icons[picons[i]][ICON_16], 255);
            text_draw(s, ir.x + 36, ir.y + (ir.h - font_ui.line_h) / 2, &font_ui, labels[i], TEXT);
        }
    }
}

static struct rect cursor_rect(void)
{
    const struct image *c = &cursors[cursor_shape];
    return (struct rect){ mx - c->hx, my - c->hy, c->w, c->h };
}

static void compose(struct rect r)
{
    back->clip = r;
    if (locked) {
        draw_lock_screen(back);
        back->clip = (struct rect){ 0, 0, W, H };
        fb_blit((struct rect){ 0, 0, W, H });
        return;
    }
    for (int y = r.y; y < r.y + r.h; y++)
        memcpy(&back->px[(size_t)y * back->stride + r.x], &wallpaper[(size_t)y * W + r.x], (size_t)r.w * 4);
    draw_icons(back);
    int f = focused();
    for (int i = 0; i < nz; i++) {
        int wi = zorder[i];
        struct gwin *w = &wins[wi];
        if (!w->used || w->hidden || (w->minimized && w->anim != ANIM_MIN))
            continue;
        if (rect_empty(rect_intersect(anim_area(w), r)))
            continue;
        if (w->anim)
            draw_animated(back, wi, wi == f);
        else
            draw_window_at(back, wi, w->x, w->y, wi == f,
                           wi == f ? THEME_SHADOW_ALPHA_FOCUS : THEME_SHADOW_ALPHA_BLUR);
    }
    if (drag_mode == DRAG_RESIZE) {
        gfx_rrect(back, drag_rect.x, drag_rect.y, drag_rect.w, drag_rect.h, RADIUS, ACCENT, 36);
        gfx_rrect_outline(back, drag_rect.x, drag_rect.y, drag_rect.w, drag_rect.h, RADIUS, ACCENT, 220);
    }
    if (drag_mode == DRAG_MOVE && snap_preview) {
        struct rect sr = snap_target(snap_preview);
        gfx_rrect(back, sr.x, sr.y, sr.w, sr.h, RADIUS, ACCENT, 46);
        gfx_rrect_outline(back, sr.x, sr.y, sr.w, sr.h, RADIUS, ACCENT, 200);
    }
    draw_taskbar(back);
    draw_tray(back);
    if (menu_open || menu_closing)
        draw_menu(back);
    if (tray_open)
        draw_quick_settings(back);
    struct rect cr = cursor_rect();
    gfx_image(back, cr.x, cr.y, &cursors[cursor_shape], 255);
    back->clip = (struct rect){ 0, 0, W, H };
    fb_blit(r);
}

/* ---- input ---- */

static struct target hit_test(int x, int y)
{
    struct target t = { T_NONE, -1, 0, 0, { 0, 0, 0, 0 } };
    if (tray_open) {
        if (rect_contains(qs_wifi_rect(), x, y))
            return (struct target){ T_QS_WIFI, 0, 0, 0, qs_wifi_rect() };
        if (rect_contains(qs_theme_rect(), x, y))
            return (struct target){ T_QS_THEME, 0, 0, 0, qs_theme_rect() };
        if (rect_contains(qs_bright_rect(), x, y))
            return (struct target){ T_QS_BRIGHT, 0, 0, 0, qs_bright_rect() };
        for (int i = 0; i < 2; i++)
            if (rect_contains(qs_power_button_rect(i), x, y))
                return (struct target){ T_QS_POWER, i, 0, 0, qs_power_button_rect(i) };
        if (rect_contains(qs_rect(), x, y))
            return (struct target){ T_QS, -1, 0, 0, qs_rect() };
    }
    if (menu_open) {
        if (power_popup) {
            for (int i = 0; i < 2; i++)
                if (rect_contains(popup_item_rect(i), x, y))
                    return (struct target){ T_POPUP, i, 0, 0, popup_item_rect(i) };
            if (rect_contains(popup_rect(), x, y))
                return (struct target){ T_MENU, -1, 0, 0, popup_rect() };
        }
        if (rect_contains(menu_rect(), x, y)) {
            if (rect_contains(power_rect(), x, y))
                return (struct target){ T_POWER, 0, 0, 0, power_rect() };
            for (int k = 0; k < nfiltered; k++)
                if (rect_contains(menu_item_rect(k), x, y))
                    return (struct target){ T_MENU_ITEM, k, 0, 0, menu_item_rect(k) };
            if (rect_contains(search_rect(), x, y))
                return (struct target){ T_SEARCH, 0, 0, 0, search_rect() };
            return (struct target){ T_MENU, -1, 0, 0, menu_rect() };
        }
    }
    if (rect_contains(tray_rect(), x, y))
        return (struct target){ T_TRAY, 0, 0, 0, tray_rect() };
    if (rect_contains(taskbar_rect(), x, y)) {
        int list[MAXWIN];
        int n = taskbar_windows(list);
        if (rect_contains(task_item_rect(0, n), x, y))
            return (struct target){ T_START, 0, 0, 0, task_item_rect(0, n) };
        for (int k = 0; k < n; k++)
            if (rect_contains(task_item_rect(k + 1, n), x, y))
                return (struct target){ T_TASKWIN, list[k], 0, 0, task_item_rect(k + 1, n) };
        return (struct target){ T_TASKBAR, -1, 0, 0, taskbar_rect() };
    }
    if (y >= H - TASKBAR_H)
        return t;   /* empty band beside the dock/tray: desktop-neutral, not a click-through window hit */
    for (int i = nz - 1; i >= 0; i--) {
        int wi = zorder[i];
        struct gwin *w = &wins[wi];
        if (!shown(w) || w->closing)
            continue;
        struct rect fr = win_rect(w);
        if (!w->maximized && resizable(w) && rect_contains((struct rect){ fr.x - BAND, fr.y - BAND, fr.w + 2 * BAND, fr.h + 2 * BAND }, x, y)) {
            int e = 0;
            if (x < fr.x + 3) e |= EDGE_L;
            if (x >= fr.x + fr.w - 3) e |= EDGE_R;
            if (y < fr.y + 3) e |= EDGE_T;
            if (y >= fr.y + fr.h - 3) e |= EDGE_B;
            if (e)
                return (struct target){ T_WIN, wi, P_EDGE, e, win_outer(w) };
        }
        if (!rect_contains(fr, x, y))
            continue;
        static const int parts[3] = { P_CLOSE, P_MAX, P_MIN };
        for (int k = 0; k < 3; k++)
            if (rect_contains(button_rect(w, k), x, y))
                return (struct target){ T_WIN, wi, parts[k], 0, button_rect(w, k) };
        if (y < fr.y + TITLE_H)
            return (struct target){ T_WIN, wi, P_TITLE, 0, (struct rect){ fr.x, fr.y, fr.w, TITLE_H } };
        return (struct target){ T_WIN, wi, P_CLIENT, 0, client_rect(w) };
    }
    if (show_desktop_icons)
        for (int i = 0; i < APP_COUNT; i++)
            if (rect_contains(icon_rect(i), x, y))
                return (struct target){ T_ICON, i, 0, 0, icon_rect(i) };
    t.kind = T_DESKTOP;
    return t;
}

static bool same_target(struct target a, struct target b)
{
    return a.kind == b.kind && a.index == b.index && a.part == b.part && a.edges == b.edges;
}

static bool hover_visual(struct target t)
{
    return t.kind == T_ICON || t.kind == T_START || t.kind == T_TASKWIN || t.kind == T_MENU_ITEM ||
           t.kind == T_POWER || t.kind == T_POPUP || t.kind == T_TRAY || t.kind == T_QS_WIFI ||
           t.kind == T_QS_THEME || t.kind == T_QS_POWER ||
           (t.kind == T_WIN && t.part >= P_CLOSE && t.part <= P_MIN);
}

static int shape_for(struct target t)
{
    if (t.kind == T_WIN && t.part == P_EDGE) {
        int e = t.edges;
        if ((e & EDGE_L && e & EDGE_T) || (e & EDGE_R && e & EDGE_B))
            return CURSOR_RESIZE_NWSE;
        if ((e & EDGE_R && e & EDGE_T) || (e & EDGE_L && e & EDGE_B))
            return CURSOR_RESIZE_NESW;
        return (e & (EDGE_L | EDGE_R)) ? CURSOR_RESIZE_H : CURSOR_RESIZE_V;
    }
    if (t.kind == T_WIN && t.part == P_CLIENT)
        return CURSOR_TEXT;
    if (t.kind == T_SEARCH)
        return CURSOR_TEXT;
    return CURSOR_ARROW;
}

/* dock/tray icons draw their tooltip above the pill, outside their own hit
 * rect -- widen the hover damage upward so it actually repaints. */
static struct rect hover_damage_rect(struct target t)
{
    if (t.kind == T_START || t.kind == T_TASKWIN)
        return (struct rect){ t.r.x - 60, t.r.y - 40, t.r.w + 120, t.r.h + 40 };
    return t.r;
}

static void update_hover(void)
{
    struct target t = hit_test(mx, my);
    if (!same_target(t, hot)) {
        if (hover_visual(hot))
            add_damage(hover_damage_rect(hot));
        if (hover_visual(t))
            add_damage(hover_damage_rect(t));
        hot = t;
    }
    int shape = drag_mode == DRAG_RESIZE ? cursor_shape : shape_for(t);
    if (shape != cursor_shape) {
        add_damage(cursor_rect());
        cursor_shape = shape;
        add_damage(cursor_rect());
    }
}

static void click(void)
{
    struct target t = hit_test(mx, my);
    uint64_t now = timer_ticks();
    bool dbl = same_target(t, last_click) && now - last_click_tick < DBLCLICK_MS;
    last_click = t;
    last_click_tick = now;

    if (menu_open && t.kind != T_MENU && t.kind != T_MENU_ITEM && t.kind != T_POWER &&
        t.kind != T_POPUP && t.kind != T_SEARCH && t.kind != T_START) {
        set_menu(false);
        return;
    }
    if (tray_open && t.kind != T_QS && t.kind != T_QS_WIFI && t.kind != T_QS_THEME &&
        t.kind != T_QS_BRIGHT && t.kind != T_QS_POWER && t.kind != T_TRAY) {
        set_tray(false);
        return;
    }
    if (t.kind != T_ICON && selected_icon >= 0) {
        add_damage(icon_rect(selected_icon));
        selected_icon = -1;
    }
    switch (t.kind) {
    case T_START:
        set_menu(!menu_open);
        break;
    case T_TRAY:
        set_tray(!tray_open);
        break;
    case T_QS_WIFI:
        set_tray(false);
        gui_launch(APP_SETTINGS);   /* known gap: lands on the default page, not Wi-Fi specifically */
        break;
    case T_QS_THEME:
        dark_theme = !dark_theme;   /* visual toggle only: no live re-theme yet */
        add_damage(qs_theme_rect());
        break;
    case T_QS_BRIGHT: {
        struct rect br = qs_bright_rect();
        brightness = clampi((mx - br.x) * 100 / br.w, 0, 100);
        add_damage(qs_rect());
        break;
    }
    case T_QS_POWER:
        power_action(t.index);
        break;
    case T_TASKWIN: {
        struct gwin *w = &wins[t.index];
        if (!w->minimized && t.index == focused())
            minimize(t.index);
        else
            restore(t.index);
        break;
    }
    case T_MENU_ITEM:
        menu_sel = t.index;
        launch_selected();
        break;
    case T_POWER:
        power_popup = !power_popup;
        add_damage(menu_outer());
        break;
    case T_POPUP:
        power_action(t.index);
        break;
    case T_ICON:
        if (dbl) {
            gui_launch(t.index);
        } else {
            if (selected_icon >= 0)
                add_damage(icon_rect(selected_icon));
            selected_icon = t.index;
            add_damage(t.r);
        }
        break;
    case T_WIN: {
        struct gwin *w = &wins[t.index];
        focus(t.index);
        if (t.part == P_CLOSE) {
            if (w->kind == WIN_APP)
                push_simple(w, WEV_CLOSE, 0, 0);
            else
                close_window(t.index);
        } else if (t.part == P_CLIENT && w->kind == WIN_APP) {
            capture = t.index;
            push_simple(w, WEV_MOUSE_DOWN, mx - w->x, my - w->y - TITLE_H);
        } else if (t.part == P_MAX || (t.part == P_TITLE && dbl)) {
            toggle_max(t.index);
        } else if (t.part == P_MIN) {
            minimize(t.index);
        } else if (t.part == P_TITLE) {
            if (w->maximized || w->snapped) {
                /* pop back to the pre-snap/pre-maximize size, keeping the
                 * cursor at the same relative spot in the titlebar so the
                 * drag continues smoothly (dragging a snapped window away
                 * restores its previous size). */
                int rel = w->w ? clampi(mx - w->x, 0, w->w) : 0;
                int frac_num = rel, frac_den = w->w ? w->w : 1;
                w->maximized = false;
                w->snapped = 0;
                set_geometry(t.index, w->nx, w->ny, w->nw, w->nh);
                mx = w->x + w->nw * frac_num / frac_den;
            }
            drag_mode = DRAG_MOVE;
            drag_win = t.index;
            drag_dx = mx - w->x;
            drag_dy = my - w->y;
            snap_preview = 0;
        } else if (t.part == P_EDGE) {
            drag_mode = DRAG_RESIZE;
            drag_win = t.index;
            drag_edges = t.edges;
            drag_mx = mx;
            drag_my = my;
            drag_start = drag_rect = win_rect(w);
            add_damage(win_outer(w));
        }
        break;
    }
    default:
        break;
    }
}

static void release(void)
{
    if (capture >= 0) {
        struct gwin *w = &wins[capture];
        if (w->used && w->kind == WIN_APP)
            push_simple(w, WEV_MOUSE_UP, mx - w->x, my - w->y - TITLE_H);
        capture = -1;
    }
    if (drag_mode == DRAG_RESIZE && wins[drag_win].used) {
        add_damage(rect_inset(drag_rect, -2));
        set_geometry(drag_win, drag_rect.x, drag_rect.y, drag_rect.w, drag_rect.h);
    }
    if (drag_mode == DRAG_MOVE && snap_preview && wins[drag_win].used && resizable(&wins[drag_win])) {
        struct gwin *w = &wins[drag_win];
        if (!w->maximized && !w->snapped) {
            w->nx = w->x; w->ny = w->y; w->nw = w->w; w->nh = w->h;
        }
        struct rect r = snap_target(snap_preview);
        if (snap_preview == 3) {
            w->snapped = 0;
            w->maximized = true;
            set_geometry(drag_win, r.x, r.y, r.w, r.h);
        } else {
            w->maximized = false;
            w->snapped = snap_preview;
            set_geometry(drag_win, r.x, r.y, r.w, r.h);
        }
        add_damage(r);
    }
    if (snap_preview) {
        add_damage(snap_target(snap_preview));
        snap_preview = 0;
    }
    drag_mode = DRAG_NONE;
}

void gui_mouse(int dx, int dy, uint8_t buttons)
{
    if (!active)
        return;
    bool down = buttons & 1, was_down = mbuttons & 1;
    if (locked) {
        mbuttons = buttons;
        if (down && !was_down) {
            locked = false;
            add_damage((struct rect){ 0, 0, W, H });
        }
        return;
    }
    add_damage(cursor_rect());
    mx = clampi(mx + dx, 0, W - 1);
    my = clampi(my + dy, 0, H - 1);
    mbuttons = buttons;

    if (drag_mode == DRAG_MOVE && down) {
        struct gwin *w = &wins[drag_win];
        add_damage(win_outer(w));
        w->x = clampi(mx - drag_dx, 60 - w->w, W - 60);
        w->y = clampi(my - drag_dy, 0, H - TASKBAR_H - TITLE_H);
        add_damage(win_outer(w));
        int side = 0;
        if (my <= SNAP_MARGIN)
            side = 3;
        else if (mx <= SNAP_MARGIN)
            side = 1;
        else if (mx >= W - 1 - SNAP_MARGIN)
            side = 2;
        if (side != snap_preview) {
            if (snap_preview)
                add_damage(snap_target(snap_preview));
            snap_preview = side;
            if (side)
                add_damage(snap_target(side));
        }
    } else if (drag_mode == DRAG_RESIZE && down) {
        struct rect r = drag_start;
        int ddx = mx - drag_mx, ddy = my - drag_my;
        if (drag_edges & EDGE_L) { r.x += ddx; r.w -= ddx; if (r.w < MIN_W) { r.x -= MIN_W - r.w; r.w = MIN_W; } }
        if (drag_edges & EDGE_R) { r.w += ddx; if (r.w < MIN_W) r.w = MIN_W; }
        if (drag_edges & EDGE_T) { r.y += ddy; r.h -= ddy; if (r.h < MIN_H) { r.y -= MIN_H - r.h; r.h = MIN_H; } }
        if (drag_edges & EDGE_B) { r.h += ddy; if (r.h < MIN_H) r.h = MIN_H; }
        if (r.y < 0) { r.h += r.y; r.y = 0; }
        add_damage(rect_inset(drag_rect, -2));
        drag_rect = r;
        add_damage(rect_inset(drag_rect, -2));
    }
    if (drag_mode == DRAG_NONE) {
        update_hover();
        int aw = capture >= 0 ? capture : ((hot.kind == T_WIN && hot.part == P_CLIENT) ? hot.index : -1);
        if ((dx || dy) && aw >= 0 && wins[aw].kind == WIN_APP)
            push_simple(&wins[aw], WEV_MOUSE_MOVE, mx - wins[aw].x, my - wins[aw].y - TITLE_H);
    }
    add_damage(cursor_rect());
    if (down && !was_down)
        click();
    else if (!down && was_down)
        release();
}

/* ---- the frame clock ---- */

void gui_tick(void)
{
    if (!active)
        return;
    uint64_t now = timer_ticks();
    uint64_t minute = rtc_now() / 60;
    if (minute != last_minute) {
        last_minute = minute;
        add_damage(locked ? (struct rect){ 0, 0, W, H } : tray_rect());
    }
    if (locked) {
        if (damaged) {
            damaged = false;
            need_render = false;
            compose(damage);
        }
        return;
    }
    if (now - last_blink >= BLINK_MS) {
        last_blink = now;
        blink_on = !blink_on;
        int f = focused();
        if (f >= 0)
            mark_cursor(&wins[f]);
        if (menu_open && search_len)
            add_damage(search_rect());
    }
    bool animating = false;
    for (int i = 0; i < MAXWIN; i++)
        if (wins[i].used && wins[i].anim) {
            animating = true;
            add_damage(anim_area(&wins[i]));
        }
    if (menu_open && now - menu_t0 < MENU_ANIM_MS + FRAME_MS) {
        animating = true;
        add_damage(menu_outer());
    }
    if (menu_closing) {
        if (now - menu_close_t0 >= MENU_ANIM_MS)
            menu_closing = false;
        else
            animating = true;
        add_damage(menu_outer());
    }
    if (!need_render && !animating)
        return;
    if (now - last_frame < FRAME_MS)
        return;
    last_frame = now;

    for (int i = 0; i < MAXWIN; i++) {
        struct gwin *w = &wins[i];
        if (!w->used || !w->anim || now - w->anim_t0 < ANIM_MS)
            continue;
        int kind = w->anim;
        w->anim = ANIM_NONE;
        add_damage(anim_area(w));
        if (kind == ANIM_MIN) {
            w->minimized = true;
        } else if (kind == ANIM_CLOSE) {
            if (w->destroy_after) {
                win_destroy(i);
                continue;
            }
            w->hidden = true;
        }
    }
    render_windows();
    if (damaged) {
        damaged = false;
        compose(damage);
    }
    need_render = false;
}

void gui_init(void)
{
    back = fb_backbuffer();
    if (!back)
        return;
    W = back->w;
    H = back->h;
    wallpaper = kmalloc((size_t)W * H * 4);
    if (!wallpaper)
        return;
    size_t dock_bytes = (size_t)(W - 2 * THEME_DOCK_MARGIN) * THEME_DOCK_H * 4;
    dock_blur = kmalloc(dock_bytes);
    dock_scratch = kmalloc(dock_bytes);
    size_t tray_bytes = (size_t)TRAY_W * DOCK_H * 4;
    tray_blur = kmalloc(tray_bytes);
    tray_scratch = kmalloc(tray_bytes);
    size_t menu_bytes = (size_t)MENU_W * MENU_H * 4;
    menu_blur = kmalloc(menu_bytes);
    menu_scratch = kmalloc(menu_bytes);
    size_t qs_bytes = (size_t)QS_W * QS_H * 4;
    qs_blur = kmalloc(qs_bytes);
    qs_scratch = kmalloc(qs_bytes);
    build_wallpaper();
    build_lock_blur();
    mx = W / 2;
    my = H / 2;
    drag_win = -1;
    hot.kind = T_NONE;
    refilter();
    active = true;
    locked = true;
    console_suspend();
    add_damage((struct rect){ 0, 0, W, H });
}

/* ---- windows of GUI programs ---- */

static struct gwin *app_win(int id)
{
    if (id < 1 || id > MAXWIN)
        return NULL;
    struct gwin *w = &wins[id - 1];
    if (!w->used || w->kind != WIN_APP || w->owner_pid != current->pid || w->closing)
        return NULL;
    return w;
}

int gui_app_create(const struct win_desc *d)
{
    if (!active)
        return -ENODEV;
    int wi = -1;
    for (int i = 0; i < MAXWIN; i++)
        if (!wins[i].used) {
            wi = i;
            break;
        }
    if (wi < 0)
        return -ENOMEM;
    int cw = clampi(d->w, 120, W - 40), ch = clampi(d->h, 80, H - TASKBAR_H - TITLE_H - 20);
    uint32_t *px = kmalloc((size_t)cw * ch * 4);
    if (!px)
        return -ENOMEM;
    struct gwin *w = &wins[wi];
    memset(w, 0, sizeof *w);
    w->content = (struct surface){ px, cw, ch, cw, { 0, 0, cw, ch } };
    gfx_fill(&w->content, 0, 0, cw, ch, 0x1E2027);
    w->used = true;
    w->kind = WIN_APP;
    w->owner_pid = current->pid;
    w->flags = d->flags;
    w->icon = (d->icon >= 0 && d->icon < ICON_COUNT) ? d->icon : ICON_APP;
    strlcpy(w->title, d->title, sizeof w->title);
    w->w = cw;
    w->h = ch + TITLE_H;
    int n = cascade++ % 6;
    w->x = clampi((W - w->w) / 2 - 60 + n * 30, 0, MAX(0, W - w->w));
    w->y = clampi((H - TASKBAR_H - w->h) / 2 - 40 + n * 30, 0, MAX(0, H - TASKBAR_H - w->h));
    zorder[nz++] = wi;
    focus(wi);
    start_anim(w, ANIM_OPEN);
    add_damage(taskbar_rect());
    if (cw != d->w || ch != d->h) {            /* it did not fit: tell the program its real size */
        struct win_event ev;
        memset(&ev, 0, sizeof ev);
        ev.type = WEV_RESIZE;
        ev.w = cw;
        ev.h = ch;
        push_event(w, &ev);
    }
    return wi + 1;
}

int gui_app_present(int id, const struct win_blit *b)
{
    struct gwin *w = app_win(id);
    if (!w)
        return -EBADF;
    struct rect r = rect_intersect((struct rect){ b->x, b->y, b->w, b->h },
                                   (struct rect){ 0, 0, w->content.w, w->content.h });
    if (rect_empty(r))
        return 0;
    for (int y = r.y; y < r.y + r.h; y++)
        memcpy(&w->content.px[y * w->content.stride + r.x], b->pixels + (size_t)y * b->stride + r.x, (size_t)r.w * 4);
    w->presented = true;
    if (shown(w))
        add_damage((struct rect){ w->x + r.x, w->y + TITLE_H + r.y, r.w, r.h });
    return 0;
}

int gui_app_event(int id, struct win_event *uev, int timeout_ms)
{
    uint64_t deadline = timeout_ms > 0 ? timer_ticks() + (uint64_t)timeout_ms : 0;
    for (;;) {
        struct gwin *w = app_win(id);
        if (!w)
            return -EBADF;
        if (w->evn) {
            *uev = w->evq[w->evh];
            w->evh = (w->evh + 1) % EVQ;
            w->evn--;
            return 1;
        }
        if (timeout_ms == 0 || (deadline && timer_ticks() >= deadline))
            return 0;
        if (current->killed)
            return -EINTR;
        current->wake_tick = deadline;
        sleep_on(w);
        current->wake_tick = 0;
    }
}

static void app_close(int wi)
{
    struct gwin *w = &wins[wi];
    if (w->hidden || w->minimized) {
        win_destroy(wi);
        return;
    }
    w->destroy_after = true;
    if (!w->closing) {
        w->closing = true;
        start_anim(w, ANIM_CLOSE);
        if (w->anim == ANIM_NONE)
            win_destroy(wi);
    }
    add_damage(taskbar_rect());
}

int gui_app_ctl(int id, int op, uint64_t arg)
{
    if (!active)
        return -ENODEV;
    if (op == WINCTL_WALLPAPER) {
        if (arg >= NUM_WALLPAPERS)
            return -EINVAL;
        wallpaper_preset = (int)arg;
        build_wallpaper();
        add_damage((struct rect){ 0, 0, W, H });
        return 0;
    }
    if (op == WINCTL_SCREEN)
        return (W << 16) | H;
    if (op == WINCTL_SHOW_ICONS) {
        show_desktop_icons = arg != 0;
        add_damage((struct rect){ 0, 0, W, H });
        return 0;
    }
    struct gwin *w = app_win(id);
    if (!w)
        return -EBADF;
    switch (op) {
    case WINCTL_SET_TITLE:
        strlcpy(w->title, (const char *)arg, sizeof w->title);
        add_damage((struct rect){ w->x, w->y, w->w, TITLE_H });
        add_damage(taskbar_rect());
        return 0;
    case WINCTL_CLOSE:
        app_close(id - 1);
        return 0;
    }
    return -EINVAL;
}

void gui_process_exit(int pid)
{
    if (!active)
        return;
    for (int i = 0; i < MAXWIN; i++)
        if (wins[i].used && wins[i].kind == WIN_APP && wins[i].owner_pid == pid)
            app_close(i);
}

void gui_app_key(int key, uint32_t mods)
{
    if (locked) {
        if (key == '\n' || key == '\r' || key == ' ') {
            locked = false;
            add_damage((struct rect){ 0, 0, W, H });
        }
        return;
    }
    int f = focused();
    if (f < 0 || wins[f].kind != WIN_APP)
        return;
    struct win_event ev;
    memset(&ev, 0, sizeof ev);
    ev.type = WEV_KEY;
    ev.key = key;
    ev.mods = mods;
    push_event(&wins[f], &ev);
}

void gui_app_seq(const char *seq, uint32_t mods)
{
    static const struct { const char *s; int key; } map[] = {
        { "\x1b[A", WK_UP }, { "\x1b[B", WK_DOWN }, { "\x1b[C", WK_RIGHT }, { "\x1b[D", WK_LEFT },
        { "\x1b[H", WK_HOME }, { "\x1b[F", WK_END }, { "\x1b[5~", WK_PGUP }, { "\x1b[6~", WK_PGDN },
        { "\x1b[3~", WK_DELETE }, { "\x1b[2~", WK_INSERT },
    };
    for (size_t i = 0; i < ARRAY_SIZE(map); i++)
        if (!strcmp(seq, map[i].s)) {
            gui_app_key(map[i].key, mods);
            return;
        }
}

void gui_wheel(int dz)
{
    if (!active || hot.kind != T_WIN)
        return;
    struct gwin *w = &wins[hot.index];
    if (!w->used || w->closing)
        return;
    if (w->kind == WIN_APP) {
        struct win_event ev;
        memset(&ev, 0, sizeof ev);
        ev.type = WEV_WHEEL;
        ev.x = mx - w->x;
        ev.y = -dz;                                /* > 0: scroll up */
        ev.mods = (uint32_t)keyboard_mods();
        push_event(w, &ev);
    } else {
        term_scroll_view(&w->term, -dz * 3);
    }
}
