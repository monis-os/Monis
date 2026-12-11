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
#include "prof.h"
#include "mm.h"
#include "lib.h"
#include "arch.h"
#include "smp.h"
#include "persist.h"
#include "fs.h"
#include "net.h"
#include "audio.h"
#include "usb.h"
#include <monis/theme.h>
#include <monis/utf8.h>
#include <monis/keymap.h>
#include <monis/wallpaper.h>
#include <monis/i18n.h>

/* ---- theme (tokens live in include/monis/theme.h; these are the local
 * short names the drawing code below uses) ---- */
#define ACCENT       THEME_ACCENT
#define ACCENT_HOVER THEME_ACCENT_HOVER
#define ACCENT_INK   THEME_ACCENT_INK
#define TITLE_FOCUS  THEME_SURFACE_WINDOW
#define TITLE_BLUR   THEME_SURFACE_WINDOW
#define EDGE_PANEL   THEME_LINE
#define TEXT         THEME_TEXT
#define TEXT_HI      THEME_TEXT_HI
#define TEXT_DIM     THEME_TEXT_DIM
#define TEXT_FAINT   THEME_TEXT_FAINT
#define TITLE_TEXT_FOCUS THEME_TEXT_HI
#define TITLE_TEXT_BLUR  THEME_TEXT_DIM
#define TERM_BG      0x121316   /* docs/design/rail.md #7: Terminal bg */
#define PANEL_BG     THEME_SURFACE_OVERLAY
#define RAIL_BG      THEME_SURFACE_RAIL
#define RAISED_BG    THEME_SURFACE_RAISED
#define CLOSE_HOT    THEME_DANGER
#define CTRL_RADIUS  THEME_RADIUS_CONTROL
#define PANEL_RADIUS THEME_RADIUS_CMDBAR
#define ROW_RADIUS   THEME_RADIUS_ROW

/* ---- geometry ---- */
#define MAXWIN       16
#define NWORKSPACES  4
#define RADIUS       THEME_RADIUS_WINDOW
#define SHADOW       THEME_SHADOW_SIZE_BLUR
#define PAD_X        8
#define PAD_Y        6
#define RAIL_W       THEME_RAIL_W
#define RAIL_W_SMALL THEME_RAIL_W_SMALL
#define RAIL_MARK    THEME_RAIL_MARK
#define RAIL_ICON    THEME_RAIL_ICON
#define RAIL_ICON_R  THEME_RAIL_ICON_R
#define RAIL_GAP     THEME_RAIL_GAP
#define RAIL_RUN_W   THEME_RAIL_RUN_W
#define RAIL_RUN_H   THEME_RAIL_RUN_H
#define TITLE_H      THEME_WIN_TOP_H
#define WIN_ACCENT_EDGE THEME_WIN_ACCENT_EDGE
#define WIN_DOT      THEME_WIN_DOT
#define WIN_BTN      THEME_WIN_BTN
#define TASKBAR_H    0      /* Rail replaces the bottom dock: no reserved bottom band */
#define BAND         5
#define MIN_W        360
#define MIN_H        220
#define HIST         400
#define FRAME_MS     16
#define ANIM_MS      170
#define WS_ANIM_MS   220
#define CMDBAR_ANIM_MS 140
#define BLINK_MS     530
#define CMDBAR_W     THEME_CMDBAR_W
#define CMDBAR_H     THEME_CMDBAR_H
#define CMDBAR_ROW_H THEME_CMDBAR_ROW_H
#define CMDBAR_MAXROWS THEME_CMDBAR_MAX_ROWS
#define DBLCLICK_MS  500
#define HOVER_LABEL_MS 400

enum { WIN_TERM, WIN_APP };
#define EVQ 64
enum { ANIM_NONE, ANIM_OPEN, ANIM_CLOSE, ANIM_MIN, ANIM_RESTORE };
enum { T_NONE, T_DESKTOP, T_ICON, T_WIN, T_RAIL_MARK, T_RAIL_APP, T_RAIL_WS, T_RAIL_STATUS, T_RAIL,
       T_CMDBAR, T_CMDBAR_ROW, T_STATUS_POWER, T_STATUS_SHEET, T_STATUS_SLIDER, T_STATUS_TILE,
       T_STATUS_TILE_ARROW, T_STATUS_BACK, T_STATUS_SUB_TOGGLE, T_STATUS_LIST_ROW, T_STATUS_CONNECT,
       T_STATUS_GEAR, T_STATUS_MUTE,
       T_MENU, T_MENU_ITEM, T_MENU_ACTION, T_MENU_SEARCH };
/* T_STATUS_POWER index: 0 Lock, 1 Restart, 2 Shut down.
 * T_STATUS_SLIDER index: 0 Sound, 1 Display. T_STATUS_TILE index: 0 Wi-Fi, 1 Bluetooth, 2 Airplane mode. */
enum { STATUS_SUB_MAIN = 0, STATUS_SUB_WIFI = 1, STATUS_SUB_BT = 2 };
enum { P_CLIENT, P_TITLE, P_CLOSE, P_MAX, P_MIN, P_EDGE };
enum { DRAG_NONE, DRAG_MOVE, DRAG_RESIZE };
#define EDGE_L 1
#define EDGE_R 2
#define EDGE_T 4
#define EDGE_B 8

struct gwin {
    bool used, minimized, maximized, closing, hidden, destroy_after;
    int snapped;                      /* 0 none, 1 left half, 2 right half */
    int kind, icon, app, workspace;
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
    int present_busy;                /* >0 while content.px is being copied/blitted outside the BKL */
    int owner_pid;                   /* GUI programs */
    uint32_t flags;
    struct win_event evq[EVQ];
    int evh, evn;
    int cursor;                       /* WINCTL_CURSOR: shape over the client area */
    int min_w, min_h;                 /* WINCTL_SET_MIN: client size, 0 = default */
    bool dmin;                        /* minimised by Super+D */
    bool borderless;                  /* WP-227: client-side decorations, no Rail title bar */
    bool raw_keys;                    /* WINCTL_RAW_KEYS: deliver WEV_RAW_KEY press/release */
    bool pointer_locked;              /* WINCTL_POINTER_LOCK: hide cursor, send WEV_MOUSE_REL */
    bool fullscreen, fs_borderless;   /* WINCTL_FULLSCREEN: borderless full screen (0,0,W,H) */
    int scale_factor;                 /* WINCTL_SCALE2X: 0/1 = 1x, 2 = 2x, 3 = 3x integer upscale */
    int fs_x, fs_y, fs_w, fs_h;
    char appid[32];                   /* WP-227: Wayland app id (WINCTL_SET_APP_ID) */
};

struct target {
    int kind, index, part, edges;
    struct rect r;
};

struct app_def {
    const char *name, *path, *arg1, *arg2;
    int icon;
    bool gui;                        /* opens its own window */
    bool pinned;                     /* shown on the rail even when not running */
    uint32_t accent;                 /* docs/design/rail.md #1 per-app accent */
    const struct image *cimg;        /* WP-232: colour icon (4 slots) or NULL for the line glyph */
};

static struct app_def apps[APP_ALL] = {   /* [APP_DYN..] are filled in at run time for unknown Wayland app ids */
    [APP_TERMINAL] = { N_("Terminal"),       "/bin/sh",         NULL, NULL, ICON_TERMINAL, false, true,  ACCENT_TERMINAL },
    [APP_FILES]    = { N_("Files"),          "/bin/files",      NULL, NULL, ICON_FILES,    true,  true,  ACCENT_FILES },
    [APP_NOTES]    = { N_("Notes"),          "/bin/notes",      NULL, NULL, ICON_EDITOR,   true,  true,  ACCENT_NOTES_PINK },
    [APP_CALC]     = { N_("Calculator"),     "/bin/calculator", NULL, NULL, ICON_CALC,     true,  true,  ACCENT_CALC },
    [APP_MONITOR]  = { N_("System Monitor"), "/bin/monitor",    NULL, NULL, ICON_MONITOR,  true,  true,  ACCENT_MONITOR },
    [APP_SETTINGS] = { N_("Settings"),       "/bin/settings",   NULL, NULL, ICON_SETTINGS, true,  true,  ACCENT_SETTINGS },
    [APP_SNAKE]    = { N_("Snake"),          "/bin/snake",      NULL, NULL, ICON_SNAKE,    false, false, ACCENT_SNAKE },
    [APP_INFO]     = { N_("System Info"),    "/bin/sh",         "-c", "fetch; sh", ICON_INFO, false, false, ACCENT_INFO },
    [APP_FIREFOX]  = { N_("Firefox"),        "/linux/usr/bin/firefox", NULL, NULL, ICON_BROWSER, true, true, ACCENT_BROWSER },
    [APP_MINES]    = { N_("Mines"),          "/bin/mines",      NULL, NULL, ICON_MINES,    true,  false, ACCENT_GAMES_MINES },
    [APP_SOLITAIRE] = { N_("Solitaire"),     "/bin/solitaire",  NULL, NULL, ICON_CARDS,    true,  false, ACCENT_GAMES_CARDS },
    [APP_2048]     = { N_("2048"),           "/bin/2048",       NULL, NULL, ICON_TILES2048, true, false, ACCENT_GAMES_2048 },
    [APP_MINECRAFT] = { N_("Prism Launcher"), "/linux/usr/bin/prism", NULL, NULL, ICON_TILES2048, true, true,  0xF59E0B },
    [APP_LINUX]    = { N_("Linux app"),      NULL,              NULL, NULL, ICON_APP,     false, false, 0x94A3B8 },
};

static const struct image *app_icon_find(const char *id)
{
    for (int i = 0; i < app_icons_n; i++)
        if (!strcmp(app_icons[i].id, id))
            return app_icons[i].img;
    return NULL;
}

/* a colour icon when the app has one (Firefox, Linux apps with a hicolor icon), else its line glyph */
static void draw_app_glyph(struct surface *s, int app, int x, int y, int slot, uint32_t tint, int alpha)
{
    const struct image *c = app >= 0 && app < APP_ALL ? apps[app].cimg : NULL;
    if (c && c[slot].px)
        gfx_image(s, x, y, &c[slot], alpha);
    else
        gfx_image_tint(s, x, y, &icons[apps[app].icon][slot], tint, alpha);
}

static struct gwin wins[MAXWIN];
static int zorder[MAXWIN];
static int nz;
static bool active;
static struct surface *back;
static uint32_t *wallpaper;
static bool locked = true;                   /* lock screen shown until a key/click */
/* WP-293: shell click/menu/window sounds silenced per user preference (keeps boot/shutdown chimes). */
static void ui_snd(int id)
{
    (void)id;
}
static bool show_desktop_icons;              /* Settings > Appearance > "Show desktop icons" (off by default) */
static int W, H;

/* WP-242: up to MAXDMG disjoint damage rectangles (a cursor move plus a clock tick used to merge into
 * one huge union). Rects that overlap, or whose union is not much bigger than the two together, merge. */
#define MAXDMG 4
bool gui_tune_dmgone;                     /* /proc/tune.dmgone: one union rect, as before WP-242 */
static struct rect dmg[MAXDMG];
static int ndmg;
static bool damaged, need_render;
static volatile int fb_direct_busy;
static uint64_t last_frame, last_minute = ~0ULL, last_blink;
static bool blink_on = true;

static int mx, my;
static int mouse_sens = 65;                  /* WINCTL_MOUSE_SENS: 20..200% (default 65%) */
static int ms_acc_x, ms_acc_y;               /* sub-pixel fractional accumulator (units of 1/100 px) */
static uint8_t mbuttons;
static int cursor_shape = CURSOR_ARROW;
static struct target hot;
static int drag_mode, drag_win, drag_dx, drag_dy, drag_edges, drag_mx, drag_my;
static int slider_drag = -1;   /* Status sheet: -1 none, else T_STATUS_SLIDER index being dragged */
static struct rect drag_start, drag_rect;
static int snap_preview;   /* 0 none, 1 left, 2 right, 3 top (maximize), during DRAG_MOVE */
#define SNAP_MARGIN 6
static struct target last_click;
static uint64_t last_click_tick;
static int selected_icon = -1;
static int capture = -1;
static int wallpaper_preset;
static int cascade;

/* ---- the rail, the command bar and workspaces (docs/design/rail.md #2, #3) ---- */
static bool cmdbar_open;
static uint64_t cmdbar_t0;
static bool cmdbar_closing;
static uint64_t cmdbar_close_t0;
static char cmdbar_query[48];
static int cmdbar_len, cmdbar_sel;
enum { RES_APP, RES_SETTINGS, RES_CALC, RES_RUN, RES_SEARCH };
struct cmdbar_result { int kind, app; char text[64], sub[80]; };
static struct cmdbar_result results[APP_COUNT + 4];
static int nresults;
static int current_ws;                        /* 0..NWORKSPACES-1: the workspace being drawn/hit-tested */
static int ws_slide_dir;                       /* -1/0/1: horizontal slide direction while switching */
static uint64_t ws_anim_t0;
static bool ws_sliding;                        /* docs/design/rail.md #4: 220ms horizontal slide in flight */
static struct surface ws_snap[2];               /* 0 = outgoing workspace, 1 = incoming workspace */
static void render_desktop_ws(struct surface *s, int ws);
static void ensure_ws_snap(void);
static int rail_hover_app = -1;                /* rail app index under the pointer, for the label chip */
static uint64_t rail_hover_t0;
static bool status_open;                       /* Status sheet (docs/design/rail.md #5) open */
static int status_subview;                     /* STATUS_SUB_MAIN / STATUS_SUB_WIFI / STATUS_SUB_BT */
static bool qs_wifi_off;                       /* user toggled Wi-Fi radio off in Quick Settings */
static struct wifi_bss qs_wifi_list[16];
static int qs_wifi_count;
static uint64_t qs_wifi_scan_t0;
static char qs_wifi_sel_ssid[33];
static bool qs_wifi_pw_open;
static char qs_wifi_pw[65];
static int qs_wifi_pw_len;
static struct bt_peer_info qs_bt_list[16];
static int qs_bt_count;
static uint64_t qs_bt_scan_t0;
static uint64_t status_t0;                     /* slide-in start */
static bool status_closing;
static uint64_t status_close_t0;
/* Status sheet slider values, 0..1000 (kernel code has no SSE/FPU access,
 * so these are fixed-point rather than float). */
static int brightness_level = 1000;            /* Display brightness slider (150..1000); 1000 = native full brightness */
static int date_format = DATE_FMT_MDY;         /* Global / settings date format (WP-315) */
static bool shutdown_dialog_active = false;
static uint64_t shutdown_dialog_t0 = 0;
static int shutdown_target_action = 1;         /* 0 restart, 1 shutdown */

/* ---- toasts (docs/design/rail.md #5) ---- */
#define MAX_TOASTS   4
#define TOAST_W      320
#define TOAST_H      72
#define TOAST_GAP    10
#define TOAST_AUTO_MS 5000
#define TOAST_ANIM_MS 220
struct toast {
    bool used, closing;
    char title[48], body[80];
    uint32_t accent;
    uint64_t t0;          /* slide-in start */
    uint64_t close_t0;    /* slide-out start (valid when closing) */
};
static struct toast toasts[MAX_TOASTS];

static int clampi(int v, int lo, int hi)
{
    return v < lo ? lo : v > hi ? hi : v;
}

bool gui_active(void)    { return active; }
static bool kmenu_is_open(void);
static void kmenu_toggle(void);
static void kmenu_char(uint32_t cp);
static bool alttab_is_open(void);
bool gui_menu_open(void) { return shutdown_dialog_active || kmenu_is_open() || cmdbar_open || alttab_is_open() || (status_open && qs_wifi_pw_open); }

static void add_damage(struct rect r)
{
    r = rect_intersect(r, (struct rect){ 0, 0, W, H });
    if (rect_empty(r))
        return;
    for (;;) {
        int hit = -1;
        for (int i = 0; i < ndmg; i++) {
            struct rect u = rect_union(dmg[i], r);
            int64_t au = (int64_t)u.w * u.h, as = (int64_t)dmg[i].w * dmg[i].h + (int64_t)r.w * r.h;
            if (!rect_empty(rect_intersect(dmg[i], r)) || au * 2 <= as * 3) {
                hit = i;
                r = u;
                break;
            }
        }
        if (hit < 0)
            break;
        dmg[hit] = dmg[--ndmg];                 /* absorbed into r; look for further merges */
    }
    if (gui_tune_dmgone && ndmg) {
        for (int i = 0; i < ndmg; i++)
            r = rect_union(r, dmg[i]);
        ndmg = 0;
    }
    if (ndmg == MAXDMG) {
        for (int i = 0; i < ndmg; i++)
            r = rect_union(r, dmg[i]);
        ndmg = 0;
    }
    dmg[ndmg++] = r;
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
/* height of the Rail title bar of window w: 0 for a borderless (client-decorated) window */
static int title_h(const struct gwin *w) { return w->borderless ? 0 : TITLE_H; }
static struct rect client_rect(const struct gwin *w) { int th = title_h(w); return (struct rect){ w->x, w->y + th, w->w, w->h - th }; }
static struct rect button_rect(const struct gwin *w, int k)
{
    return (struct rect){ w->x + w->w - (k + 1) * WIN_BTN - 8, w->y + (TITLE_H - WIN_BTN) / 2, WIN_BTN, WIN_BTN };
}

/* the rail's actual width: docs/design/rail.md #2 -- 56px at >=900px screen
 * height, 52px below. */
static int rail_w(void) { return H >= 900 ? RAIL_W : RAIL_W_SMALL; }

/* target geometry for a snap side: 1 = left half, 2 = right half, 3 = full
 * (maximize). The usable area always starts right of the rail. */
static struct rect snap_target(int side)
{
    int rw = rail_w();
    if (side == 1)
        return (struct rect){ rw, 0, (W - rw) / 2, H };
    if (side == 2)
        return (struct rect){ rw + (W - rw) / 2, 0, W - rw - (W - rw) / 2, H };
    return (struct rect){ rw, 0, W - rw, H };
}

static struct rect icon_rect(int i)
{
    int rw = rail_w();
    int per = MAX(1, (H - 14) / 96);
    return (struct rect){ rw + 14 + (i / per) * 100, 14 + (i % per) * 96, 92, 88 };
}

/* ---- the rail (docs/design/rail.md #2): left edge, full height ---- */
static struct rect rail_rect(void) { return (struct rect){ 0, 0, rail_w(), H }; }
static struct rect rail_mark_rect(void)
{
    int rw = rail_w();
    return (struct rect){ (rw - 40) / 2, 10, 40, 40 };
}
#define RAIL_STATUS_H 118    /* wifi/battery/volume row + 2-line time + day (high legibility) */
static struct rect rail_status_rect(void)
{
    int rw = rail_w();
    return (struct rect){ 0, H - RAIL_STATUS_H, rw, RAIL_STATUS_H };
}
#define RAIL_WS_H (NWORKSPACES * 3 + (NWORKSPACES - 1) * 6)
static struct rect rail_ws_rect(void)
{
    int rw = rail_w();
    return (struct rect){ (rw - 12) / 2, H - RAIL_STATUS_H - 16 - RAIL_WS_H, 12, RAIL_WS_H };
}
static struct rect rail_ws_bar_rect(int i)
{
    struct rect ws = rail_ws_rect();
    return (struct rect){ ws.x, ws.y + i * 9, 12, 3 };
}
/* apps shown on the rail: pinned apps (fixed order) first, then any running
 * app that isn't pinned, appended once. Returns the count written to list. */
static int rail_apps(int *list)
{
    int n = 0;
    for (int i = 0; i < APP_COUNT; i++)
        if (apps[i].pinned)
            list[n++] = i;
    for (int i = 0; i < APP_ALL; i++) {
        if (apps[i].pinned)
            continue;
        bool running = false;
        for (int wi = 0; wi < MAXWIN; wi++)
            if (wins[wi].used && !wins[wi].closing && wins[wi].app == i) {
                running = true;
                break;
            }
        if (running)
            list[n++] = i;
    }
    return n;
}
static struct rect rail_item_rect(int k)
{
    int rw = rail_w();
    int y0 = rail_mark_rect().y + rail_mark_rect().h + 14;
    return (struct rect){ (rw - RAIL_ICON) / 2, y0 + k * (RAIL_ICON + RAIL_GAP), RAIL_ICON, RAIL_ICON };
}
/* windows belonging to app `app` on any workspace: used to cycle through
 * several windows of one app on a rail click. */
static int app_windows(int app, int *list)
{
    int n = 0;
    for (int i = 0; i < MAXWIN; i++)
        if (wins[i].used && !wins[i].closing && wins[i].app == app)
            list[n++] = i;
    return n;
}

/* ---- the command bar (docs/design/rail.md #3): replaces any start menu ---- */
static struct rect cmdbar_rect(void)
{
    return (struct rect){ (W - CMDBAR_W) / 2, H * THEME_CMDBAR_TOP_PCT / 100, CMDBAR_W, CMDBAR_H };
}
static struct rect cmdbar_outer(void)
{
    struct rect c = cmdbar_rect();
    int extra_h = CMDBAR_MAXROWS * CMDBAR_ROW_H + 24;
    return (struct rect){ c.x - 16, c.y - 16, c.w + 32, c.h + extra_h + 32 };
}
static struct rect cmdbar_row_rect(int k)
{
    struct rect c = cmdbar_rect();
    return (struct rect){ c.x, c.y + c.h + 10 + k * CMDBAR_ROW_H, c.w, CMDBAR_ROW_H };
}

/* ---- stacking and focus ---- */

static bool shown(const struct gwin *w)
{
    return w->used && !w->minimized && !w->hidden && w->workspace == current_ws;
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
    add_damage(rail_rect());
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
    int fgi = (c >> 8) & 15, bgi = (c >> 12) & 15;
    /* docs/design/rail.md #7: Terminal bg #121316, text #C9CBD0, amber
     * cursor. Only the default fg/bg indices (7 and 0) are remapped so
     * explicit ANSI colours (used by e.g. `ls --color`) are unaffected, and
     * the shared VGA-style term_palette (also used by the boot console and
     * kernel panic screen, out of scope here) stays untouched. */
    uint32_t fg = fgi == 7 ? TEXT : term_palette[fgi];
    uint32_t bg = bgi == 0 ? TERM_BG : term_palette[bgi];
    if (cursor) {
        fg = TERM_BG;
        bg = ACCENT;
    }
    int px = PAD_X + col * 8, py = PAD_Y + row * 16;
    gfx_fill(&w->content, px, py, 8, 16, bg);
    uint32_t slot_cp = ch < 0x20 ? term_cp_for_slot(ch) : 0;     /* WP-290: Turkish letters etc. */
    if (slot_cp) {
        char u[4];
        int n = utf8_encode(slot_cp, u);
        text_draw_utf8(&w->content, px, py, &font_mono, u, n, fg);
    } else if (ch >= 0xB0 && ch <= 0xDF) {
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
    /* WP-293: window sounds.  A client-decorated window that covers less than a sixth of the screen is a popup or
     * tooltip of its application (Firefox menus): no sound for those. */
    if (!(w->borderless && (int64_t)w->w * w->h * 6 < (int64_t)W * H))
        ui_snd(kind == ANIM_OPEN ? SND_WIN_OPEN : kind == ANIM_CLOSE ? SND_WIN_CLOSE :
               kind == ANIM_MIN ? SND_WIN_MIN : SND_WIN_RESTORE);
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

/* 0..256, eased out: docs/design/rail.md #4's 220ms workspace slide. */
static int ws_anim_progress(void)
{
    uint64_t t = timer_ticks() - ws_anim_t0;
    int p = t >= WS_ANIM_MS ? 256 : (int)(t * 256 / WS_ANIM_MS);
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
    if (ev->type == WEV_MOUSE_REL && w->evn) {
        struct win_event *last = &w->evq[(w->evh + w->evn - 1) % EVQ];
        if (last->type == WEV_MOUSE_REL) {
            last->x += ev->x;
            last->y += ev->y;
            return;
        }
    }
    if (w->evn == EVQ) {
        w->evh = (w->evh + 1) % EVQ;
        w->evn--;
    }
    w->evq[(w->evh + w->evn) % EVQ] = *ev;
    w->evn++;
    wakeup_exact(w);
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
    while (w->present_busy > 0)
        sleep_on(&w->present_busy);
    uint32_t *px = kmalloc((size_t)cw * ch * 4);
    if (!px)
        return false;
    kfree(w->content.px);
    w->content = (struct surface){ px, cw, ch, cw, { 0, 0, cw, ch } };
    gfx_fill(&w->content, 0, 0, cw, ch, TITLE_FOCUS);
    w->presented = false;
    struct win_event ev;
    memset(&ev, 0, sizeof ev);
    ev.type = WEV_RESIZE;
    ev.w = cw;
    ev.h = ch;
    ev.buttons = (w->maximized ? WSTATE_MAXIMIZED : 0) | (w->snapped == 1 ? WSTATE_TILED_L : 0) |
                 (w->snapped == 2 ? WSTATE_TILED_R : 0);
    push_event(w, &ev);
    return true;
}

/* ---- window lifetime ---- */

static void win_destroy(int wi)
{
    struct gwin *w = &wins[wi];
    while (w->used && w->present_busy > 0)
        sleep_on(&w->present_busy);
    if (!w->used)
        return;
    add_damage(anim_area(w));
    add_damage(rail_rect());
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
    if ((hot.kind == T_WIN || hot.kind == T_RAIL_APP) && hot.index == wi)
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
    add_damage(rail_rect());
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
                proc_kill(t->pid, 1 /* SIGHUP: raw POSIX signal, see proc_kill */);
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
    add_damage(rail_rect());
}

static void set_geometry(int wi, int x, int y, int ww, int wh)
{
    struct gwin *w = &wins[wi];
    add_damage(win_outer(w));
    if (ww != w->w || wh != w->h) {
        if (w->kind == WIN_APP) {
            if (!app_resize(w, ww, wh - title_h(w)))
                return;
        } else if (!alloc_term_buffers(w, ww, wh - title_h(w), true)) {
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
        set_geometry(wi, rail_w(), 0, W - rail_w(), H);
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
    add_damage(rail_rect());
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

static int toast_snd = SND_NOTIFY;     /* WP-228: sound of the next toast */
static void draw_speaker(struct surface *s, int x, int y, int vol, bool mute, uint32_t col);

/* start dragging window wi by its title (or, for a client-decorated window, by whatever the client says
 * is its title): pops a maximized/snapped window back to its previous size keeping the cursor at the
 * same relative spot, so the drag continues smoothly. */
static struct rect cursor_rect(void);
static void begin_move(int wi)
{
    struct gwin *w = &wins[wi];
    if (w->maximized || w->snapped) {
        int rel = w->w ? clampi(mx - w->x, 0, w->w) : 0;
        int frac_num = rel, frac_den = w->w ? w->w : 1;
        w->maximized = false;
        w->snapped = 0;
        set_geometry(wi, w->nx, w->ny, w->nw, w->nh);
        mx = w->x + w->nw * frac_num / frac_den;
    }
    drag_mode = DRAG_MOVE;
    add_damage(cursor_rect());
    cursor_shape = CURSOR_MOVE;
    drag_win = wi;
    drag_dx = mx - w->x;
    drag_dy = my - w->y;
    snap_preview = 0;
}

static void begin_resize(int wi, int edges)
{
    struct gwin *w = &wins[wi];
    drag_mode = DRAG_RESIZE;
    drag_win = wi;
    drag_edges = edges;
    drag_mx = mx;
    drag_my = my;
    drag_start = drag_rect = win_rect(w);
    add_damage(win_outer(w));
}

/* ---- Wayland app ids -> rail entries (WP-227) ---- */

static char dyn_id[APP_DYN_MAX][32], dyn_name[APP_DYN_MAX][32];

static bool app_in_use(int app)
{
    for (int i = 0; i < MAXWIN; i++)
        if (wins[i].used && !wins[i].closing && wins[i].app == app)
            return true;
    return false;
}

static bool streq_ci(const char *a, const char *b)
{
    for (; *a && *b; a++, b++) {
        char x = *a >= 'A' && *a <= 'Z' ? *a + 32 : *a, y = *b >= 'A' && *b <= 'Z' ? *b + 32 : *b;
        if (x != y)
            return false;
    }
    return !*a && !*b;
}

/* "foot" -> "Foot", "org.gtk.Demo" -> "Demo", "my-app_x" -> "My app x" */
static void pretty_appid(char *out, size_t cap, const char *id)
{
    const char *p = id, *last = id;
    for (; *p; p++)
        if (*p == '.' && p[1])
            last = p + 1;
    size_t n = 0;
    for (; *last && n + 1 < cap; last++, n++) {
        char c = *last == '-' || *last == '_' ? ' ' : *last;
        if (n == 0 && c >= 'a' && c <= 'z')
            c -= 32;
        out[n] = c;
    }
    out[n] = 0;
    if (!n)
        strlcpy(out, T("Linux app"), cap);
}


/* ---- installed Linux programs (freedesktop .desktop files) ---------------------------------------
 * The .desktop files in /usr/share/applications are how a Linux program says "I am an application": a name, a
 * command and (optionally) the Wayland app id its window will carry. Those entries are listed in the start menu
 * and give a running window its proper name on the Rail, with no per-program code here.
 * Built-in apps (Firefox, Prism ...) keep their own entries. Read once, a few seconds after boot (the
 * payload image may not be readable yet; an empty or missing folder is retried). */
#define DESK_APPS_DIR "/linux/usr/share/applications"
static char desk_id[APP_DESK_MAX][48], desk_name[APP_DESK_MAX][40], desk_cls[APP_DESK_MAX][48];
static char desk_path[APP_DESK_MAX][96], desk_a1[APP_DESK_MAX][96], desk_a2[APP_DESK_MAX][96];
static int desk_n;
static bool desk_done;
static uint64_t desk_try_at;

static const char *path_base(const char *p)
{
    const char *b = p;
    for (const char *q = p; *q; q++)
        if (*q == '/')
            b = q + 1;
    return b;
}

/* "prismlauncher %U --flag" -> program path + at most two arguments; field codes (%u %F ...) are dropped */
static void desk_split_exec(const char *exec, int k)
{
    char tok[3][96];
    int nt = 0;
    const char *c = exec;
    while (*c && nt < 3) {
        while (*c == ' ' || *c == '\t')
            c++;
        if (!*c)
            break;
        char t[96];
        size_t n = 0;
        bool q = false;
        while (*c && (q || (*c != ' ' && *c != '\t'))) {
            if (*c == '"') {
                q = !q;
                c++;
                continue;
            }
            if (*c == '\\' && c[1]) {
                c++;
            }
            if (n + 1 < sizeof t)
                t[n++] = *c;
            c++;
        }
        t[n] = 0;
        if (n == 2 && t[0] == '%' && t[1] != '%')
            continue;                                /* %f %F %u %U %i %c %k ... */
        strlcpy(tok[nt++], t, sizeof tok[0]);
    }
    desk_path[k][0] = desk_a1[k][0] = desk_a2[k][0] = 0;
    if (nt == 0)
        return;
    if (tok[0][0] == '/') {
        strlcpy(desk_path[k], tok[0], sizeof desk_path[0]);
    } else {
        char cand[128];
        int err = 0;
        ksnprintf(cand, sizeof cand, "/linux/usr/bin/%s", tok[0]);
        if (!vfs_lookup(cand, &err)) {
            ksnprintf(cand, sizeof cand, "/linux/bin/%s", tok[0]);
            if (!vfs_lookup(cand, &err))
                ksnprintf(cand, sizeof cand, "/linux/usr/bin/%s", tok[0]);
        }
        strlcpy(desk_path[k], cand, sizeof desk_path[0]);
    }
    if (nt > 1)
        strlcpy(desk_a1[k], tok[1], sizeof desk_a1[0]);
    if (nt > 2)
        strlcpy(desk_a2[k], tok[2], sizeof desk_a2[0]);
}

static bool desk_parse(const char *text, const char *file_id)
{
    char name[40] = "", exec[200] = "", cls[48] = "";
    bool in_main = false, nodisplay = false, term = false, is_app = true;
    const char *p = text;
    while (*p) {
        const char *e = p;
        while (*e && *e != '\n')
            e++;
        size_t len = (size_t)(e - p);
        char line[240];
        if (len >= sizeof line)
            len = sizeof line - 1;
        memcpy(line, p, len);
        line[len] = 0;
        if (len && line[len - 1] == '\r')
            line[len - 1] = 0;
        p = *e ? e + 1 : e;
        if (line[0] == '[') {
            in_main = !strcmp(line, "[Desktop Entry]");
            continue;
        }
        if (!in_main)
            continue;
        if (!strncmp(line, "Name=", 5)) strlcpy(name, line + 5, sizeof name);
        else if (!strncmp(line, "Exec=", 5)) strlcpy(exec, line + 5, sizeof exec);
        else if (!strncmp(line, "StartupWMClass=", 15)) strlcpy(cls, line + 15, sizeof cls);
        else if (!strcmp(line, "NoDisplay=true") || !strcmp(line, "Hidden=true")) nodisplay = true;
        else if (!strcmp(line, "Terminal=true")) term = true;
        else if (!strncmp(line, "Type=", 5) && strcmp(line + 5, "Application") != 0) is_app = false;
    }
    if (!is_app || nodisplay || term || !name[0] || !exec[0] || desk_n >= APP_DESK_MAX)
        return false;
    int k = desk_n;
    desk_split_exec(exec, k);
    if (!desk_path[k][0])
        return false;
    for (int i = 0; i < APP_COUNT; i++)                 /* the built-in entries already cover these */
        if (apps[i].path && !strcmp(path_base(apps[i].path), path_base(desk_path[k])))
            return false;
    strlcpy(desk_id[k], file_id, sizeof desk_id[0]);
    strlcpy(desk_name[k], name, sizeof desk_name[0]);
    strlcpy(desk_cls[k], cls, sizeof desk_cls[0]);
    apps[APP_DESK + k] = (struct app_def){ desk_name[k], desk_path[k], desk_a1[k][0] ? desk_a1[k] : NULL,
                                           desk_a2[k][0] ? desk_a2[k] : NULL, ICON_APP, true, false, 0x94A3B8,
                                           app_icon_find(file_id) };
    desk_n++;
    return true;
}

static void desk_scan(void)
{
    if (desk_done || timer_ticks() < desk_try_at)
        return;
    desk_try_at = timer_ticks() + 5000;
    int err = 0;
    struct file *d = vfs_open(DESK_APPS_DIR, O_RDONLY, &err);
    if (!d)
        return;
    struct dirent de;
    while (vfs_readdir(d, &de) > 0) {
        size_t nl = strlen(de.d_name);
        if (de.d_type == DT_DIR || nl < 9 || strcmp(de.d_name + nl - 8, ".desktop") != 0)
            continue;
        char full[160];
        ksnprintf(full, sizeof full, DESK_APPS_DIR "/%s", de.d_name);
        struct file *f = vfs_open(full, O_RDONLY, &err);
        if (!f)
            continue;
        static char text[4096];
        ssize_t n = vfs_read(f, text, sizeof text - 1);
        file_close(f);
        if (n <= 0)
            continue;
        text[n] = 0;
        char id[48];
        strlcpy(id, de.d_name, sizeof id);
        id[nl - 8 < sizeof id ? nl - 8 : sizeof id - 1] = 0;
        desk_parse(text, id);
    }
    file_close(d);
    desk_done = true;
}

/* a running window's Wayland app id -> its .desktop entry, or -1 */
static int desk_match(const char *id)
{
    desk_scan();
    for (int k = 0; k < desk_n; k++)
        if (streq_ci(desk_id[k], id) || (desk_cls[k][0] && streq_ci(desk_cls[k], id)) ||
            streq_ci(path_base(desk_path[k]), id))
            return APP_DESK + k;
    return -1;
}

/* the rail entry for a Wayland app id: a built-in Linux app ("firefox" -> Firefox), else one entry per
 * distinct unknown id with a prettified name, else the generic "Linux app" */
static int app_for_id(const char *id)
{
    if (streq_ci(id, "minecraft") || streq_ci(id, "org.prismlauncher.PrismLauncher") || streq_ci(id, "prismlauncher"))
        return APP_MINECRAFT;
    for (int i = 0; i < APP_COUNT; i++) {
        const char *path = apps[i].path;
        if (!path || strncmp(path, "/linux/", 7) != 0)
            continue;
        const char *base = path;
        for (const char *q = path; *q; q++)
            if (*q == '/')
                base = q + 1;
        if (streq_ci(base, id) || (i == APP_FIREFOX && (streq_ci(id, "org.mozilla.firefox") || streq_ci(id, "firefox-esr"))))
            return i;
    }
    int dk = desk_match(id);
    if (dk >= 0)
        return dk;
    for (int k = 0; k < APP_DYN_MAX; k++)
        if (dyn_id[k][0] && !strcmp(dyn_id[k], id))
            return APP_DYN + k;
    for (int k = 0; k < APP_DYN_MAX; k++)
        if (!app_in_use(APP_DYN + k)) {
            strlcpy(dyn_id[k], id, sizeof dyn_id[k]);
            pretty_appid(dyn_name[k], sizeof dyn_name[k], id);
            apps[APP_DYN + k] = (struct app_def){ dyn_name[k], NULL, NULL, NULL, ICON_APP, false, false, 0x94A3B8, NULL };
            apps[APP_DYN + k].cimg = app_icon_find(id);
            return APP_DYN + k;
        }
    return APP_LINUX;
}

static int firefox_pid;
static bool firefox_mapped;

static void set_appid(struct gwin *w, const char *id)
{
    strlcpy(w->appid, id, sizeof w->appid);
    if (!w->appid[0])
        return;
    int a = app_for_id(w->appid);
    if (a == APP_FIREFOX)
        firefox_mapped = true;
    if (a != w->app) {
        w->app = a;
        w->icon = apps[a].icon;
        add_damage(win_outer(w));
        add_damage(rail_rect());
    }
}

static void set_borderless(int wi, bool b)
{
    struct gwin *w = &wins[wi];
    if (w->borderless == b)
        return;
    add_damage(win_outer(w));
    w->borderless = b;
    w->h += b ? -TITLE_H : TITLE_H;          /* the client area keeps its size */
    add_damage(win_outer(w));
}

static void push_state_event(struct gwin *w)
{
    struct win_event ev;
    memset(&ev, 0, sizeof ev);
    ev.type = WEV_RESIZE;
    ev.w = w->content.w;
    ev.h = w->content.h;
    ev.buttons = (w->maximized ? WSTATE_MAXIMIZED : 0) | (w->snapped == 1 ? WSTATE_TILED_L : 0) |
                 (w->snapped == 2 ? WSTATE_TILED_R : 0);
    push_event(w, &ev);
}

static void push_toast(const char *title, const char *body, uint32_t accent);

#define LAUNCH_Q_SIZE 8
struct pending_launch {
    bool is_term;
    int app;
    bool has_arg;
    char arg[128];
};
static struct pending_launch launch_q[LAUNCH_Q_SIZE];
static int launch_qh, launch_qt;
static int gui_launch_chan;

static bool app_launchable(int app)
{
    return (app >= 0 && app < APP_COUNT) || (app >= APP_DESK && app < APP_DESK + desk_n);
}

static int launch_app_now(int app, const char *arg)
{
    if (!active || !app_launchable(app))
        return -1;
    if (app == APP_FIREFOX) {          /* WP-216: the Firefox files live in the payload image */
        int perr = 0;
        if (!vfs_lookup("/linux/opt/firefox/firefox-bin", &perr)) {
            toast_snd = SND_ERROR;
            push_toast("Firefox", T("Firefox files not found on this boot medium"), ACCENT_BROWSER);
            return -1;
        }
    }
    if (app == APP_FIREFOX && firefox_pid > 0) {   /* WP-294: a second start would hit Firefox's own (English) profile-lock dialog */
        struct task *ft = task_find(firefox_pid);
        if (ft && ft->state != TASK_ZOMBIE && ft->state != TASK_DEAD) {
            int fw = -1;
            for (int i = 0; i < MAXWIN; i++)
                if (wins[i].used && !wins[i].closing && wins[i].app == APP_FIREFOX)
                    fw = i;
            if (fw >= 0)
                restore(fw);
            else
                push_toast("Firefox", T("Firefox is already running or starting, please wait"), ACCENT_BROWSER);
            return 0;
        }
        firefox_pid = 0;
    }
    if (apps[app].gui) {
        char *argv[4] = { (char *)apps[app].path, NULL, NULL, NULL };
        int ac = 1;
        if (app >= APP_DESK) {                      /* a .desktop entry: the arguments of its Exec line */
            if (apps[app].arg1)
                argv[ac++] = (char *)apps[app].arg1;
            if (apps[app].arg2)
                argv[ac++] = (char *)apps[app].arg2;
        } else if (arg) {
            argv[ac++] = (char *)arg;
        }
        int gp = proc_spawn(apps[app].path, argv, ac, tty_console(), 1);
        if (gp > 0 && app == APP_FIREFOX) {
            firefox_pid = gp;
            firefox_mapped = false;
        } else if (gp < 0 && app == APP_FIREFOX) {
            toast_snd = SND_ERROR;
            push_toast("Firefox", T("Failed to start Firefox"), ACCENT_BROWSER);
        }
        return gp < 0 ? -1 : 0;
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
    w->workspace = current_ws;
    strlcpy(w->title, T(apps[app].name), sizeof w->title);
    w->w = cw;
    w->h = ch + TITLE_H;
    int n = cascade++ % 6;
    int rw0 = rail_w();
    w->x = clampi(rw0 + (W - rw0 - w->w) / 2 - 70 + n * 30, rw0, MAX(rw0, W - w->w));
    w->y = clampi(36 + n * 30, 0, MAX(0, H - w->h));
    w->tty = tty_alloc(&w->term, w);
    if (!w->tty) {
        win_destroy(wi);
        return -1;
    }
    zorder[nz++] = wi;
    focus(wi);
    start_anim(w, ANIM_OPEN);
    add_damage(rail_rect());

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

static int launch_app(int app, const char *arg)
{
    if (!active || !app_launchable(app))
        return -1;
    if (kcompositor_task && current != kcompositor_task) {
        int next = (launch_qt + 1) % LAUNCH_Q_SIZE;
        if (next != launch_qh) {
            launch_q[launch_qt].is_term = false;
            launch_q[launch_qt].app = app;
            launch_q[launch_qt].has_arg = arg != NULL;
            if (arg)
                strlcpy(launch_q[launch_qt].arg, arg, sizeof launch_q[launch_qt].arg);
            else
                launch_q[launch_qt].arg[0] = 0;
            launch_qt = next;
            wakeup_exact(&gui_launch_chan);
        }
        return 0;
    }
    return launch_app_now(app, arg);
}

int gui_launch(int app)
{
    return launch_app(app, NULL);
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

/* ---- the command bar (docs/design/rail.md #3): replaces any start menu ---- */

static bool contains_ci(const char *hay, const char *needle)
{
    return utf8_contains_fold(hay, needle);        /* WP-290: Turkish-aware, ignores diacritics */
}

/* a tiny integer expression evaluator for the inline calculator: + - * / and
 * parens, left-to-right with standard precedence. Returns true and *out on
 * success; kernel code has no float support, so results are integer-only
 * (division truncates) -- fine for the "21*2" -> "= 42" style the spec shows. */
struct calc_parser { const char *p; bool ok; };
static int64_t calc_expr(struct calc_parser *cp);
static void calc_skip(struct calc_parser *cp) { while (*cp->p == ' ') cp->p++; }
static int64_t calc_atom(struct calc_parser *cp)
{
    calc_skip(cp);
    if (*cp->p == '(') {
        cp->p++;
        int64_t v = calc_expr(cp);
        calc_skip(cp);
        if (*cp->p == ')') cp->p++; else cp->ok = false;
        return v;
    }
    if (*cp->p == '-') { cp->p++; return -calc_atom(cp); }
    if (*cp->p == '+') { cp->p++; return calc_atom(cp); }
    if (*cp->p < '0' || *cp->p > '9') { cp->ok = false; return 0; }
    int64_t v = 0;
    while (*cp->p >= '0' && *cp->p <= '9') { v = v * 10 + (*cp->p - '0'); cp->p++; }
    return v;
}
static int64_t calc_term(struct calc_parser *cp)
{
    int64_t v = calc_atom(cp);
    for (;;) {
        calc_skip(cp);
        if (*cp->p == '*') { cp->p++; v *= calc_atom(cp); }
        else if (*cp->p == '/') { cp->p++; int64_t d = calc_atom(cp); v = d ? v / d : 0; if (!d) cp->ok = false; }
        else break;
    }
    return v;
}
static int64_t calc_expr(struct calc_parser *cp)
{
    int64_t v = calc_term(cp);
    for (;;) {
        calc_skip(cp);
        if (*cp->p == '+') { cp->p++; v += calc_term(cp); }
        else if (*cp->p == '-') { cp->p++; v -= calc_term(cp); }
        else break;
    }
    return v;
}
static bool calc_eval(const char *q, int64_t *out)
{
    bool has_op = false, has_digit = false;
    for (const char *c = q; *c; c++) {
        if (*c >= '0' && *c <= '9') has_digit = true;
        else if (strchr("+-*/(). ", *c)) { if (strchr("+-*/", *c)) has_op = true; }
        else return false;
    }
    if (!has_digit || !has_op)
        return false;
    struct calc_parser cp = { q, true };
    int64_t v = calc_expr(&cp);
    calc_skip(&cp);
    if (!cp.ok || *cp.p)
        return false;
    *out = v;
    return true;
}

static const char *const settings_keywords[] = { "wifi", "wallpaper", "display", "about" };

static void cmdbar_refresh(void)
{
    nresults = 0;
    const char *q = cmdbar_query;
    if (q[0] == '>') {
        const char *cmd = q + 1;
        while (*cmd == ' ') cmd++;
        struct cmdbar_result *r = &results[nresults++];
        r->kind = RES_RUN;
        ksnprintf(r->text, sizeof r->text, T("Run: %s"), cmd[0] ? cmd : T("(nothing)"));
        r->sub[0] = 0;
    } else if (q[0] == '?') {
        const char *words = q + 1;
        while (*words == ' ') words++;
        struct cmdbar_result *r = &results[nresults++];
        r->kind = RES_SEARCH;
        ksnprintf(r->text, sizeof r->text, T("Search the web for \"%s\""), words);
        r->sub[0] = 0;
    } else {
        int64_t v;
        if (q[0] && calc_eval(q, &v)) {
            struct cmdbar_result *r = &results[nresults++];
            r->kind = RES_CALC;
            ksnprintf(r->text, sizeof r->text, "%s", q);
            ksnprintf(r->sub, sizeof r->sub, "= %lld", (long long)v);
        }
        for (int i = 0; i < APP_COUNT && nresults < (int)ARRAY_SIZE(results); i++)
            if (!q[0] || contains_ci(apps[i].name, q) || contains_ci(T(apps[i].name), q)) {
                struct cmdbar_result *r = &results[nresults++];
                r->kind = RES_APP;
                r->app = i;
                strlcpy(r->text, T(apps[i].name), sizeof r->text);
                if (i == APP_MINES || i == APP_SOLITAIRE || i == APP_2048)
                    strlcpy(r->sub, T("Games"), sizeof r->sub);   /* the "Games" group in the command bar */
                else
                    r->sub[0] = 0;
            }
        if (q[0])
            for (size_t k = 0; k < ARRAY_SIZE(settings_keywords) && nresults < (int)ARRAY_SIZE(results); k++)
                if (contains_ci(settings_keywords[k], q)) {
                    struct cmdbar_result *r = &results[nresults++];
                    r->kind = RES_SETTINGS;
                    r->app = APP_SETTINGS;
                    ksnprintf(r->text, sizeof r->text, "%s", T("Settings"));
                    ksnprintf(r->sub, sizeof r->sub, "%s", settings_keywords[k]);
                }
        if (q[0] && nresults == 0) {
            struct cmdbar_result *r = &results[nresults++];
            r->kind = RES_SEARCH;
            ksnprintf(r->text, sizeof r->text, T("Search the web for \"%s\""), q);
            r->sub[0] = 0;
        }
    }
    if (nresults > CMDBAR_MAXROWS)
        nresults = CMDBAR_MAXROWS;
    cmdbar_sel = nresults ? 0 : -1;
}

static void set_cmdbar(bool open)
{
    if (cmdbar_open == open)
        return;
    cmdbar_open = open;
    if (open)
        ui_snd(SND_MENU_OPEN);
    if (open) {
        cmdbar_closing = false;
        cmdbar_len = 0;
        cmdbar_query[0] = 0;
        cmdbar_refresh();
        cmdbar_t0 = timer_ticks();
    } else {
        cmdbar_closing = true;               /* fade out instead of vanishing instantly */
        cmdbar_close_t0 = timer_ticks();
    }
    add_damage(cmdbar_outer());
    add_damage(rail_rect());
}

/* The Status sheet's own slide open/close (docs/design/rail.md #5),
 * mirroring set_cmdbar's fade/slide-out-instead-of-vanishing pattern. */
static void set_status(bool open)
{
    if (status_open == open)
        return;
    status_open = open;
    if (open)
        ui_snd(SND_MENU_OPEN);
    if (open) {
        status_closing = false;
        status_subview = STATUS_SUB_MAIN;
        qs_wifi_pw_open = false;
        qs_wifi_pw[0] = 0;
        qs_wifi_pw_len = 0;
        status_t0 = timer_ticks();
    } else {
        status_closing = true;
        qs_wifi_pw_open = false;
        status_close_t0 = timer_ticks();
    }
    add_damage((struct rect){ 0, 0, W, H });
}

void gui_toggle_menu(void)
{
    if (active && !locked)
        kmenu_toggle();
}

void gui_switch_workspace(int dir)
{
    if (!active || locked || !dir)
        return;
    ensure_ws_snap();
    render_desktop_ws(&ws_snap[0], current_ws);
    current_ws = (current_ws + dir + NWORKSPACES) % NWORKSPACES;
    render_desktop_ws(&ws_snap[1], current_ws);
    ws_slide_dir = dir;
    ws_sliding = true;
    ws_anim_t0 = timer_ticks();
    add_damage((struct rect){ 0, 0, W, H });
}

static void message_screen(const char *line1, const char *line2)
{
    struct surface *s = back;
    s->clip = (struct rect){ 0, 0, W, H };
    gfx_fill(s, 0, 0, W, H, THEME_BG_BASE);
    gfx_lumos_logo(s, W * 4, (H / 2 - 68) * 8, 64 * 8, LOGO_ICON_Q8, NULL, 0, 255);
    text_draw_center(s, (struct rect){ 0, H / 2 - 20, W, 30 }, &font_large, line1, TEXT_HI);
    if (line2)
        text_draw_center(s, (struct rect){ 0, H / 2 + 16, W, 20 }, &font_ui, line2, TEXT_DIM);
    fb_blit((struct rect){ 0, 0, W, H });
}

/* WP-293: let the shutdown sound finish (at most 2 s after it started) before the power goes away.  The
 * machine is idle here: sleep in hlt until the next timer tick, no spinning. */
static void power_wait_sound(uint64_t t0)
{
    sti();
    while (audio_sound_busy() && timer_ticks() - t0 < 2000)
        hlt();
}

static void power_action_execute(int which)
{
    audio_sound(SND_SHUTDOWN);                  /* WP-293: starts now, plays while the files are saved */
    uint64_t snd_t0 = timer_ticks();
    if (which == 0) {
        message_screen(T("Restarting..."), T("Saving your files"));
        persist_flush();
        power_wait_sound(snd_t0);
        power_reboot();
    }
    message_screen(T("Shutting down..."), T("Saving your files"));
    persist_flush();
    power_wait_sound(snd_t0);
    power_off();
    message_screen(T("It is now safe to turn off your computer."), T("Hold the power button for a few seconds"));
    cli();
    for (;;)
        hlt();
}

static struct rect shutdown_dialog_rect(void)
{
    int dw = 380, dh = 180;
    return (struct rect){ (W - dw) / 2, (H - dh) / 2, dw, dh };
}

static struct rect shutdown_abort_btn_rect(void)
{
    struct rect dr = shutdown_dialog_rect();
    int bw = 120, bh = 36;
    return (struct rect){ dr.x + (dr.w - bw) / 2, dr.y + dr.h - bh - 24, bw, bh };
}

static void kmenu_close(void);

static void power_action(int which)
{
    shutdown_dialog_active = true;
    shutdown_dialog_t0 = timer_ticks();
    shutdown_target_action = which;
    set_status(false);
    if (kmenu_is_open())
        kmenu_close();
    add_damage((struct rect){ 0, 0, W, H });
}

static void launch_terminal_cmd_now(const char *cmd)
{
    int wi = -1;
    for (int i = 0; i < MAXWIN; i++)
        if (!wins[i].used) { wi = i; break; }
    if (wi < 0)
        return;
    struct gwin *w = &wins[wi];
    memset(w, 0, sizeof *w);
    int cw = 80 * 8 + 2 * PAD_X, ch = 25 * 16 + 2 * PAD_Y;
    if (!alloc_term_buffers(w, cw, ch, false))
        return;
    w->used = true;
    w->kind = WIN_TERM;
    w->app = APP_TERMINAL;
    w->icon = ICON_TERMINAL;
    w->workspace = current_ws;
    strlcpy(w->title, T("Terminal"), sizeof w->title);
    w->w = cw;
    w->h = ch + TITLE_H;
    int n = cascade++ % 6;
    int rw = rail_w();
    w->x = clampi(rw + (W - rw - w->w) / 2 + n * 30, rw, MAX(rw, W - w->w));
    w->y = clampi(36 + n * 30, 0, MAX(0, H - w->h));
    w->tty = tty_alloc(&w->term, w);
    if (!w->tty) { win_destroy(wi); return; }
    zorder[nz++] = wi;
    focus(wi);
    start_anim(w, ANIM_OPEN);
    add_damage(rail_rect());
    char *argv[3] = { "/bin/sh", "-c", (char *)cmd };
    int pid = proc_spawn("/bin/sh", argv, 3, w->tty, 1);
    if (pid >= 0) {
        w->pid = pid;
        w->tty->owner_pid = pid;
        w->tty->fg_pgid = pid;
    }
}

static void launch_terminal_cmd(const char *cmd)
{
    if (!active || !cmd)
        return;
    if (kcompositor_task && current != kcompositor_task) {
        int next = (launch_qt + 1) % LAUNCH_Q_SIZE;
        if (next != launch_qh) {
            launch_q[launch_qt].is_term = true;
            launch_q[launch_qt].app = APP_TERMINAL;
            launch_q[launch_qt].has_arg = true;
            strlcpy(launch_q[launch_qt].arg, cmd, sizeof launch_q[launch_qt].arg);
            launch_qt = next;
            wakeup_exact(&gui_launch_chan);
        }
        return;
    }
    launch_terminal_cmd_now(cmd);
}

static void launch_selected(void)
{
    if (cmdbar_sel < 0 || cmdbar_sel >= nresults)
        return;
    struct cmdbar_result *r = &results[cmdbar_sel];
    if (r->kind != RES_CALC)
        ui_snd(SND_MENU_SELECT);
    switch (r->kind) {
    case RES_APP:
        set_cmdbar(false);
        gui_launch(r->app);
        break;
    case RES_SETTINGS:
        set_cmdbar(false);
        gui_launch(APP_SETTINGS);
        break;
    case RES_RUN: {
        char cmd[48];
        strlcpy(cmd, cmdbar_query + 1, sizeof cmd);
        const char *c = cmd;
        while (*c == ' ') c++;
        set_cmdbar(false);
        if (*c)
            launch_terminal_cmd(c);
        else
            gui_launch(APP_TERMINAL);
        break;
    }
    case RES_SEARCH: {
        char url[128];
        const char *q = cmdbar_query[0] == '?' ? cmdbar_query + 1 : cmdbar_query;
        while (*q == ' ') q++;
        int ul = ksnprintf(url, sizeof url, "https://html.duckduckgo.com/html/?q=");
        for (; *q && ul < (int)sizeof url - 4; q++) {                  /* percent-encode (UTF-8 bytes too) */
            uint8_t ch = (uint8_t)*q;
            if ((ch >= 'a' && ch <= 'z') || (ch >= 'A' && ch <= 'Z') || (ch >= '0' && ch <= '9') || ch == '-' || ch == '.')
                url[ul++] = (char)ch;
            else
                ul += ksnprintf(url + ul, 4, "%%%02X", ch);
        }
        url[ul] = 0;
        set_cmdbar(false);
        launch_app(APP_FIREFOX, url);       /* WP-227: Firefox is the only browser; it toasts if its files are missing */
        break;
    }
    case RES_CALC:
        /* Enter copies the result -- no clipboard yet; leave the bar open
         * showing the answer (a no-op is safer than a half-built clipboard). */
        break;
    }
}

static void alttab_close(bool commit);
static void kmenu_key(int key);
static void qs_wifi_connect_selected(void);
static struct rect status_sheet_rect(void);
void gui_menu_key(int key)
{
    if (shutdown_dialog_active) {
        if (key == MENU_KEY_ESC || key == 27) {
            shutdown_dialog_active = false;
            add_damage((struct rect){ 0, 0, W, H });
        }
        return;
    }
    if (status_open && qs_wifi_pw_open) {
        if (key == MENU_KEY_ESC || key == 27) {
            qs_wifi_pw_open = false;
            qs_wifi_pw[0] = 0;
            qs_wifi_pw_len = 0;
            add_damage(status_sheet_rect());
        } else if (key == MENU_KEY_ENTER) {
            qs_wifi_connect_selected();
            add_damage(status_sheet_rect());
        }
        return;
    }
    if (alttab_is_open()) {
        switch (key) {
        case MENU_KEY_LEFT: case MENU_KEY_UP:    gui_alttab(-1); break;
        case MENU_KEY_RIGHT: case MENU_KEY_DOWN: gui_alttab(1); break;
        case MENU_KEY_ESC:   alttab_close(false); break;
        case MENU_KEY_ENTER: alttab_close(true); break;
        }
        return;
    }
    if (kmenu_is_open()) {
        kmenu_key(key);
        return;
    }
    if (!cmdbar_open)
        return;
    int old = cmdbar_sel;
    switch (key) {
    case MENU_KEY_ESC:
        set_cmdbar(false);
        return;
    case MENU_KEY_ENTER:
        launch_selected();
        return;
    case MENU_KEY_UP:   if (cmdbar_sel > 0) cmdbar_sel--; break;
    case MENU_KEY_DOWN: if (cmdbar_sel + 1 < nresults) cmdbar_sel++; break;
    default: break;
    }
    if (old != cmdbar_sel)
        add_damage(cmdbar_outer());
}

void gui_menu_char(uint32_t cp)
{
    if (status_open && qs_wifi_pw_open) {
        if (cp == '\b' || cp == 0x7F) {
            if (qs_wifi_pw_len > 0) {
                qs_wifi_pw_len--;
                qs_wifi_pw[qs_wifi_pw_len] = 0;
            }
        } else if (cp >= 32 && cp < 127 && qs_wifi_pw_len < (int)sizeof(qs_wifi_pw) - 1) {
            qs_wifi_pw[qs_wifi_pw_len++] = (char)cp;
            qs_wifi_pw[qs_wifi_pw_len] = 0;
        }
        add_damage(status_sheet_rect());
        return;
    }
    if (kmenu_is_open()) {
        kmenu_char(cp);
        return;
    }
    if (!cmdbar_open)
        return;
    if (cp == '\b' || cp == 0x7F) {
        if (cmdbar_len) {
            cmdbar_len = utf8_prev(cmdbar_query, cmdbar_len);       /* a whole character */
            cmdbar_query[cmdbar_len] = 0;
        }
    } else if (cp >= 32 && cp != 0x7F) {
        char b[4];
        int n = utf8_encode(cp, b);
        if (cmdbar_len + n > (int)sizeof cmdbar_query - 1)
            return;
        memcpy(cmdbar_query + cmdbar_len, b, (size_t)n);
        cmdbar_len += n;
        cmdbar_query[cmdbar_len] = 0;
    } else {
        return;
    }
    cmdbar_refresh();
    add_damage(cmdbar_outer());
}

/* ---- WP-205 R3: shell context menu, Alt+Tab, Super shortcuts, clock widget ---- */

/* A reusable popover menu for shell menus & Linux Mint Cinnamon-style Start Menu.
 * Cinnamon Start Menu: compact panel (330x390px) positioned cleanly next to the rail mark,
 * with Left Action Column (Terminal, Settings, Restart, Shutdown),
 * top Search Field ("Type to search..."), and
 * Application List (Terminal, Text Editor, Calculator, Wireless Display Cast, File Browser, Games). */
#define KMENU_MAX   8
#define KMENU_ROW_H 32
#define KMENU_SEP_H 9
#define KMENU_PAD   6
#define KMENU_ANIM_MS 120

#define CINNAMON_W 330
#define CINNAMON_H 482
#define CINNAMON_ACTION_W 44
#define CINNAMON_SEARCH_H 32
#define CINNAMON_ROW_H 52

struct kmenu_item { const char *label, *shortcut; int icon, id; bool sep; };
enum { KM_WALLPAPER = 1, KM_DISPLAY, KM_TERMINAL, KM_FILES };

struct cinnamon_app_def {
    const char *title;
    const char *desc;
    int icon;
    int app_id;
    const char *cmd;
};

static const struct cinnamon_app_def cinnamon_apps[] = {
    { N_("Firefox"),               N_("Web Browser"),             ICON_BROWSER,  APP_FIREFOX,   NULL },
    { N_("Prism Launcher"),        N_("Minecraft launcher"),                            ICON_TILES2048, APP_MINECRAFT, NULL },
    { N_("Terminal"),              N_("Command Shell"),          ICON_TERMINAL, APP_TERMINAL,  NULL },
    { N_("Text Editor"),           N_("Notes and documents"),     ICON_EDITOR,   APP_NOTES,     NULL },
    { N_("Calculator"),            N_("Basic & scientific math"), ICON_CALC,     APP_CALC,      NULL },
    { N_("Wireless Display Cast"), N_("Screen cast over Wi-Fi"),  ICON_DISPLAY,  -1,            "/bin/cast" },
    { N_("File Browser"),          N_("Manage files & folders"),  ICON_FILES,    APP_FILES,     NULL },
    { N_("Games"),                 N_("Solitaire, Mines & 2048"), ICON_CARDS,    APP_SOLITAIRE, NULL },
};
#define CINNAMON_APP_COUNT ((int)ARRAY_SIZE(cinnamon_apps))

/* the start menu lists the built-in entries first, then the installed Linux programs (.desktop files) */
static int cin_total(void) { return CINNAMON_APP_COUNT + desk_n; }
static struct cinnamon_app_def cin_app(int i)
{
    if (i < CINNAMON_APP_COUNT)
        return cinnamon_apps[i];
    int k = i - CINNAMON_APP_COUNT;
    return (struct cinnamon_app_def){ desk_name[k], "Linux app", ICON_APP, APP_DESK + k, NULL };
}

struct cinnamon_action {
    const char *name;
    int icon;
};
static const struct cinnamon_action cinnamon_actions[4] = {
    { N_("Terminal"),  ICON_TERMINAL },
    { N_("Settings"),  ICON_SETTINGS },
    { N_("Restart"),   ICON_REBOOT },
    { N_("Shut down"), ICON_POWER },
};

enum { KMENU_MODE_CONTEXT, KMENU_MODE_CINNAMON };

static struct {
    bool open;
    int mode;                                 /* KMENU_MODE_CONTEXT or KMENU_MODE_CINNAMON */
    int x, y, w, h;
    int n, sel;
    struct kmenu_item it[KMENU_MAX];          /* Context menu items */
    char query[32];                           /* Cinnamon search query */
    int query_len;
    int filtered[CINNAMON_APP_COUNT + APP_DESK_MAX];   /* Filtered app indices (cin_app numbering) */
    int filtered_n;
    int action_hover;                         /* Hovered left action button index (0..3, or -1) */
    uint64_t t0;
} kmenu;

static bool kmenu_is_open(void) { return kmenu.open; }

static void kmenu_filter(void)
{
    kmenu.filtered_n = 0;
    desk_scan();
    if (kmenu.query_len == 0) {
        for (int i = 0; i < cin_total(); i++)
            kmenu.filtered[kmenu.filtered_n++] = i;
        return;
    }
    for (int i = 0; i < cin_total(); i++) {
        struct cinnamon_app_def ca = cin_app(i);
        const char *t = T(ca.title);
        const char *d = T(ca.desc);
        if (contains_ci(t, kmenu.query) || contains_ci(d, kmenu.query)) {
            kmenu.filtered[kmenu.filtered_n++] = i;
        }
    }
}

static int kmenu_item_h(int i) { return kmenu.it[i].sep ? KMENU_SEP_H : KMENU_ROW_H; }
static struct rect kmenu_rect(void) { return (struct rect){ kmenu.x, kmenu.y, kmenu.w, kmenu.h }; }
static struct rect kmenu_outer(void)
{
    return (struct rect){ kmenu.x - 24, kmenu.y - 20, kmenu.w + 48, kmenu.h + 50 };
}

static struct rect kmenu_action_rect(int i)
{
    int y;
    if (i == 0) y = kmenu.y + 14;                /* Terminal */
    else if (i == 1) y = kmenu.y + 56;           /* Settings */
    else if (i == 2) y = kmenu.y + kmenu.h - 86; /* Restart */
    else y = kmenu.y + kmenu.h - 44;             /* Shutdown */
    return (struct rect){ kmenu.x + 4, y, 36, 36 };
}

static struct rect kmenu_search_rect(void)
{
    return (struct rect){ kmenu.x + 50, kmenu.y + 10, kmenu.w - 58, CINNAMON_SEARCH_H };
}

static struct rect kmenu_row_rect(int k)
{
    if (kmenu.mode == KMENU_MODE_CONTEXT) {
        int y = kmenu.y + KMENU_PAD;
        for (int i = 0; i < k; i++)
            y += kmenu_item_h(i);
        return (struct rect){ kmenu.x + KMENU_PAD, y, kmenu.w - 2 * KMENU_PAD, kmenu_item_h(k) };
    }
    int y0 = kmenu.y + 10 + CINNAMON_SEARCH_H + 8;
    return (struct rect){ kmenu.x + 50, y0 + k * CINNAMON_ROW_H, kmenu.w - 58, CINNAMON_ROW_H - 4 };
}

static void kmenu_close(void)
{
    if (!kmenu.open)
        return;
    kmenu.open = false;
    add_damage(kmenu_outer());
}

static void kmenu_open(int x, int y, const struct kmenu_item *items, int n)
{
    kmenu.mode = KMENU_MODE_CONTEXT;
    n = MIN(n, KMENU_MAX);
    memcpy(kmenu.it, items, (size_t)n * sizeof items[0]);
    kmenu.n = n;
    int w = 0, h = 2 * KMENU_PAD;
    for (int i = 0; i < n; i++) {
        h += kmenu_item_h(i);
        if (!items[i].sep) {
            int lw = text_width(&font_ui, T(items[i].label)) + (items[i].shortcut[0] ? text_width(&font_ui, items[i].shortcut) + 28 : 0);
            w = MAX(w, lw);
        }
    }
    kmenu.w = MAX(220, w + 40 + 18 + 2 * KMENU_PAD);
    kmenu.h = h;
    kmenu.x = clampi(x, rail_w() + 4, W - kmenu.w - 6);
    kmenu.y = (y + h > H - 6) ? MAX(6, y - h) : y;
    kmenu.sel = -1;
    kmenu.action_hover = -1;
    kmenu.t0 = timer_ticks();
    kmenu.open = true;
    ui_snd(SND_MENU_OPEN);
    add_damage(kmenu_outer());
}

static void kmenu_open_cinnamon(void)
{
    kmenu.mode = KMENU_MODE_CINNAMON;
    desk_scan();
    int extra = desk_n < 8 ? desk_n : 8;            /* one more row per installed Linux program, as far as the screen allows */
    while (extra > 0 && CINNAMON_H + extra * CINNAMON_ROW_H > H - 16)
        extra--;
    kmenu.w = CINNAMON_W;
    kmenu.h = CINNAMON_H + extra * CINNAMON_ROW_H;
    kmenu.x = rail_w() + 6;
    kmenu.y = clampi(rail_mark_rect().y, 8, H - kmenu.h - 8);
    kmenu.query[0] = 0;
    kmenu.query_len = 0;
    kmenu.action_hover = -1;
    kmenu_filter();
    kmenu.sel = kmenu.filtered_n > 0 ? 0 : -1;
    kmenu.t0 = timer_ticks();
    kmenu.open = true;
    ui_snd(SND_MENU_OPEN);
    add_damage(kmenu_outer());
}

static void kmenu_toggle(void)
{
    if (kmenu.open)
        kmenu_close();
    else
        kmenu_open_cinnamon();
}

static void kmenu_activate_cinnamon(int sel)
{
    if (sel < 0 || sel >= kmenu.filtered_n)
        return;
    struct cinnamon_app_def appv = cin_app(kmenu.filtered[sel]);
    const struct cinnamon_app_def *app = &appv;
    kmenu_close();
    ui_snd(SND_MENU_SELECT);
    if (app->cmd)
        launch_terminal_cmd(app->cmd);
    else if (app->app_id >= 0)
        gui_launch(app->app_id);
}

static void kmenu_action_activate(int action)
{
    kmenu_close();
    ui_snd(SND_MENU_SELECT);
    switch (action) {
    case 0: gui_launch(APP_TERMINAL); break;
    case 1: gui_launch(APP_SETTINGS); break;
    case 2: power_action(0); break;       /* Restart */
    case 3: power_action(1); break;       /* Shutdown */
    }
}

static void kmenu_activate(int i)
{
    if (i < 0 || i >= kmenu.n || kmenu.it[i].sep)
        return;
    int id = kmenu.it[i].id;
    kmenu_close();
    ui_snd(SND_MENU_SELECT);
    switch (id) {
    case KM_WALLPAPER: launch_app(APP_SETTINGS, "personalisation"); break;
    case KM_DISPLAY:   launch_app(APP_SETTINGS, "display"); break;
    case KM_TERMINAL:  launch_terminal_cmd("cd /home; sh"); break;
    case KM_FILES:     launch_app(APP_FILES, NULL); break;
    }
}

static void kmenu_key(int key)
{
    if (kmenu.mode == KMENU_MODE_CONTEXT) {
        int step = 0;
        switch (key) {
        case MENU_KEY_ESC:  kmenu_close(); return;
        case MENU_KEY_ENTER: kmenu_activate(kmenu.sel); return;
        case MENU_KEY_UP:   step = -1; break;
        case MENU_KEY_DOWN: step = 1; break;
        default: return;
        }
        int i = kmenu.sel;
        for (int tries = 0; tries < kmenu.n; tries++) {
            i = i < 0 ? (step > 0 ? 0 : kmenu.n - 1) : (i + step + kmenu.n) % kmenu.n;
            if (!kmenu.it[i].sep)
                break;
        }
        kmenu.sel = i;
        add_damage(kmenu_outer());
        return;
    }

    switch (key) {
    case MENU_KEY_ESC:
        kmenu_close();
        return;
    case MENU_KEY_ENTER:
        if (kmenu.sel >= 0 && kmenu.sel < kmenu.filtered_n)
            kmenu_activate_cinnamon(kmenu.sel);
        return;
    case MENU_KEY_UP:
        if (kmenu.filtered_n > 0) {
            kmenu.sel = (kmenu.sel <= 0) ? kmenu.filtered_n - 1 : kmenu.sel - 1;
            add_damage(kmenu_outer());
        }
        break;
    case MENU_KEY_DOWN:
        if (kmenu.filtered_n > 0) {
            kmenu.sel = (kmenu.sel + 1 >= kmenu.filtered_n) ? 0 : kmenu.sel + 1;
            add_damage(kmenu_outer());
        }
        break;
    default:
        break;
    }
}

static void kmenu_char(uint32_t cp)
{
    if (!kmenu.open || kmenu.mode != KMENU_MODE_CINNAMON)
        return;
    if (cp == '\b' || cp == 0x7F) {
        if (kmenu.query_len > 0) {
            kmenu.query_len = utf8_prev(kmenu.query, kmenu.query_len);
            kmenu.query[kmenu.query_len] = 0;
            kmenu_filter();
            kmenu.sel = kmenu.filtered_n > 0 ? 0 : -1;
            add_damage(kmenu_outer());
        }
    } else if (cp >= 32 && cp != 0x7F) {
        char b[4];
        int n = utf8_encode(cp, b);
        if (kmenu.query_len + n < (int)sizeof kmenu.query - 1) {
            memcpy(kmenu.query + kmenu.query_len, b, (size_t)n);
            kmenu.query_len += n;
            kmenu.query[kmenu.query_len] = 0;
            kmenu_filter();
            kmenu.sel = kmenu.filtered_n > 0 ? 0 : -1;
            add_damage(kmenu_outer());
        }
    }
}

static void open_desktop_menu(void)
{
    static const struct kmenu_item items[] = {
        { N_("Change wallpaper"), "", ICON_PALETTE, KM_WALLPAPER, false },
        { N_("Display settings"), "", ICON_DISPLAY, KM_DISPLAY, false },
        { "", "", 0, 0, true },
        { N_("Open Terminal here"), "", ICON_TERMINAL, KM_TERMINAL, false },
        { N_("Open Files"), "Win+E", ICON_FILES, KM_FILES, false },
    };
    kmenu_open(mx, my, items, (int)ARRAY_SIZE(items));
}

static void draw_kmenu(struct surface *s)
{
    if (!kmenu.open || rect_empty(rect_intersect(kmenu_outer(), s->clip)))
        return;
    uint64_t t = timer_ticks() - kmenu.t0;
    int p = t >= KMENU_ANIM_MS ? 256 : (int)(t * 256 / KMENU_ANIM_MS);
    int e = 256 - (256 - p) * (256 - p) / 256;
    int dy = (256 - e) * 6 / 256;
    int a = e > 255 ? 255 : e;
    struct rect m = kmenu_rect();
    m.y += dy;

    if (kmenu.mode == KMENU_MODE_CONTEXT) {
        gfx_shadow(s, m.x, m.y + 4, m.w, m.h, 10, THEME_SHADOW_SIZE_POPOVER, a * THEME_SHADOW_ALPHA_POPOVER / 255);
        gfx_rrect(s, m.x, m.y, m.w, m.h, 10, PANEL_BG, a * THEME_SURFACE_OVERLAY_A / 255);
        gfx_rrect_outline(s, m.x, m.y, m.w, m.h, 10, EDGE_PANEL, a);
        for (int i = 0; i < kmenu.n; i++) {
            struct rect r = kmenu_row_rect(i);
            r.y += dy;
            if (kmenu.it[i].sep) {
                gfx_blend(s, r.x + 6, r.y + r.h / 2, r.w - 12, 1, EDGE_PANEL, a);
                continue;
            }
            if (i == kmenu.sel)
                gfx_rrect(s, r.x, r.y, r.w, r.h, 6, RAISED_BG, a);
            gfx_image_tint(s, r.x + 10, r.y + (r.h - 20) / 2, &icons[kmenu.it[i].icon][ICON_32], i == kmenu.sel ? TEXT_HI : TEXT_DIM, a);
            text_draw_a(s, r.x + 40, r.y + (r.h - font_ui.line_h) / 2, &font_ui, T(kmenu.it[i].label), TEXT_HI, a);
            if (kmenu.it[i].shortcut[0]) {
                int sw = text_width(&font_ui, kmenu.it[i].shortcut);
                text_draw_a(s, r.x + r.w - sw - 12, r.y + (r.h - font_ui.line_h) / 2, &font_ui, kmenu.it[i].shortcut, TEXT_FAINT, a);
            }
        }
        return;
    }

    /* Linux Mint Cinnamon-style Start Menu */
    gfx_shadow(s, m.x, m.y + 4, m.w, m.h, 12, THEME_SHADOW_SIZE_POPOVER, a * THEME_SHADOW_ALPHA_POPOVER / 255);
    gfx_rrect(s, m.x, m.y, m.w, m.h, 10, PANEL_BG, a * 250 / 255);
    gfx_rrect_outline(s, m.x, m.y, m.w, m.h, 10, EDGE_PANEL, a);

    /* Left Action Column divider */
    gfx_fill(s, m.x + CINNAMON_ACTION_W, m.y + 8, 1, m.h - 16, EDGE_PANEL);

    /* Left Action Buttons */
    for (int i = 0; i < 4; i++) {
        struct rect ar = kmenu_action_rect(i);
        ar.y += dy;
        bool hv = (kmenu.action_hover == i);
        if (hv)
            gfx_rrect(s, ar.x, ar.y, ar.w, ar.h, 6, RAISED_BG, a);
        uint32_t tint = (i == 3) ? (hv ? 0xF2706B : TEXT_DIM) :
                        (i == 2) ? (hv ? ACCENT : TEXT_DIM) :
                        (hv ? TEXT_HI : TEXT_DIM);
        gfx_image_tint(s, ar.x + (ar.w - 20) / 2, ar.y + (ar.h - 20) / 2,
                       &icons[cinnamon_actions[i].icon][ICON_32], tint, a);
    }

    /* Search Box */
    struct rect sr = kmenu_search_rect();
    sr.y += dy;
    gfx_rrect(s, sr.x, sr.y, sr.w, sr.h, 6, 0x1E222B, a);
    gfx_rrect_outline(s, sr.x, sr.y, sr.w, sr.h, 6, kmenu.query_len > 0 ? ACCENT : EDGE_PANEL, a);
    gfx_image_tint(s, sr.x + 8, sr.y + (sr.h - 16) / 2, &icons[ICON_SEARCH][ICON_16], TEXT_DIM, a);
    if (kmenu.query_len > 0) {
        text_draw_a(s, sr.x + 28, sr.y + (sr.h - font_ui.line_h) / 2, &font_ui, kmenu.query, TEXT_HI, a);
        int cw = text_width(&font_ui, kmenu.query);
        gfx_fill(s, sr.x + 28 + cw + 1, sr.y + 6, 2, sr.h - 12, ACCENT);
    } else {
        text_draw_a(s, sr.x + 28, sr.y + (sr.h - font_ui.line_h) / 2, &font_ui, T("Type to search..."), TEXT_FAINT, a);
    }

    /* Application Rows */
    for (int k = 0; k < kmenu.filtered_n; k++) {
        struct rect r = kmenu_row_rect(k);
        r.y += dy;
        struct cinnamon_app_def appv = cin_app(kmenu.filtered[k]);
        const struct cinnamon_app_def *app = &appv;
        bool is_sel = (k == kmenu.sel);
        if (is_sel) {
            gfx_rrect(s, r.x, r.y, r.w, r.h, 6, RAISED_BG, a);
            gfx_fill(s, r.x + 1, r.y + 6, 3, r.h - 12, ACCENT);
        }
        if (app->app_id >= 0 && app->app_id < APP_ALL && apps[app->app_id].cimg)
            draw_app_glyph(s, app->app_id, r.x + 10, r.y + (r.h - 24) / 2, ICON_40, is_sel ? ACCENT : TEXT_HI, a);
        else
            gfx_image_tint(s, r.x + 10, r.y + (r.h - 24) / 2, &icons[app->icon][ICON_40], is_sel ? ACCENT : TEXT_HI, a);
        text_draw_a(s, r.x + 44, r.y + 6, &font_ui_bold, T(app->title), is_sel ? TEXT_HI : 0xEDEDED, a);
        text_draw_a(s, r.x + 44, r.y + 24, &font_ui, T(app->desc), is_sel ? 0xCBD5E1 : TEXT_DIM, a);
    }
}

/* ---- Alt+Tab: a centred overlay of live window thumbnails + titles ---- */
#define AT_GAP   12
#define AT_PAD   18
#define AT_ANIM_MS 120
static bool alttab_open;
static int alttab_n, alttab_sel, alttab_list[MAXWIN];
static uint64_t alttab_t0;

static bool alttab_is_open(void) { return alttab_open; }
static int alttab_card_w(void)
{
    int avail = W - 80 - 2 * AT_PAD;
    return clampi((avail - (alttab_n - 1) * AT_GAP) / MAX(alttab_n, 1), 120, 216);
}
static struct rect alttab_card(int i)
{
    int cw = alttab_card_w(), th = cw * 5 / 8;
    int pw = alttab_n * cw + (alttab_n - 1) * AT_GAP + 2 * AT_PAD, ph = th + 44 + 2 * AT_PAD;
    return (struct rect){ (W - pw) / 2 + AT_PAD + i * (cw + AT_GAP), (H - ph) / 2 + AT_PAD, cw, th + 44 };
}
/* the panel plus its shadow: animation frames repaint only this, never the whole screen */
static struct rect alttab_outer(void)
{
    struct rect c0 = alttab_card(0), cl = alttab_card(MAX(alttab_n, 1) - 1);
    return (struct rect){ c0.x - AT_PAD - 48, c0.y - AT_PAD - 48, cl.x + cl.w - c0.x + 2 * AT_PAD + 96, c0.h + 2 * AT_PAD + 110 };
}

void gui_alttab(int dir)
{
    if (!active || locked)
        return;
    if (!alttab_open) {
        alttab_n = 0;
        for (int i = nz - 1; i >= 0 && alttab_n < MAXWIN; i--) {
            struct gwin *w = &wins[zorder[i]];
            if (w->used && !w->closing && !w->hidden && w->workspace == current_ws)
                alttab_list[alttab_n++] = zorder[i];
        }
        if (alttab_n == 0)
            return;
        if (cmdbar_open)
            set_cmdbar(false);
        kmenu_close();
        alttab_open = true;
        alttab_t0 = timer_ticks();
        alttab_sel = alttab_n > 1 ? (dir < 0 ? alttab_n - 1 : 1) : 0;
    } else {
        alttab_sel = (alttab_sel + (dir < 0 ? -1 : 1) + alttab_n) % alttab_n;
        add_damage(alttab_outer());
        return;
    }
    add_damage((struct rect){ 0, 0, W, H });
}

static void alttab_close(bool commit)
{
    if (!alttab_open)
        return;
    alttab_open = false;
    add_damage((struct rect){ 0, 0, W, H });
    if (commit && alttab_sel >= 0 && alttab_sel < alttab_n) {
        int wi = alttab_list[alttab_sel];
        if (wins[wi].used && !wins[wi].closing)
            restore(wi);
    }
}

void gui_alt_released(void)
{
    alttab_close(true);
}

/* nearest-ish thumbnail of a window's content surface into box (4 samples per pixel) */
static void thumb_draw(struct surface *s, struct rect box, const struct surface *src)
{
    if (!src->px || src->w <= 0 || src->h <= 0 || box.w <= 0 || box.h <= 0)
        return;
    int dw = box.w, dh = src->h * box.w / src->w;
    if (dh > box.h) {
        dh = box.h;
        dw = src->w * box.h / src->h;
    }
    if (dw <= 0 || dh <= 0)
        return;
    int ox = box.x + (box.w - dw) / 2, oy = box.y + (box.h - dh) / 2;
    struct rect cl = rect_intersect(s->clip, (struct rect){ ox, oy, dw, dh });
    for (int y = cl.y; y < cl.y + cl.h; y++) {
        int sy0 = (y - oy) * src->h / dh, sy1 = (y - oy + 1) * src->h / dh;
        int ya = sy0 + (sy1 - sy0) / 4, yb = sy0 + (sy1 - sy0) * 3 / 4;
        for (int x = cl.x; x < cl.x + cl.w; x++) {
            int sx0 = (x - ox) * src->w / dw, sx1 = (x - ox + 1) * src->w / dw;
            int xa = sx0 + (sx1 - sx0) / 4, xb = sx0 + (sx1 - sx0) * 3 / 4;
            uint32_t p0 = src->px[ya * src->stride + xa], p1 = src->px[ya * src->stride + xb];
            uint32_t p2 = src->px[yb * src->stride + xa], p3 = src->px[yb * src->stride + xb];
            uint32_t r = (((p0 >> 16) & 0xFF) + ((p1 >> 16) & 0xFF) + ((p2 >> 16) & 0xFF) + ((p3 >> 16) & 0xFF)) >> 2;
            uint32_t g = (((p0 >> 8) & 0xFF) + ((p1 >> 8) & 0xFF) + ((p2 >> 8) & 0xFF) + ((p3 >> 8) & 0xFF)) >> 2;
            uint32_t b = ((p0 & 0xFF) + (p1 & 0xFF) + (p2 & 0xFF) + (p3 & 0xFF)) >> 2;
            s->px[y * s->stride + x] = (r << 16) | (g << 8) | b;
        }
    }
    gfx_rrect_outline(s, ox, oy, dw, dh, 3, EDGE_PANEL, 255);
}

static void draw_alttab(struct surface *s)
{
    if (!alttab_open)
        return;
    uint64_t t = timer_ticks() - alttab_t0;
    int p = t >= AT_ANIM_MS ? 256 : (int)(t * 256 / AT_ANIM_MS);
    int e = 256 - (256 - p) * (256 - p) / 256;
    int a = e > 255 ? 255 : e;
    gfx_blend(s, 0, 0, W, H, 0x000000, 90);       /* constant dim: only the panel animates */
    int cw = alttab_card_w(), th = cw * 5 / 8;
    struct rect c0 = alttab_card(0), cl = alttab_card(alttab_n - 1);
    struct rect panel = { c0.x - AT_PAD, c0.y - AT_PAD, cl.x + cl.w - c0.x + 2 * AT_PAD, c0.h + 2 * AT_PAD };
    panel.y += (256 - e) * 8 / 256;
    gfx_shadow(s, panel.x, panel.y + 6, panel.w, panel.h, 16, 36, a * THEME_SHADOW_ALPHA_POPOVER / 255);
    gfx_rrect(s, panel.x, panel.y, panel.w, panel.h, 16, PANEL_BG, a * THEME_SURFACE_OVERLAY_A / 255);
    gfx_rrect_outline(s, panel.x, panel.y, panel.w, panel.h, 16, EDGE_PANEL, a);
    for (int i = 0; i < alttab_n; i++) {
        struct gwin *w = &wins[alttab_list[i]];
        struct rect r = alttab_card(i);
        r.y += (256 - e) * 8 / 256;
        bool sel = i == alttab_sel;
        gfx_rrect(s, r.x, r.y, r.w, r.h, 10, sel ? RAISED_BG : 0xFFFFFF, sel ? a : a * 10 / 255);
        thumb_draw(s, (struct rect){ r.x + 10, r.y + 10, r.w - 20, th - 12 }, &w->content);
        if (sel) {
            gfx_rrect_outline(s, r.x, r.y, r.w, r.h, 10, ACCENT, a);
            gfx_rrect_outline(s, r.x + 1, r.y + 1, r.w - 2, r.h - 2, 9, ACCENT, a);
        }
        int ty = r.y + th + 12;
        if (w->app >= 0 && w->app < APP_ALL && apps[w->app].cimg)
            draw_app_glyph(s, w->app, r.x + 10, ty - 1, ICON_16, ACCENT, a);
        else
            gfx_image_tint(s, r.x + 10, ty - 1, &icons[w->icon][ICON_16], sel ? ACCENT : TEXT_DIM, a);
        text_draw_title_utf8(s, r.x + 32, ty, r.w - 44, &font_ui, w->title, sel ? TEXT_HI : TEXT);
    }
}

/* ---- Super shortcuts: show desktop, snap / maximise ---- */
void gui_show_desktop(void)
{
    if (!active || locked)
        return;
    bool any = false;
    for (int i = 0; i < MAXWIN; i++)
        if (wins[i].used && !wins[i].closing && !wins[i].hidden && !wins[i].minimized && wins[i].workspace == current_ws)
            any = true;
    for (int i = 0; i < MAXWIN; i++) {
        struct gwin *w = &wins[i];
        if (!w->used || w->closing || w->hidden || w->workspace != current_ws)
            continue;
        if (any && !w->minimized) {
            w->dmin = true;
            minimize(i);
        } else if (!any && w->dmin) {
            w->dmin = false;
            restore(i);
        }
    }
}

static void win_unsnap(int wi)
{
    struct gwin *w = &wins[wi];
    w->maximized = false;
    w->snapped = 0;
    set_geometry(wi, w->nx, w->ny, w->nw, w->nh);
}

void gui_snap(int dir)     /* 1 left, 2 right, 3 up (maximise), 4 down (restore / minimise) */
{
    if (!active || locked)
        return;
    int f = focused();
    if (f < 0)
        return;
    struct gwin *w = &wins[f];
    if (!resizable(w)) {
        if (dir == 4)
            minimize(f);
        return;
    }
    bool normal = !w->maximized && !w->snapped;
    if (dir == 4) {
        if (normal)
            minimize(f);
        else
            win_unsnap(f);
    } else if (dir == 3) {
        if (!w->maximized)
            toggle_max(f);
    } else if (dir == w->snapped) {
        win_unsnap(f);
    } else {
        if (normal) {
            w->nx = w->x; w->ny = w->y; w->nw = w->w; w->nh = w->h;
        }
        struct rect r = snap_target(dir);
        w->maximized = false;
        w->snapped = dir;
        set_geometry(f, r.x, r.y, r.w, r.h);
    }
    add_damage((struct rect){ 0, 0, W, H });
}

/* ---- the desktop clock widget (Personalisation toggle) ---- */
static bool show_clock = true;
/* WP-273: LumOS Studio sizes are for 1080 px tall screens; smaller screens scale them (never below
 * the readable minimums, which the font picks below respect). */
#define SC(v) ((v) * H / 1080)
static const struct font *desk_clock_font(void) { return H >= 900 ? &font_big102 : &font_clock; }
static struct rect clock_rect(void)
{
    const struct font *cf = desk_clock_font();
    return (struct rect){ W - 480, 0, 480, SC(26) + cf->line_h + font_date20.line_h + 14 };
}
static int weekday_of(int y, int m, int d)     /* 0 = Sunday */
{
    static const int t[] = { 0, 3, 2, 5, 0, 3, 5, 1, 4, 6, 2, 4 };
    if (m < 3)
        y--;
    return (y + y / 4 - y / 100 + y / 400 + t[(m - 1) % 12] + d) % 7;
}
static void draw_clock_widget(struct surface *s)
{
    if (!show_clock || rect_empty(rect_intersect(clock_rect(), s->clip)))
        return;
    static const char *const wd[7] = { N_("Sunday"), N_("Monday"), N_("Tuesday"), N_("Wednesday"), N_("Thursday"), N_("Friday"), N_("Saturday") };
    static const char *const mo[12] = { N_("January"), N_("February"), N_("March"), N_("April"), N_("May"), N_("June"), N_("July"),
                                        N_("August"), N_("September"), N_("October"), N_("November"), N_("December") };
    struct rtc_time tm;
    rtc_to_time(rtc_local_now(), &tm);
    char hm[8], date[48];
    ksnprintf(hm, sizeof hm, "%02u:%02u", tm.hour, tm.minute);
    int mi = tm.month >= 1 && tm.month <= 12 ? (int)tm.month - 1 : 0;
    ksnprintf(date, sizeof date, "%s, %u %s", T(wd[weekday_of((int)tm.year, mi + 1, (int)tm.day)]), tm.day, T(mo[mi]));
    const struct font *cf = desk_clock_font();
    int right = W - MAX(28, SC(48));
    int top = SC(26);
    int tw = text_width(cf, hm);
    text_draw_a(s, right - tw + 2, top + 2, cf, hm, 0x000000, 110);
    text_draw_a(s, right - tw, top, cf, hm, TEXT_HI, 235);
    int dw = text_width(&font_date20, date);
    int dy = top + cf->line_h - SC(5);                 /* Studio: clock 26, date 144 at 1080 */
    text_draw_a(s, right - dw + 1, dy + 1, &font_date20, date, 0x000000, 140);
    text_draw(s, right - dw, dy, &font_date20, date, TEXT_DIM);
}

/* ---- drawing ---- */

/* docs/design/rail.md #6/#8: the wallpaper presets live in shared/wallpaper.c
 * so Settings renders the same thumbnails. */
static void build_wallpaper(void)
{
    wallpaper_render(wallpaper, W, H, wallpaper_preset);
}

/* WP-273: the lock-screen logo is the unlock button: ring diameter 308 px at 1080 (28.5% of the
 * height), exactly centred. gfx_lumos_logo's maroon ring is 0.911 of its size argument wide. */
static int lock_logo_d(void) { return H * 308 / 1080; }
static int lock_logo_size(void) { return lock_logo_d() * 1000 / 911; }
static bool lock_logo_hit(int x, int y)
{
    int r = lock_logo_d() / 2, dx = x - W / 2, dy = y - H / 2;
    return dx * dx + dy * dy <= r * r;
}
static void draw_icons(struct surface *s);
static void draw_rail(struct surface *s);
static bool boot_hide_logo;                   /* the boot sequence still owns the rail logo */

/* Lock screen (WP-273, LumOS Studio): the wallpaper dimmed, the logo core (no dots, no name)
 * exactly centred as the unlock button, the date bottom left and the clock bottom right on one
 * baseline. Any key / a click on the logo fades the desktop in (see gui_mouse / gui_app_key). */
static void draw_lock_screen(struct surface *s, bool with_logo)
{
    for (int y = 0; y < H; y++)
        memcpy(&s->px[(size_t)y * s->stride], &wallpaper[(size_t)y * W], (size_t)W * 4);
    gfx_rrect(s, 0, 0, W, H, 0, THEME_BG_BASE, 130);

    struct rtc_time tm;
    rtc_to_time(rtc_local_now(), &tm);
    static const char *const wd[7] = { N_("Sunday"), N_("Monday"), N_("Tuesday"), N_("Wednesday"), N_("Thursday"), N_("Friday"), N_("Saturday") };
    static const char *const mo[12] = { N_("January"), N_("February"), N_("March"), N_("April"), N_("May"), N_("June"), N_("July"),
                                        N_("August"), N_("September"), N_("October"), N_("November"), N_("December") };
    char hm[8], date[48];
    ksnprintf(hm, sizeof hm, "%02u:%02u", tm.hour, tm.minute);
    int mi = tm.month >= 1 && tm.month <= 12 ? (int)tm.month - 1 : 0;
    ksnprintf(date, sizeof date, "%s, %u %s", T(wd[weekday_of((int)tm.year, mi + 1, (int)tm.day)]), tm.day, T(mo[mi]));

    const struct font *cf = H >= 900 ? &font_big75 : &font_big54;
    const struct font *df = H >= 900 ? &font_date30 : &font_date22;
    int mx_ = MAX(24, SC(40)), mb = MAX(22, SC(36));
    int base = H - mb - cf->descent;                          /* shared baseline */
    text_draw(s, W - mx_ - text_width(cf, hm), base - cf->ascent, cf, hm, TEXT_HI);
    text_draw(s, mx_, base - df->ascent, df, date, TEXT_DIM);

    /* the LumOS icon (maroon ring + white centre, WP-232), the unlock button; the boot sequence
     * leaves it out of its own lock-screen backdrop */
    if (with_logo) {
        int sz8 = lock_logo_size() * 8;
        if (lock_logo_hit(mx, my)) {                          /* hover: the ring brightens */
            gfx_disc8(s, W * 4, H * 4, (int)((int64_t)38 * sz8 * LOGO_ICON_Q8 / (200 * 256)), 0xA23244, 255);
            gfx_disc8(s, W * 4, H * 4, (int)((int64_t)29 * sz8 * LOGO_ICON_Q8 / (200 * 256)), 0xFFFFFF, 255);
        } else {
            gfx_lumos_logo(s, W * 4, H * 4, sz8, LOGO_ICON_Q8, NULL, 0, 255);
        }
        const struct image *c = &cursors[lock_logo_hit(mx, my) ? CURSOR_HAND : CURSOR_ARROW];
        gfx_image(s, mx - c->hx, my - c->hy, c, 255);
    }
}

/* ---- WP-232: the LumOS boot sequence ----
 * Reproduces docs/design/lumos-boot-prototype.html (owner-approved). Times in ms from t0, the
 * start of chime note 0 (the prototype's setTimeout timeline is offset 350 ms from its audio t0,
 * so these are relative to the audio and the offset cancels):
 *   0 / 451 / 902 / 1353  notes C5 E5 G5 C6; dots k, k+4, k+8 pop in (scale 0 -> 1, 400 ms,
 *                         cubic-bezier(.3,1.7,.5,1))
 *   2553 (1353+1200)      all dots fade out over 700 ms (ease)
 *   3153 (1353+1800)      fly: the "desktop" (lock screen) fades in 900 ms (ease); the logo moves in
 *                         a straight line to its slot and shrinks over 900 ms,
 *                         cubic-bezier(.6,0,.2,1), core scale 1 -> 2.4; boot_whoosh.wav starts;
 *                         red trail + wind streaks for 1150 ms (breeze 0.39)
 * boot_chime.wav starts at t0, boot_whoosh.wav at the fly step (scripts/bootsound/render.py).
 * Pure black background, full logo core (maroon + white) centred, box = 160/300 of the screen height. */
/* Restored audio-synced boot animation */
#define BOOT_NOTE_MS   451
#define BOOT_POP_MS    400
#define BOOT_FADE_AT   (3 * BOOT_NOTE_MS + 1200)
#define BOOT_FADE_MS   700
#define BOOT_FLY_AT    (3 * BOOT_NOTE_MS + 1800)
#define BOOT_FLY_MS    900
#define BOOT_BREEZE_MS 1150
#define BOOT_END       (BOOT_FLY_AT + BOOT_BREEZE_MS)
#define BOOT_AUDIO_WAIT_MS 1500
#define BOOT_NPART     10                     /* round(26 * 0.39) */
#define Q16 65536

static struct {
    int state;                                /* 0 off, 1 waiting for audio, 2 running */
    bool painted;                             /* gui_bootscreen drew the black + core frame */
    bool whoosh, desk_ready, aclk;            /* aclk: the timeline follows the audio clock (WP-238) */
    uint64_t a0;                              /* audio clock value of the chime's first sample */
    uint64_t wait_t0, t0, last;
    struct surface bg;                        /* the lock screen (without its logo), faded in at the fly */
    int pdx[BOOT_NPART], pdy[BOOT_NPART], pvx[BOOT_NPART], pvy[BOOT_NPART];   /* stage px, Q8 */
} boot;

/* CSS cubic-bezier(x1,y1,x2,y2) timing function, Q16 in and out (y may overshoot): solve x(t) = x, return y(t). */
static int32_t bez_q16(int32_t x1, int32_t y1, int32_t x2, int32_t y2, int32_t x)
{
    if (x <= 0)
        return 0;
    if (x >= Q16)
        return Q16;
    int64_t lo = 0, hi = Q16, t = Q16 / 2;
    for (int i = 0; i < 20; i++) {
        t = (lo + hi) / 2;
        int64_t u = Q16 - t, a = u * u >> 16, b = a * t >> 16, c = t * t >> 16, d = u * c >> 16, e = c * t >> 16;
        int64_t bx = ((3 * b * x1 + 3 * d * x2) >> 16) + e;
        if (bx < x)
            lo = t;
        else
            hi = t;
    }
    int64_t u = Q16 - t, a = u * u >> 16, b = a * t >> 16, c = t * t >> 16, d = u * c >> 16, e = c * t >> 16;
    return (int32_t)(((3 * b * y1 + 3 * d * y2) >> 16) + e);
}

static int32_t ease_q16(int32_t x) { return bez_q16(16384, 6554, 16384, Q16, x); }          /* CSS ease */
static int32_t pop_q16(int32_t x) { return bez_q16(19661, 111411, 32768, Q16, x); }         /* (.3,1.7,.5,1) */
static int32_t fly_q16(int32_t x) { return bez_q16(39322, 0, 13107, Q16, x); }              /* (.6,0,.2,1) */
static int32_t frac_q16(int64_t ms, int64_t dur) { return ms <= 0 ? 0 : ms >= dur ? Q16 : (int32_t)(ms * Q16 / dur); }


static void lock_bg_fade(struct surface *d, int a256)
{
    for (int y = 0; y < H; y++) {
        uint32_t *dst = &d->px[(size_t)y * d->stride], *src = &boot.bg.px[(size_t)y * boot.bg.stride];
        if (a256 >= 256) {
            memcpy(dst, src, (size_t)W * 4);
            continue;
        }
        for (int x = 0; x < W; x++) {
            uint32_t c = src[x];
            dst[x] = (((c & 0xFF00FF) * (uint32_t)a256 >> 8) & 0xFF00FF) | (((c & 0x00FF00) * (uint32_t)a256 >> 8) & 0x00FF00);
        }
    }
}

static void boot_draw(int e)
{
    struct surface *s = back;
    s->clip = (struct rect){ 0, 0, W, H };
    int64_t b0 = (int64_t)H * 160 / 300 * 8, b1 = RAIL_MARK * 8;       /* end: the static rail icon */
    struct rect mr = rail_mark_rect();
    int64_t c0x = (int64_t)W * 4, c0y = (int64_t)H * 4;
    int64_t c1x = (int64_t)(mr.x + mr.w / 2) * 8, c1y = (int64_t)(mr.y + mr.h / 2) * 8;
    int fe = e - BOOT_FLY_AT;
    int dots[12];
    for (int i = 0; i < 12; i++)
        dots[i] = (int)((int64_t)pop_q16(frac_q16(e - (i % 4) * BOOT_NOTE_MS, BOOT_POP_MS)) * 256 >> 16);
    int dot_alpha = 255 - (int)((int64_t)ease_q16(frac_q16(e - BOOT_FADE_AT, BOOT_FADE_MS)) * 255 >> 16);
    if (dot_alpha < 0)
        dot_alpha = 0;
    if (fe < 0) {                                           /* chime phase: black + logo only */
        int half = (int)(b0 / 16) + 4;
        struct rect r = rect_intersect((struct rect){ W / 2 - half, H / 2 - half, 2 * half, 2 * half }, s->clip);
        gfx_fill(s, r.x, r.y, r.w, r.h, 0x000000);
        s->clip = r;
        gfx_lumos_logo(s, (int)c0x, (int)c0y, (int)b0, 256, dots, dot_alpha, 255);
        s->clip = (struct rect){ 0, 0, W, H };
        fb_blit(r);
        return;
    }
    /* fly phase */
    int p = fly_q16(frac_q16(fe, BOOT_FLY_MS));
    int a256 = (int)((int64_t)ease_q16(frac_q16(fe, BOOT_FLY_MS)) * 256 >> 16);
    if (boot.bg.px)
        lock_bg_fade(s, a256);
    else
        gfx_fill(s, 0, 0, W, H, 0x000000);
    /* breeze: frames of the prototype's 60 Hz rAF loop, evaluated analytically */
    if (fe < BOOT_BREEZE_MS) {
        int f = fe * 60 / 1000;
        int64_t kq = (int64_t)H * 256 / 300;                /* stage px -> screen px, Q8 */
        int64_t l = Q16;
        for (int j = 0; j <= f; j++)
            l = l * 62587 >> 16;                            /* 0.955 per frame */
        int alpha = (int)(l * 34808 / 1000 / Q16);          /* 255 * .35 * .39 * life */
        int lw8 = (int)(kq * 8 >> 8);
        for (int i = 0; i < BOOT_NPART; i++) {
            int64_t x = boot.pdx[i] + (int64_t)boot.pvx[i] * (f + 1), y = boot.pdy[i] + (int64_t)boot.pvy[i] * (f + 1);
            int64_t xe = x - (int64_t)boot.pvx[i] * 6, ye = y - (int64_t)boot.pvy[i] * 6;
            gfx_capsule8(s, (int)(c0x + (x * kq >> 13)), (int)(c0y + (y * kq >> 13)),
                         (int)(c0x + (xe * kq >> 13)), (int)(c0y + (ye * kq >> 13)), lw8 < 8 ? 8 : lw8, 0xFFEBE1, alpha);
        }
        int j0 = f > 11 ? f - 11 : 0, n = f - j0 + 1;
        int64_t tx[12], ty[12], tr[12];
        for (int j = j0; j <= f; j++) {
            int pj = fly_q16(frac_q16((int64_t)j * 1000 / 60, BOOT_FLY_MS));
            int64_t sz = b0 + ((b1 - b0) * pj >> 16);
            int cq = 256 + (int)((int64_t)(LOGO_ICON_Q8 - 256) * pj >> 16);
            tx[j - j0] = c0x + ((c1x - c0x) * pj >> 16);
            ty[j - j0] = c0y + ((c1y - c0y) * pj >> 16);
            tr[j - j0] = 38 * sz * cq / (200 * 256);        /* maroon radius, 1/8 px */
        }
        for (int i = 1; i < n; i++) {
            int w8 = (int)(tr[i - 1] * 3 / 2 * i / n);
            int al = (int)(24862 * i / n / 1000);
            gfx_capsule8(s, (int)tx[i - 1], (int)ty[i - 1], (int)tx[i], (int)ty[i], w8 < 8 ? 8 : w8, 0xA81010, al);
        }
    }
    int64_t sz = b0 + ((b1 - b0) * p >> 16);
    int cq = 256 + (int)((int64_t)(LOGO_ICON_Q8 - 256) * p >> 16);
    gfx_lumos_logo(s, (int)(c0x + ((c1x - c0x) * p >> 16)), (int)(c0y + ((c1y - c0y) * p >> 16)), (int)sz, cq, dots, dot_alpha, 255);
    fb_blit((struct rect){ 0, 0, W, H });
}

static void boot_start(uint64_t now)
{
    boot.state = 2;
    serial_write("BOOTSEQ start\n", 14);
    boot.t0 = now;
    boot.last = 0;
    boot.whoosh = false;
    uint32_t seed = 0x4C554D4F;                               /* breeze particles: fixed seed */
#define RND() (seed = seed * 1664525u + 1013904223u, (int)(seed >> 16) & 0xFFFF)
    for (int i = 0; i < BOOT_NPART; i++) {
        boot.pdx[i] = (RND() - 32768) * 90 / 256;             /* (r - .5) * 90 stage px, Q8 */
        boot.pdy[i] = (RND() - 32768) * 90 / 256;
        boot.pvx[i] = -(384 + RND() * 768 / 65536);           /* -(1.5 + r*3) stage px per frame, Q8 */
        boot.pvy[i] = -(205 + RND() * 410 / 65536);           /* -(.8 + r*1.6) */
    }
#undef RND
    uint32_t *px = kmalloc((size_t)W * H * 4);
    if (px) {
        boot.bg = (struct surface){ px, W, H, W, { 0, 0, W, H } };
        memcpy(boot.bg.px, wallpaper, (size_t)W * H * 4);       /* the desktop: wallpaper, icons, clock, rail */
        boot_hide_logo = true;
        draw_icons(&boot.bg);
        draw_clock_widget(&boot.bg);
        draw_rail(&boot.bg);
        boot_hide_logo = false;
    } else {
        boot.bg.px = NULL;
    }
    boot.desk_ready = true;
    audio_sound(SND_BOOT_CHIME);
    uint32_t lat = audio_sound_start_delay_ms();              /* WP-238: the clock starts when the first sample is audible */
    boot.t0 = now + lat;
    boot.aclk = audio_next_start_ms(&boot.a0);
    kprintf("boot chime: audio ready after %lu ms, latency %u ms, t0 at %lu ms\n",(unsigned long)(now - boot.wait_t0), lat, (unsigned long)boot.t0);
}

/* Called from gui_tick every millisecond while the boot sequence is active. */
static void boot_step(uint64_t now)
{
    if (boot.state == 1) {
        if (!audio_boot_ready() && now - boot.wait_t0 < BOOT_AUDIO_WAIT_MS)
            return;
        boot_start(now);
    }
    int e = (int)(now - boot.t0);                             /* negative until the chime's first sample is audible */
    if (boot.aclk) {                                          /* WP-238: the animation follows the samples actually played */
        uint64_t c;
        if (audio_clock_ms(&c) && e <= (int)((int64_t)c - (int64_t)boot.a0) + 4000)
            e = (int)((int64_t)c - (int64_t)boot.a0);
        else
            boot.aclk = false;                                /* the audio stalled: back to the timer for good */
    }
    if (!boot.desk_ready && e > BOOT_FADE_AT) {               /* desktop late: keep the full ring of dots */
        boot.t0 = now - BOOT_FADE_AT;
        e = BOOT_FADE_AT;
    }
    if (e + (int)audio_sound_start_delay_ms() >= BOOT_FLY_AT && !boot.whoosh) {
        boot.whoosh = true;                                   /* queued one latency early: audible exactly at BOOT_FLY_AT */
        audio_sound(SND_BOOT_WHOOSH);
        uint64_t ws;
        if (boot.aclk && audio_next_start_ms(&ws))
            kprintf("boot whoosh: first sample at audio clock %lu ms, chime at %lu ms, gap %ld ms\n", (unsigned long)ws, (unsigned long)boot.a0, (long)((int64_t)ws - (int64_t)boot.a0));
    }
    if (boot.last && now - boot.last < FRAME_MS)
        return;
    boot.last = now;
    if (e < 0)
        e = 0;
    if (e >= BOOT_END) {
        boot.state = 0;
        audio_warm_release();
        kfree(boot.bg.px);
        boot.bg.px = NULL;
        add_damage((struct rect){ 0, 0, W, H });              /* the real lock screen takes over: same pixels */
        return;
    }
    boot_draw(e);
    char tr[24];                                              /* serial trace for scripts/qemu_drive.py bootshots */
    serial_write(tr, (size_t)ksnprintf(tr, sizeof tr, "BOOTSEQ e=%d\n", e));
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
        draw_app_glyph(s, i, r.x + (r.w - 28) / 2, r.y + 6, ICON_48, 0xFFFFFF, 255);
        draw_icon_label(s, r, r.y + 56, T(apps[i].name));
    }
}

/* Windows 11-style caption buttons: 46x36 hit areas, 10px glyphs drawn with
 * 1px lines. Hover: white @8% for minimise/maximise; close hovers solid red
 * with a white glyph. */
/* The three idle dots (docs/design/rail.md #4) become glyph buttons only
 * while the pointer is over the top region; close hover uses danger. */
static void title_button(struct surface *s, struct rect r, int part, bool hotb, bool fcs, bool maxed, bool topregion_hot)
{
    if (!topregion_hot) {
        gfx_circle_aa(s, r.x + r.w / 2, r.y + r.h / 2, WIN_DOT / 2, TEXT_FAINT, 255);
        return;
    }
    uint32_t glyph = fcs ? TEXT_HI : TEXT_DIM;
    if (part == P_CLOSE) {
        gfx_rrect(s, r.x, r.y, r.w, r.h, CTRL_RADIUS, hotb ? CLOSE_HOT : RAISED_BG, hotb ? 255 : 160);
        glyph = hotb ? 0xFFFFFF : glyph;
    } else if (hotb) {
        gfx_rrect(s, r.x, r.y, r.w, r.h, CTRL_RADIUS, RAISED_BG, 220);
    }
    int cx = r.x + r.w / 2, cy = r.y + r.h / 2;
    if (part == P_CLOSE) {
        gfx_line_aa(s, cx - 4, cy - 4, cx + 4, cy + 4, glyph, 255);
        gfx_line_aa(s, cx + 4, cy - 4, cx - 4, cy + 4, glyph, 255);
    } else if (part == P_MAX) {
        if (maxed) {
            gfx_rrect_outline(s, cx - 3, cy - 5, 8, 8, 1, glyph, 255);
            gfx_rrect_outline(s, cx - 5, cy - 3, 8, 8, 1, glyph, 255);
        } else {
            gfx_rrect_outline(s, cx - 5, cy - 5, 10, 10, 2, glyph, 255);
        }
    } else {
        gfx_fill(s, cx - 5, cy, 10, 1, glyph);
    }
}

/* Draws window wi with its top-left corner at (ox, oy). shadow_alpha <= 0
 * disables the shadow (used when drawing into the offscreen anim layer,
 * whose own shadow is cast separately so it can fade with the window).
 * docs/design/rail.md #4: a frameless card, one surface for body + top
 * region, a 3px app-accent top edge, caps title, dots-become-buttons. */
static void draw_window_at(struct surface *s, int wi, int ox, int oy, bool fcs, int shadow_alpha)
{
    struct gwin *w = &wins[wi];
    int r = w->maximized ? 0 : RADIUS;
    if (w->borderless) {                 /* the client draws its own bar: just the rounded surface */
        if (shadow_alpha > 0 && !w->maximized) {
            int size = fcs ? THEME_SHADOW_SIZE_FOCUS : THEME_SHADOW_SIZE_BLUR;
            gfx_shadow(s, ox, oy + THEME_SHADOW_YOFF, w->w, w->h, r, size, shadow_alpha);
        }
        if (w->kind == WIN_APP && !w->presented)
            gfx_rrect_ex(s, ox, oy, w->w, w->h, r, TITLE_FOCUS, TITLE_FOCUS, 255, CORNER_ALL);
        else
            gfx_copy_rounded(s, ox, oy, &w->content, r, CORNER_ALL);
        gfx_rrect_outline(s, ox, oy, w->w, w->h, r, EDGE_PANEL, 255);
        return;
    }
    if (shadow_alpha > 0 && !w->maximized) {
        int size = fcs ? THEME_SHADOW_SIZE_FOCUS : THEME_SHADOW_SIZE_BLUR;
        gfx_shadow(s, ox, oy + THEME_SHADOW_YOFF, w->w, w->h, r, size, shadow_alpha);
    }
    /* one surface for the whole card (top region + body): same colour */
    gfx_rrect_ex(s, ox, oy, w->w, w->h, r, TITLE_FOCUS, TITLE_FOCUS, 255, CORNER_ALL);
    /* the 3px app-accent top edge, inside the rounded corners: clip to the
     * strip's own band so the rounded-rect's corner curvature stays correct
     * without also touching the body colour beneath it. */
    uint32_t accent = apps[w->app >= 0 && w->app < APP_ALL ? w->app : APP_TERMINAL].accent;
    struct rect saved_clip = s->clip;
    s->clip = rect_intersect(saved_clip, (struct rect){ ox, oy, w->w, WIN_ACCENT_EDGE });
    gfx_rrect_ex(s, ox, oy, w->w, WIN_ACCENT_EDGE + r, r, accent, accent, fcs ? 255 : 140, CORNER_TL | CORNER_TR);
    s->clip = saved_clip;
    text_draw_title_utf8(s, ox + 16, oy + (TITLE_H - font_caps.line_h) / 2, w->w - 32 - 3 * (WIN_BTN + 4),
                  &font_caps, w->title, fcs ? TEXT_HI : TEXT_DIM);
    bool top_hot = hot.kind == T_WIN && hot.index == wi &&
                   (hot.part == P_TITLE || hot.part == P_CLOSE || hot.part == P_MAX || hot.part == P_MIN);
    static const int parts[3] = { P_CLOSE, P_MAX, P_MIN };
    for (int k = 0; k < 3; k++) {
        struct rect br = button_rect(w, k);
        br.x = ox + (br.x - w->x);
        br.y = oy + (br.y - w->y);
        bool hb = hot.kind == T_WIN && hot.index == wi && hot.part == parts[k];
        title_button(s, br, parts[k], hb, fcs, w->maximized, top_hot);
    }
    /* B1 fix: a WIN_APP window that has never presented a frame (just
     * opened, or mid-resize waiting on its owner) must show a solid surface
     * colour instead of whatever the compositor last blitted underneath --
     * copying its (possibly stale/garbage) content buffer let the desktop
     * show through. Once gui_app_present() runs at least once, draw the
     * real content as before. */
    if (w->kind == WIN_APP && !w->presented)
        gfx_rrect_ex(s, ox, oy + TITLE_H, w->w, w->h - TITLE_H, r, TITLE_FOCUS, TITLE_FOCUS, 255,
                     CORNER_BL | CORNER_BR);
    else
        gfx_copy_rounded(s, ox, oy + TITLE_H, &w->content, r, CORNER_BL | CORNER_BR);
    gfx_rrect_outline(s, ox, oy, w->w, w->h, r, EDGE_PANEL, 255);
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

/* Renders workspace `ws`'s full desktop content (wallpaper + icons +
 * windows) into an off-screen snapshot so gui_switch_workspace can capture
 * the outgoing and incoming workspaces once and compose() can slide the two
 * snapshots past each other (docs/design/rail.md #4: 220ms horizontal
 * slide). The rail, cursor, command bar and status sheet are drawn on top
 * separately and never slide. */
static void render_desktop_ws(struct surface *s, int ws)
{
    s->clip = (struct rect){ 0, 0, W, H };
    for (int y = 0; y < H; y++)
        memcpy(&s->px[(size_t)y * s->stride], &wallpaper[(size_t)y * W], (size_t)W * 4);
    draw_icons(s);
    draw_clock_widget(s);
    int f = focused();
    for (int i = 0; i < nz; i++) {
        int wi = zorder[i];
        struct gwin *w = &wins[wi];
        if (!w->used || w->hidden || (w->minimized && w->anim != ANIM_MIN) || w->workspace != ws)
            continue;
        if (w->anim)
            draw_animated(s, wi, wi == f);
        else
            draw_window_at(s, wi, w->x, w->y, wi == f,
                           wi == f ? THEME_SHADOW_ALPHA_FOCUS : THEME_SHADOW_ALPHA_BLUR);
    }
}

static void ensure_ws_snap(void)
{
    if (ws_snap[0].px)
        return;
    for (int i = 0; i < 2; i++) {
        ws_snap[i].px = kmalloc((size_t)W * H * 4);
        ws_snap[i].w = W;
        ws_snap[i].h = H;
        ws_snap[i].stride = W;
        ws_snap[i].clip = (struct rect){ 0, 0, W, H };
    }
}

/* A small rounded label chip to the RIGHT of the rail, on hover
 * (docs/design/rail.md #2: "a label chip to the right of the rail after
 * 400ms"). */
static void draw_rail_label(struct surface *s, int cy, const char *label)
{
    int tw = text_width(&font_ui_bold, label);
    struct rect r = { rail_w() + 8, cy - 13, tw + 20, 26 };
    gfx_shadow(s, r.x, r.y + 2, r.w, r.h, ROW_RADIUS, 8, 90);
    gfx_rrect(s, r.x, r.y, r.w, r.h, ROW_RADIUS, PANEL_BG, 245);
    gfx_rrect_outline(s, r.x, r.y, r.w, r.h, ROW_RADIUS, EDGE_PANEL, 255);
    text_draw(s, r.x + 10, r.y + (r.h - font_ui_bold.line_h) / 2, &font_ui_bold, label, TEXT_HI);
}

/* The rail (docs/design/rail.md #2): left edge, full height, replaces the
 * dock, the tray pill and the Quick Settings entry point. */
static void draw_rail(struct surface *s)
{
    struct rect rr = rail_rect();
    if (rect_empty(rect_intersect(rr, s->clip)))
        return;
    gfx_fill(s, rr.x, rr.y, rr.w, rr.h, RAIL_BG);
    gfx_fill(s, rr.w - 1, 0, 1, H, EDGE_PANEL);

    struct rect mr = rail_mark_rect();
    bool mark_hv = hot.kind == T_RAIL_MARK;
    if (mark_hv || (kmenu.open && kmenu.mode == KMENU_MODE_CINNAMON))
        gfx_rrect(s, mr.x, mr.y, mr.w, mr.h, RAIL_ICON_R, RAISED_BG, (kmenu.open && kmenu.mode == KMENU_MODE_CINNAMON) ? 220 : 140);
    if (!boot_hide_logo)
        gfx_lumos_logo(s, (mr.x + mr.w / 2) * 8, (mr.y + mr.h / 2) * 8, RAIL_MARK * 8, LOGO_ICON_Q8, NULL, 0, 255);

    int list[APP_ALL];
    int n = rail_apps(list);
    int f = focused();
    for (int k = 0; k < n; k++) {
        int app = list[k];
        struct rect r = rail_item_rect(k);
        int wl[MAXWIN];
        int nw = app_windows(app, wl);
        bool running = nw > 0;
        bool win_focused = false;
        for (int i = 0; i < nw; i++)
            if (wl[i] == f) { win_focused = true; break; }
        bool hv = hot.kind == T_RAIL_APP && hot.index == k;
        if (hv || win_focused)
            gfx_rrect(s, r.x, r.y, r.w, r.h, RAIL_ICON_R, RAISED_BG, win_focused ? 220 : 140);
        uint32_t tint = win_focused ? apps[app].accent : (hv ? TEXT_HI : TEXT_DIM);
        draw_app_glyph(s, app, r.x + (r.w - 24) / 2, r.y + (r.h - 24) / 2, ICON_40, tint, 255);
        if (running)
            gfx_fill(s, 0, r.y + (r.h - RAIL_RUN_H) / 2, RAIL_RUN_W, RAIL_RUN_H, ACCENT);
        if (hv && timer_ticks() - rail_hover_t0 >= HOVER_LABEL_MS)
            draw_rail_label(s, r.y + r.h / 2, T(apps[app].name));
    }

    for (int i = 0; i < NWORKSPACES; i++) {
        struct rect wr = rail_ws_bar_rect(i);
        bool occupied = false;
        for (int wi = 0; wi < MAXWIN; wi++)
            if (wins[wi].used && !wins[wi].closing && wins[wi].workspace == i)
                occupied = true;
        uint32_t c = i == current_ws ? ACCENT : (occupied ? TEXT_DIM : TEXT_FAINT);
        gfx_fill(s, wr.x, wr.y, wr.w, wr.h, c);
    }

    struct rect sr = rail_status_rect();
    if (hot.kind == T_RAIL_STATUS || status_open)
        gfx_fill(s, sr.x, sr.y, sr.w, 2, EDGE_PANEL);

    int rw = rail_w();
    bool hv = hot.kind == T_RAIL_STATUS;
    uint32_t icon_col = hv ? TEXT_HI : TEXT_DIM;

    struct battery_info bat;
    power_battery_info(&bat);

    /* 1. Silent responsive Wi-Fi status icon */
    struct wifi_status wst;
    memset(&wst, 0, sizeof wst);
    wifi_ctl(WIFI_STATUS, &wst, 1);
    int wifi_icon = ICON_WIFI0;
    uint32_t wifi_col = icon_col;
    if (wst.state == WIFI_S_CONNECTED) {
        if (wst.rssi >= 28)
            wifi_icon = ICON_WIFI3;
        else if (wst.rssi >= 18)
            wifi_icon = ICON_WIFI2;
        else if (wst.rssi >= 8)
            wifi_icon = ICON_WIFI1;
        else
            wifi_icon = ICON_WIFI0;
        wifi_col = hv ? TEXT_HI : TEXT;
    } else if (wst.state == WIFI_S_CONNECTING || wst.state == WIFI_S_SCANNING) {
        wifi_icon = ICON_WIFI0 + (int)((timer_ticks() / 300) % 4);
        wifi_col = ACCENT;
    } else if (wst.state == WIFI_S_IDLE) {
        wifi_icon = ICON_WIFI1;
        wifi_col = hv ? TEXT_HI : TEXT;
    } else {
        wifi_icon = ICON_WIFI0;
        wifi_col = TEXT_FAINT;
    }

    struct audio_info ai;
    audio_get_info(&ai);
    bool mute = audio_muted() || ai.state == AUDIO_S_NONE;
    int vol = mute ? 0 : audio_master();

    struct rtc_time tm;
    rtc_to_time(rtc_local_now(), &tm);
    char timestr[16];
    ksnprintf(timestr, sizeof timestr, "%02u:%02u", tm.hour, tm.minute);

    char datestr[32];
    int yr = tm.year;
    if (date_format == DATE_FMT_DMY)
        ksnprintf(datestr, sizeof datestr, "%02u/%02u/%04u", tm.day, tm.month, yr);
    else if (date_format == DATE_FMT_YMD)
        ksnprintf(datestr, sizeof datestr, "%04u-%02u-%02u", yr, tm.month, tm.day);
    else
        ksnprintf(datestr, sizeof datestr, "%02u/%02u/%04u", tm.month, tm.day, yr);

    if (text_width(&font_ui, datestr) > rw - 4) {
        int y2 = yr % 100;
        if (date_format == DATE_FMT_DMY)
            ksnprintf(datestr, sizeof datestr, "%02u/%02u/%02u", tm.day, tm.month, y2);
        else if (date_format == DATE_FMT_YMD)
            ksnprintf(datestr, sizeof datestr, "%02u-%02u-%02u", y2, tm.month, tm.day);
        else
            ksnprintf(datestr, sizeof datestr, "%02u/%02u/%02u", tm.month, tm.day, y2);
    }

    if (bat.present) {
        /* sr.y + 6: Wi-Fi (left, 16px) + Speaker (right, 16px) in a neat row */
        gfx_image_tint(s, rw / 2 - 19, sr.y + 6, &icons[wifi_icon][ICON_16], wifi_col, 255);
        draw_speaker(s, rw / 2 + 3, sr.y + 6, vol, mute, icon_col);

        /* sr.y + 28: Centered battery capsule (24x12 px outline, rounded corners, nub on right) */
        int bx = (rw - 24) / 2;
        draw_battery(s, bx, sr.y + 28, bat.percent, bat.charging, icon_col);

        /* sr.y + 44: Centered bold battery percentage text: e.g. "90%", colored green (0x4ADE80) or red (0xF2706B if <= 20%) */
        char pct_str[8];
        ksnprintf(pct_str, sizeof pct_str, "%d%%", bat.percent);
        uint32_t pct_col = bat.percent <= 20 ? 0xF2706B : 0x4ADE80;
        text_draw_center(s, (struct rect){ 0, sr.y + 44, rw, font_ui_bold.line_h }, &font_ui_bold, pct_str, pct_col);

        /* sr.y + 66: Centered bold time: "14:32" in font_ui_bold */
        text_draw_center(s, (struct rect){ 0, sr.y + 66, rw, font_ui_bold.line_h }, &font_ui_bold, timestr, TEXT_HI);

        /* sr.y + 88: Centered date: "12/11/2026" in font_ui */
        text_draw_center(s, (struct rect){ 0, sr.y + 88, rw, font_ui.line_h }, &font_ui, datestr, 0xCBD5E1);
    } else {
        gfx_image_tint(s, rw / 2 - 19, sr.y + 14, &icons[wifi_icon][ICON_16], wifi_col, 255);
        draw_speaker(s, rw / 2 + 3, sr.y + 14, vol, mute, icon_col);
        text_draw_center(s, (struct rect){ 0, sr.y + 48, rw, font_ui_bold.line_h }, &font_ui_bold, timestr, TEXT_HI);
        text_draw_center(s, (struct rect){ 0, sr.y + 78, rw, font_ui.line_h }, &font_ui, datestr, 0xCBD5E1);
    }
}

/* Monis Control Deck (original Rail-native design: top status/power header,
 * wide hero Wi-Fi card + Bluetooth/Airplane row, chunky tactile capsule faders
 * with inline percentages, and inline Wi-Fi/BT auto-scan pickers). */
#define STATUS_W    368
#define STATUS_PAD  16
static struct rect status_sheet_rect(void)
{
    int h = status_subview == STATUS_SUB_MAIN ? 326 : 388;
    int y = H - RAIL_STATUS_H - h - 8;
    if (y < 8)
        y = 8;
    return (struct rect){ rail_w() + 8, y, STATUS_W, h };
}
static struct rect status_row(int y, int h)
{
    struct rect r = status_sheet_rect();
    return (struct rect){ r.x + STATUS_PAD, r.y + y, r.w - 2 * STATUS_PAD, h };
}
/* Top header: battery pill on left, circular Settings + Lock/Restart/Power buttons on right */
static struct rect status_gear_rect(void)
{
    struct rect r = status_sheet_rect();
    return (struct rect){ r.x + r.w - 16 - 4 * 32 - 3 * 6, r.y + 14, 32, 32 };
}
static struct rect status_power_row(int i) /* 0 Lock, 1 Restart, 2 Shut down (circular header buttons) */
{
    struct rect r = status_sheet_rect();
    int x0 = r.x + r.w - 16 - 3 * 32 - 2 * 6;
    return (struct rect){ x0 + i * 38, r.y + 14, 32, 32 };
}
/* Hero Radio Cards:
 *   0 = Full-width Wi-Fi card (y=60, h=56)
 *   1 = Bluetooth card (y=126, h=54, left 64%)
 *   2 = Airplane card  (y=126, h=54, right 36%) */
static struct rect status_tile_rect(int i)
{
    if (i == 0)
        return status_row(60, 56);
    struct rect row = status_row(126, 54);
    int gap = 10;
    int lw = (row.w - gap) * 64 / 100;
    if (i == 1)
        return (struct rect){ row.x, row.y, lw, row.h };
    return (struct rect){ row.x + lw + gap, row.y, row.w - lw - gap, row.h };
}
static struct rect status_tile_main_rect(int i)
{
    struct rect tr = status_tile_rect(i);
    if (i == 0)
        return (struct rect){ tr.x, tr.y, 58, tr.h };      /* circular icon badge toggles ON/OFF */
    if (i == 1)
        return (struct rect){ tr.x, tr.y, 54, tr.h };      /* circular icon badge toggles ON/OFF */
    return tr;
}
static struct rect status_tile_arrow_rect(int i)
{
    struct rect tr = status_tile_rect(i);
    int lw = (i == 0) ? 58 : 54;
    return (struct rect){ tr.x + lw, tr.y, tr.w - lw, tr.h }; /* clicking body/chevron opens picker */
}
/* Chunky Monis Capsule Faders (36px tall rounded bars with icon + live % inside) */
static struct rect status_disp_slider(void)
{
    return status_row(214, 36);
}
static struct rect status_sound_slider(void)
{
    struct rect r = status_row(262, 36);
    return (struct rect){ r.x + 40, r.y, r.w - 40, r.h };
}
static struct rect status_mute_rect(void)
{
    struct rect r = status_row(262, 36);
    return (struct rect){ r.x, r.y, 36, 36 };
}
/* Sub-view (Wi-Fi / Bluetooth inline picker) geometry */
static struct rect status_back_rect(void)
{
    struct rect r = status_sheet_rect();
    return (struct rect){ r.x + 14, r.y + 14, 32, 30 };
}
static struct rect status_sub_toggle_rect(void)
{
    struct rect r = status_sheet_rect();
    return (struct rect){ r.x + r.w - 60, r.y + 17, 44, 24 };
}
static struct rect status_list_row_rect(int i)
{
    struct rect r = status_sheet_rect();
    return (struct rect){ r.x + 14, r.y + 58 + i * 40, r.w - 28, 36 };
}
static struct rect status_pw_connect_rect(void)
{
    struct rect r = status_sheet_rect();
    return (struct rect){ r.x + r.w - 96, r.y + 334, 82, 32 };
}

static bool airplane_mode;                       /* in memory only: Wi-Fi + BT radios switched off */
static char status_hint[56];                     /* a short note above the sheet */
static uint64_t status_hint_t0;
#define STATUS_HINT_MS 2500
static void status_set_hint(const char *msg)
{
    strlcpy(status_hint, msg, sizeof status_hint);
    status_hint_t0 = timer_ticks();
}

static void qs_wifi_refresh(bool allow_scan)
{
    struct wifi_status wst;
    memset(&wst, 0, sizeof wst);
    if (wifi_ctl(WIFI_STATUS, &wst, 1) < 0 || wst.state == WIFI_S_NONE) {
        qs_wifi_count = 0;
        return;
    }
    if (wst.state != WIFI_S_SCANNING) {
        int n = wifi_ctl(WIFI_RESULTS, qs_wifi_list, 16);
        qs_wifi_count = n > 0 ? n : 0;
        for (int i = 1; i < qs_wifi_count; i++) {
            struct wifi_bss key = qs_wifi_list[i];
            int j = i - 1;
            while (j >= 0 && qs_wifi_list[j].rssi < key.rssi) {
                qs_wifi_list[j + 1] = qs_wifi_list[j];
                j--;
            }
            qs_wifi_list[j + 1] = key;
        }
    }
    if (allow_scan && !qs_wifi_off && !airplane_mode && wst.state == WIFI_S_IDLE) {
        uint64_t now = timer_ticks();
        if (qs_wifi_scan_t0 == 0 || (qs_wifi_count == 0 && now - qs_wifi_scan_t0 >= 4000) ||
            now - qs_wifi_scan_t0 >= 15000) {
            qs_wifi_scan_t0 = now ? now : 1;
            wifi_ctl(WIFI_SCAN, NULL, 0);
        }
    }
}

static void qs_bt_refresh(bool allow_scan)
{
    struct bt_status bst;
    memset(&bst, 0, sizeof bst);
    if (bt_ctl(BT_STATUS, &bst, 1) < 0 || !bst.active) {
        qs_bt_count = 0;
        return;
    }
    int n = bt_ctl(BT_RESULTS, qs_bt_list, 16);
    qs_bt_count = n > 0 ? n : 0;
    if (allow_scan && bst.enabled && !bst.scanning && !airplane_mode) {
        uint64_t now = timer_ticks();
        if (qs_bt_scan_t0 == 0 || now - qs_bt_scan_t0 >= 12000) {
            qs_bt_scan_t0 = now ? now : 1;
            bt_ctl(BT_SCAN, NULL, 0);
        }
    }
}

/* Check /home/.wifi for a saved passphrase for `ssid` (format: ssid\npass\n, matching settings.c) */
static bool qs_wifi_load_saved(const char *ssid, char *pass, size_t pass_sz)
{
    int err = 0;
    struct file *f = vfs_open("/home/.wifi", O_RDONLY, &err);
    if (!f)
        return false;
    char buf[256];
    ssize_t n = vfs_read(f, buf, sizeof(buf) - 1);
    file_close(f);
    if (n <= 0)
        return false;
    buf[n] = 0;
    char *sep = NULL;
    for (ssize_t i = 0; i < n; i++) {
        if (buf[i] == '\n' || buf[i] == '\t') { sep = &buf[i]; break; }
    }
    if (!sep)
        return false;
    *sep = 0;
    if (sep > buf && sep[-1] == '\r')
        sep[-1] = 0;
    if (strcmp(buf, ssid) != 0)
        return false;
    char *p = sep + 1;
    for (char *q = p; *q; q++)
        if (*q == '\n' || *q == '\r') { *q = 0; break; }
    strlcpy(pass, p, pass_sz);
    return true;
}

static void qs_wifi_save_saved(const char *ssid, const char *pass)
{
    char buf[160];
    int len = ksnprintf(buf, sizeof buf, "%s\n%s\n", ssid, pass ? pass : "");
    if (len > 0)
        vfs_write_file("/home/.wifi", buf, (size_t)len);
}

static void qs_wifi_connect_selected(void)
{
    if (!qs_wifi_sel_ssid[0])
        return;
    struct wifi_connect cn;
    memset(&cn, 0, sizeof cn);
    strlcpy(cn.ssid, qs_wifi_sel_ssid, sizeof cn.ssid);
    strlcpy(cn.passphrase, qs_wifi_pw, sizeof cn.passphrase);
    if (wifi_ctl(WIFI_CONNECT, &cn, 0) == 0) {
        qs_wifi_save_saved(cn.ssid, cn.passphrase);
        status_set_hint(T("Connecting to Wi-Fi..."));
    } else {
        status_set_hint(T("Wi-Fi connect failed"));
    }
    qs_wifi_pw_open = false;
    qs_wifi_pw[0] = 0;
    qs_wifi_pw_len = 0;
}

static void status_wifi_toggle(void)
{
    struct wifi_status wst;
    memset(&wst, 0, sizeof wst);
    int rc = wifi_ctl(WIFI_STATUS, &wst, 1);
    if (rc < 0 || wst.state == WIFI_S_NONE) {
        status_set_hint(T("No Wi-Fi card found"));
        return;
    }
    if (airplane_mode) {
        airplane_mode = false;
        qs_wifi_off = false;
        int on = 1;
        wifi_ctl(WIFI_RADIO, &on, 0);
        wifi_ctl(WIFI_RECONNECT, NULL, 0);
        return;
    }
    qs_wifi_off = !qs_wifi_off;
    int on = !qs_wifi_off;
    wifi_ctl(WIFI_RADIO, &on, 0);
    if (on) {
        qs_wifi_scan_t0 = 0;
        if (wifi_ctl(WIFI_RECONNECT, NULL, 0) < 0)
            wifi_ctl(WIFI_SCAN, NULL, 0);
    }
}

static void status_bt_toggle(void)
{
    struct bt_status bst;
    memset(&bst, 0, sizeof bst);
    if (bt_ctl(BT_STATUS, &bst, 1) < 0 || !bst.active) {
        status_set_hint(T("No Bluetooth adapter found"));
        return;
    }
    int on = bst.enabled ? 0 : 1;
    bt_ctl(BT_RADIO, &on, 0);
    if (on) {
        airplane_mode = false;
        qs_bt_scan_t0 = 0;
    }
}

/* Quick-settings tile click: 0 Wi-Fi toggle, 1 Bluetooth toggle, 2 Airplane mode */
static void status_tile_click(int i)
{
    ui_snd(SND_CLICK);
    if (i == 0) {
        status_wifi_toggle();
    } else if (i == 1) {
        status_bt_toggle();
    } else if (i == 2) {
        airplane_mode = !airplane_mode;
        int on = !airplane_mode;
        qs_wifi_off = airplane_mode;
        wifi_ctl(WIFI_RADIO, &on, 0);
        bt_ctl(BT_RADIO, &on, 0);
        if (on && wifi_ctl(WIFI_RECONNECT, NULL, 0) == 0)
            status_set_hint(T("Reconnecting to Wi-Fi"));
    }
}

static void status_tile_arrow_click(int i)
{
    ui_snd(SND_CLICK);
    qs_wifi_pw_open = false;
    qs_wifi_pw[0] = 0;
    qs_wifi_pw_len = 0;
    if (i == 0) {
        status_subview = STATUS_SUB_WIFI;
        qs_wifi_scan_t0 = 0;
        qs_wifi_refresh(true);
    } else if (i == 1) {
        status_subview = STATUS_SUB_BT;
        qs_bt_scan_t0 = 0;
        qs_bt_refresh(true);
    }
    add_damage((struct rect){ 0, 0, W, H });
}

static void status_list_row_click(int idx)
{
    ui_snd(SND_CLICK);
    if (status_subview == STATUS_SUB_WIFI) {
        if (idx < 0 || idx >= qs_wifi_count)
            return;
        struct wifi_status wst;
        memset(&wst, 0, sizeof wst);
        wifi_ctl(WIFI_STATUS, &wst, 1);
        struct wifi_bss *bs = &qs_wifi_list[idx];
        if (wst.state == WIFI_S_CONNECTED && strcmp(wst.ssid, bs->ssid) == 0) {
            wifi_ctl(WIFI_DISCONNECT, NULL, 0);
            qs_wifi_pw_open = false;
            return;
        }
        strlcpy(qs_wifi_sel_ssid, bs->ssid, sizeof qs_wifi_sel_ssid);
        if (bs->security == WIFI_OPEN) {
            qs_wifi_pw[0] = 0;
            qs_wifi_pw_len = 0;
            qs_wifi_connect_selected();
        } else if (qs_wifi_load_saved(bs->ssid, qs_wifi_pw, sizeof qs_wifi_pw)) {
            qs_wifi_pw_len = (int)strlen(qs_wifi_pw);
            qs_wifi_connect_selected();
        } else {
            qs_wifi_pw[0] = 0;
            qs_wifi_pw_len = 0;
            qs_wifi_pw_open = true;
        }
    } else if (status_subview == STATUS_SUB_BT) {
        if (idx < 0 || idx >= qs_bt_count)
            return;
        struct bt_peer_info *bp = &qs_bt_list[idx];
        if (bp->connected) {
            bt_ctl(BT_DISCONNECT, bp->bdaddr, 0);
        } else {
            if (bt_ctl(BT_CONNECT, bp->bdaddr, 0) == 0)
                status_set_hint(T("Connecting to Bluetooth device..."));
            else
                status_set_hint(T("Bluetooth connect failed"));
        }
    }
}

static void slider_set_from_mouse(int index, int x)
{
    struct rect r = index == 0 ? status_sound_slider() : status_disp_slider();
    int knob = 14, x0 = r.x + knob / 2, w = r.w - knob;
    int v = w > 0 ? (x - x0) * 1000 / w : 0;
    v = clampi(v, 0, 1000);
    if (index == 0) {
        if (audio_muted() && v > 0)
            audio_set_mute(0);
        audio_set_master((v + 5) / 10);
        add_damage(rail_status_rect());
    } else {
        brightness_level = clampi(v, 150, 1000);
        fb_set_brightness(brightness_level);
        add_damage((struct rect){ 0, 0, W, H });
        fb_blit((struct rect){ 0, 0, W, H });
    }
}

/* `value` is 0..1000 (kernel code has no SSE/FPU access, so no float). */
static void __attribute__((unused)) draw_slider(struct surface *s, struct rect r, int value, bool enabled, int hoveridx, int myidx)
{
    int cy = r.y + r.h / 2, knob = 14;
    int x0 = r.x + knob / 2, w = r.w - knob;
    int fillw = w * clampi(value, 0, 1000) / 1000;
    uint32_t track = enabled ? EDGE_PANEL : rgb_mix(EDGE_PANEL, RAIL_BG, 40);
    uint32_t fill = enabled ? ACCENT : TEXT_FAINT;
    gfx_fill(s, x0, cy - 2, w, 4, track);
    if (fillw > 0)
        gfx_fill(s, x0, cy - 2, fillw, 4, fill);
    bool hv = enabled && hoveridx == myidx;
    gfx_circle_aa(s, x0 + fillw, cy, hv ? 8 : knob / 2, enabled ? (hv ? ACCENT_HOVER : 0xFFFFFF) : TEXT_FAINT, 255);
}

/* Responsive Dynamic Sound / Volume Icon (Like Windows, WP-315):
 * If muted (mute || vol == 0): draw speaker cone with clear slash in red accent (#F2706B) or 'x'.
 * If volume is 1-33% (Low): draw speaker cone with 1 sound wave arc.
 * If volume is 34-66% (Medium): draw speaker cone with 2 sound wave arcs.
 * If volume is 67-100% (High): draw speaker cone with 3 sound wave arcs.
 * Vector drawing with gfx_line_aa, tinted with TEXT_DIM (or TEXT_HI when hovered). */
static void draw_speaker(struct surface *s, int x, int y, int vol, bool mute, uint32_t col)
{
    bool is_mute = mute || vol <= 0;
    uint32_t cone_col = is_mute ? TEXT_FAINT : col;

    /* 1. Speaker body: back rectangle 4x8 (x+1..x+4, y+4..y+11) */
    gfx_fill(s, x + 1, y + 4, 4, 8, cone_col);

    /* 2. Speaker cone: flaring trapezoid from x+5 to x+9 (y+1..y+14) */
    gfx_line_aa(s, x + 5, y + 4, x + 9, y + 1, cone_col, 255);
    gfx_line_aa(s, x + 5, y + 11, x + 9, y + 14, cone_col, 255);
    gfx_line_aa(s, x + 9, y + 1, x + 9, y + 14, cone_col, 255);
    gfx_fill(s, x + 5, y + 4, 1, 8, cone_col);
    gfx_fill(s, x + 6, y + 3, 1, 10, cone_col);
    gfx_fill(s, x + 7, y + 2, 1, 12, cone_col);
    gfx_fill(s, x + 8, y + 2, 1, 12, cone_col);

    if (is_mute) {
        /* Clear prominent slash in red accent (#F2706B) across speaker */
        uint32_t red = 0xF2706B;
        gfx_line_aa(s, x + 1, y + 15, x + 16, y + 1, red, 255);
        gfx_line_aa(s, x + 2, y + 15, x + 17, y + 1, red, 255);
        return;
    }

    /* Sound wave arcs (1..3 arcs tinted with col) */
    /* Arc 1 (1-33%): inner arc at x+12..x+13 */
    if (vol >= 1) {
        gfx_line_aa(s, x + 12, y + 5, x + 13, y + 8, col, 255);
        gfx_line_aa(s, x + 13, y + 8, x + 12, y + 11, col, 255);
    }

    /* Arc 2 (34-66%): middle arc at x+15..x+16 */
    if (vol >= 34) {
        gfx_line_aa(s, x + 15, y + 3, x + 16, y + 7, col, 255);
        gfx_line_aa(s, x + 16, y + 7, x + 16, y + 9, col, 255);
        gfx_line_aa(s, x + 16, y + 9, x + 15, y + 13, col, 255);
    }

    /* Arc 3 (67-100%): outer arc at x+18..x+20 */
    if (vol >= 67) {
        gfx_line_aa(s, x + 18, y + 1, x + 20, y + 6, col, 255);
        gfx_line_aa(s, x + 20, y + 6, x + 20, y + 10, col, 255);
        gfx_line_aa(s, x + 20, y + 10, x + 18, y + 15, col, 255);
    }
}

/* Responsive dynamic battery icon (enlarged 22x12 capsule with 2x6 nub):
 * 22x12 px outline with rounded corners and a 2x6 px terminal nub on the right.
 * Internal fill bar proportional to percent (0..100%).
 * Color: Red (#F2706B) when percent <= 20, Green/Amber (#4ADE80 or ACCENT) when > 20.
 * If charging == true, draw an amber/white lightning bolt in the center of the battery! */
void draw_battery(struct surface *s, int x, int y, int percent, bool charging, uint32_t col)
{
    if (percent < 0) percent = 0;
    if (percent > 100) percent = 100;

    /* 22x12 px outline with rounded corners */
    gfx_rrect_outline(s, x, y, 22, 12, 3, col, 255);

    /* 2x6 px terminal nub on the right */
    gfx_fill(s, x + 22, y + 3, 2, 6, col);

    /* Internal fill bar: inner box is 18x8 (x+2, y+2) */
    int fill_w = (percent * 18) / 100;
    uint32_t fill_col = percent <= 20 ? 0xF2706B : 0x4ADE80;
    if (fill_w > 0)
        gfx_fill(s, x + 2, y + 2, fill_w, 8, fill_col);

    /* If charging == true, draw an amber/white lightning bolt in the center */
    if (charging) {
        uint32_t bolt_col = 0xFBBF24; /* Amber */
        gfx_line_aa(s, x + 12, y + 1, x + 9, y + 6, bolt_col, 255);
        gfx_line_aa(s, x + 9, y + 6, x + 13, y + 6, 0xFFFFFF, 255);
        gfx_line_aa(s, x + 13, y + 6, x + 10, y + 10, bolt_col, 255);
    }
}

/* Global / settings date format (WP-315) */
void gui_set_date_format(int fmt)
{
    if (fmt >= 0 && fmt <= 2) {
        date_format = fmt;
        add_damage(rail_status_rect());
    }
}

int gui_get_date_format(void)
{
    return date_format;
}

/* Helper: draw a crisp small chevron '>' or '<' */
static void draw_chevron(struct surface *s, int cx, int cy, int dir, uint32_t col)
{
    int dx = dir > 0 ? 4 : -4;
    gfx_line_aa(s, cx - dx / 2, cy - 5, cx + dx / 2, cy, col, 255);
    gfx_line_aa(s, cx + dx / 2, cy, cx - dx / 2, cy + 5, col, 255);
}

static void draw_qs_signal_bars(struct surface *s, int x, int y, int rssi)
{
    int bars = rssi >= 40 ? 4 : rssi >= 30 ? 3 : rssi >= 20 ? 2 : rssi >= 10 ? 1 : 0;
    for (int i = 0; i < 4; i++) {
        int h = 4 + i * 3;
        gfx_fill(s, x + i * 5, y + 14 - h, 3, h, i < bars ? ACCENT : EDGE_PANEL);
    }
}

static void draw_qs_toggle(struct surface *s, struct rect r, bool on, bool hv)
{
    uint32_t bg = on ? ACCENT : RAISED_BG;
    gfx_rrect(s, r.x, r.y, r.w, r.h, r.h / 2, bg, hv ? 255 : 225);
    if (!on)
        gfx_rrect_outline(s, r.x, r.y, r.w, r.h, r.h / 2, EDGE_PANEL, 255);
    int kx = on ? (r.x + r.w - r.h / 2) : (r.x + r.h / 2);
    gfx_circle_aa(s, kx, r.y + r.h / 2, r.h / 2 - 4, on ? 0x111318 : TEXT_HI, 255);
}

/* Chunky tactile Monis capsule fader (36px tall rounded pill filled edge-to-edge) */
static void draw_capsule_fader(struct surface *s, struct rect r, int value, bool enabled,
                               bool hv, int icon, const char *pct_txt)
{
    int rad = r.h / 2;
    gfx_rrect(s, r.x, r.y, r.w, r.h, rad, RAISED_BG, hv ? 255 : 220);
    gfx_rrect_outline(s, r.x, r.y, r.w, r.h, rad, hv ? ACCENT : EDGE_PANEL, 200);
    int v = clampi(value, 0, 1000);
    int fw = (r.w * v) / 1000;
    if (fw > 0 && enabled) {
        if (fw < r.h) fw = r.h;
        if (fw > r.w) fw = r.w;
        gfx_rrect(s, r.x, r.y, fw, r.h, rad, hv ? ACCENT_HOVER : ACCENT, 235);
    }
    if (icon >= 0) {
        uint32_t icol = (enabled && fw > 28) ? 0x111318 : (enabled ? TEXT_HI : TEXT_FAINT);
        gfx_image_tint(s, r.x + 12, r.y + (r.h - 16) / 2, &icons[icon][ICON_16], icol, 255);
    }
    if (pct_txt && pct_txt[0]) {
        int tw = text_width(&font_ui_bold, pct_txt);
        uint32_t tcol = (enabled && fw > r.w - tw - 18) ? 0x111318 : TEXT_HI;
        text_draw(s, r.x + r.w - tw - 14, r.y + (r.h - font_ui_bold.line_h) / 2, &font_ui_bold, pct_txt, tcol);
    }
}

/* Monis Control Deck (original Rail-native design: top status/power header,
 * wide hero Wi-Fi card + Bluetooth/Airplane row, chunky tactile capsule faders
 * with inline percentages, and inline Wi-Fi/BT auto-scan pickers). */
static void draw_status_sheet(struct surface *s)
{
    struct rect r = status_sheet_rect();
    uint64_t t = timer_ticks() - status_t0;
    int p = t >= CMDBAR_ANIM_MS ? 256 : (int)(t * 256 / CMDBAR_ANIM_MS);
    int e = 256 - (256 - p) * (256 - p) / 256;
    if (status_closing) {
        uint64_t ct = timer_ticks() - status_close_t0;
        int cp = ct >= CMDBAR_ANIM_MS ? 256 : (int)(ct * 256 / CMDBAR_ANIM_MS);
        e = 256 - (256 - (256 - cp) * (256 - cp) / 256);
    }
    int slide = (STATUS_W + 16) * (256 - e) / 256;
    int ox = r.x - slide;

    gfx_shadow(s, ox, r.y + 4, r.w, r.h, 18, THEME_SHADOW_SIZE_POPOVER, THEME_SHADOW_ALPHA_POPOVER);
    gfx_rrect(s, ox, r.y, r.w, r.h, 18, RAIL_BG, 255);
    gfx_rrect_outline(s, ox, r.y, r.w, r.h, 18, EDGE_PANEL, 255);
    int dx = ox - r.x;

    struct wifi_status wst;
    memset(&wst, 0, sizeof wst);
    int wrc = wifi_ctl(WIFI_STATUS, &wst, 1);
    bool wifi_on = (wrc >= 0 && wst.state != WIFI_S_NONE && !qs_wifi_off && !airplane_mode);

    struct bt_status bst;
    memset(&bst, 0, sizeof bst);
    int brc = bt_ctl(BT_STATUS, &bst, 1);
    bool bt_on = (brc >= 0 && bst.active && bst.enabled && !airplane_mode);

    if (status_subview == STATUS_SUB_MAIN) {
        /* 1. Top Header: Battery capsule on left, 4 circular action buttons (Settings, Lock, Restart, Power) on right */
        struct battery_info bat;
        power_battery_info(&bat);
        int bpct = (bat.present && bat.percent >= 0) ? bat.percent : 100;
        bool bchg = bat.present ? bat.charging : true;
        char bat_msg[32];
        if (bat.present && bat.percent >= 0)
            ksnprintf(bat_msg, sizeof bat_msg, "%d%%", bat.percent);
        else
            ksnprintf(bat_msg, sizeof bat_msg, "AC");
        int bpw = 48 + text_width(&font_ui_bold, bat_msg);
        gfx_rrect(s, ox + 16, r.y + 14, bpw, 32, 16, RAISED_BG, 220);
        gfx_rrect_outline(s, ox + 16, r.y + 14, bpw, 32, 16, EDGE_PANEL, 180);
        draw_battery(s, ox + 26, r.y + 24, bpct, bchg, TEXT);
        uint32_t bcol = (bat.present && bat.percent <= 20) ? 0xF2706B : TEXT_HI;
        text_draw(s, ox + 56, r.y + 14 + (32 - font_ui_bold.line_h) / 2, &font_ui_bold, bat_msg, bcol);

        struct rect gr = status_gear_rect();
        gr.x += dx;
        bool ghv = (hot.kind == T_STATUS_GEAR);
        gfx_rrect(s, gr.x, gr.y, gr.w, gr.h, 16, RAISED_BG, ghv ? 255 : 200);
        gfx_image_tint(s, gr.x + 8, gr.y + 8, &icons[ICON_SETTINGS][ICON_16], ghv ? ACCENT : TEXT_DIM, 255);

        static const int power_icons[3] = { ICON_MOON, ICON_REBOOT, ICON_POWER };
        for (int i = 0; i < 3; i++) {
            struct rect pr = status_power_row(i);
            pr.x += dx;
            bool hv = (hot.kind == T_STATUS_POWER && hot.index == i);
            uint32_t pbg = (hv && i == 2) ? 0xF2706B : RAISED_BG;
            uint32_t pfg = (hv && i == 2) ? 0x111318 : (hv ? TEXT_HI : TEXT_DIM);
            gfx_rrect(s, pr.x, pr.y, pr.w, pr.h, 16, pbg, hv ? 255 : 200);
            gfx_image_tint(s, pr.x + 8, pr.y + 8, &icons[power_icons[i]][ICON_16], pfg, 255);
        }

        /* 2. Hero Wide Wi-Fi Card (i == 0) */
        {
            struct rect tr = status_tile_rect(0);
            tr.x += dx;
            bool hv_main = (hot.kind == T_STATUS_TILE && hot.index == 0);
            bool hv_arr  = (hot.kind == T_STATUS_TILE_ARROW && hot.index == 0);
            uint32_t cbg = wifi_on ? rgb_mix(RAISED_BG, ACCENT, 24) : RAISED_BG;
            gfx_rrect(s, tr.x, tr.y, tr.w, tr.h, 16, cbg, (hv_main || hv_arr) ? 255 : 225);
            gfx_rrect_outline(s, tr.x, tr.y, tr.w, tr.h, 16, wifi_on ? ACCENT : EDGE_PANEL, wifi_on ? 160 : 180);

            /* Left circular ON/OFF icon badge */
            int bx = tr.x + 10, by = tr.y + (tr.h - 38) / 2;
            gfx_rrect(s, bx, by, 38, 38, 19, wifi_on ? (hv_main ? ACCENT_HOVER : ACCENT) : rgb_mix(RAIL_BG, RAISED_BG, 140), 255);
            int wicon = wifi_on ? ICON_WIFI2 : ICON_WIFI0;
            if (wst.state == WIFI_S_CONNECTED)
                wicon = wst.rssi >= 28 ? ICON_WIFI3 : wst.rssi >= 18 ? ICON_WIFI2 : wst.rssi >= 8 ? ICON_WIFI1 : ICON_WIFI0;
            else if (wst.state == WIFI_S_CONNECTING || wst.state == WIFI_S_SCANNING)
                wicon = ICON_WIFI0 + (int)((timer_ticks() / 300) % 4);
            gfx_image_tint(s, bx + 11, by + 11, &icons[wicon][ICON_16], wifi_on ? 0x111318 : TEXT_DIM, 255);

            /* Center SSID + live status subtitle */
            const char *wtitle = (wst.state == WIFI_S_CONNECTED && wst.ssid[0]) ? wst.ssid : T("Wi-Fi");
            const char *wsub = !wifi_on ? T("Off")
                             : (wst.state == WIFI_S_CONNECTED) ? T("Connected")
                             : (wst.state == WIFI_S_CONNECTING) ? T("Connecting...")
                             : (wst.state == WIFI_S_SCANNING) ? T("Scanning...")
                             : T("Tap to choose network");
            text_draw_fit(s, tr.x + 60, tr.y + 10, tr.w - 98, &font_ui_bold, wtitle, TEXT_HI);
            text_draw_fit(s, tr.x + 60, tr.y + 30, tr.w - 98, &font_ui, wsub,
                          (wst.state == WIFI_S_CONNECTED) ? 0x4ADE80 : TEXT_DIM);

            /* Right chevron pill */
            if (hv_arr)
                gfx_rrect(s, tr.x + tr.w - 34, tr.y + 12, 24, tr.h - 24, 12, rgb_mix(RAISED_BG, 0xFFFFFF, 25), 220);
            draw_chevron(s, tr.x + tr.w - 22, tr.y + tr.h / 2, 1, hv_arr ? TEXT_HI : TEXT_DIM);
        }

        /* 3. Row 2: Bluetooth Card (i == 1) + Airplane Pill (i == 2) */
        {
            struct rect tr = status_tile_rect(1);
            tr.x += dx;
            bool hv_main = (hot.kind == T_STATUS_TILE && hot.index == 1);
            bool hv_arr  = (hot.kind == T_STATUS_TILE_ARROW && hot.index == 1);
            uint32_t cbg = bt_on ? rgb_mix(RAISED_BG, ACCENT, 24) : RAISED_BG;
            gfx_rrect(s, tr.x, tr.y, tr.w, tr.h, 16, cbg, (hv_main || hv_arr) ? 255 : 225);
            gfx_rrect_outline(s, tr.x, tr.y, tr.w, tr.h, 16, bt_on ? ACCENT : EDGE_PANEL, bt_on ? 160 : 180);

            int bx = tr.x + 9, by = tr.y + (tr.h - 36) / 2;
            gfx_rrect(s, bx, by, 36, 36, 18, bt_on ? (hv_main ? ACCENT_HOVER : ACCENT) : rgb_mix(RAIL_BG, RAISED_BG, 140), 255);
            gfx_image_tint(s, bx + 10, by + 10, &icons[ICON_BLUETOOTH][ICON_16], bt_on ? 0x111318 : TEXT_DIM, 255);

            text_draw_fit(s, tr.x + 54, tr.y + 9, tr.w - 82, &font_ui_bold, T("Bluetooth"), TEXT_HI);
            text_draw_fit(s, tr.x + 54, tr.y + 29, tr.w - 82, &font_ui,
                          bt_on ? T("Ready") : T("Off"), bt_on ? ACCENT : TEXT_DIM);
            draw_chevron(s, tr.x + tr.w - 18, tr.y + tr.h / 2, 1, hv_arr ? TEXT_HI : TEXT_DIM);
        }
        {
            struct rect tr = status_tile_rect(2);
            tr.x += dx;
            bool hv = (hot.kind == T_STATUS_TILE && hot.index == 2);
            uint32_t cbg = airplane_mode ? ACCENT : RAISED_BG;
            gfx_rrect(s, tr.x, tr.y, tr.w, tr.h, 16, cbg, hv ? 255 : 220);
            if (!airplane_mode)
                gfx_rrect_outline(s, tr.x, tr.y, tr.w, tr.h, 16, EDGE_PANEL, 180);
            uint32_t fg = airplane_mode ? 0x111318 : (hv ? TEXT_HI : TEXT);
            gfx_image_tint(s, tr.x + (tr.w - 16) / 2, tr.y + 9, &icons[ICON_PLANE][ICON_16], fg, 255);
            text_draw_center(s, (struct rect){ tr.x + 4, tr.y + 30, tr.w - 8, font_ui.line_h }, &font_ui,
                             T("Airplane"), airplane_mode ? 0x111318 : TEXT_DIM);
        }

        /* 4. Monis Signature Capsule Faders (Brightness + Volume with live % inside) */
        text_draw(s, r.x + STATUS_PAD + dx + 4, r.y + 194, &font_caps, T("LEVELS"), TEXT_DIM);

        struct rect dr = status_disp_slider();
        dr.x += dx;
        char bp_str[12];
        ksnprintf(bp_str, sizeof bp_str, "%d%%", brightness_level / 10);
        draw_capsule_fader(s, dr, brightness_level, true,
                           hot.kind == T_STATUS_SLIDER && hot.index == 1, ICON_DISPLAY, bp_str);

        struct audio_info ainfo;
        audio_get_info(&ainfo);
        bool have_audio = ainfo.state != AUDIO_S_NONE;
        bool mute = audio_muted() || !have_audio;
        int vol = mute ? 0 : audio_master();

        struct rect mr = status_mute_rect();
        mr.x += dx;
        bool mhv = (hot.kind == T_STATUS_MUTE);
        gfx_rrect(s, mr.x, mr.y, mr.w, mr.h, 18, RAISED_BG, mhv ? 255 : 220);
        gfx_rrect_outline(s, mr.x, mr.y, mr.w, mr.h, 18, mhv ? ACCENT : EDGE_PANEL, 180);
        draw_speaker(s, mr.x + 8, mr.y + 10, vol, mute, mhv ? TEXT_HI : TEXT);

        struct rect sr = status_sound_slider();
        sr.x += dx;
        char vp_str[12];
        if (mute)
            ksnprintf(vp_str, sizeof vp_str, "%s", T("Mute"));
        else
            ksnprintf(vp_str, sizeof vp_str, "%d%%", vol);
        draw_capsule_fader(s, sr, mute ? 0 : vol * 10, have_audio,
                           hot.kind == T_STATUS_SLIDER && hot.index == 0, -1, vp_str);
    } else if (status_subview == STATUS_SUB_WIFI) {
        /* Inline Wi-Fi picker (auto-scan, zero Scan button) */
        struct rect bk = status_back_rect();
        bk.x += dx;
        if (hot.kind == T_STATUS_BACK)
            gfx_rrect(s, bk.x, bk.y, bk.w, bk.h, 15, RAISED_BG, 230);
        draw_chevron(s, bk.x + bk.w / 2, bk.y + bk.h / 2, -1, TEXT_HI);
        text_draw(s, bk.x + 38, bk.y + (bk.h - font_ui_bold.line_h) / 2, &font_ui_bold, T("Wi-Fi"), TEXT_HI);

        struct rect tg = status_sub_toggle_rect();
        tg.x += dx;
        draw_qs_toggle(s, tg, wifi_on, hot.kind == T_STATUS_SUB_TOGGLE);
        gfx_fill(s, ox + 14, r.y + 50, r.w - 28, 1, EDGE_PANEL);

        if (wrc < 0 || wst.state == WIFI_S_NONE) {
            text_draw(s, ox + 20, r.y + 76, &font_ui, T("No Wi-Fi card detected."), TEXT_DIM);
        } else if (!wifi_on) {
            text_draw(s, ox + 20, r.y + 76, &font_ui, T("Wi-Fi is turned off."), TEXT_DIM);
        } else if (qs_wifi_count == 0) {
            text_draw(s, ox + 20, r.y + 76, &font_ui,
                      wst.state == WIFI_S_SCANNING ? T("Scanning for networks...") : T("Searching for Wi-Fi networks..."),
                      TEXT_DIM);
        } else {
            int max_rows = qs_wifi_pw_open ? 6 : 7;
            for (int i = 0; i < qs_wifi_count && i < max_rows; i++) {
                struct wifi_bss *bs = &qs_wifi_list[i];
                struct rect lr = status_list_row_rect(i);
                lr.x += dx;
                bool is_cur = (wst.state == WIFI_S_CONNECTED && strcmp(wst.ssid, bs->ssid) == 0);
                bool is_sel = (qs_wifi_pw_open && strcmp(qs_wifi_sel_ssid, bs->ssid) == 0);
                bool hv = (hot.kind == T_STATUS_LIST_ROW && hot.index == i);
                if (hv || is_cur || is_sel)
                    gfx_rrect(s, lr.x, lr.y, lr.w, lr.h, 10, is_cur ? rgb_mix(RAISED_BG, ACCENT, 45) : RAISED_BG, hv ? 255 : 210);
                draw_qs_signal_bars(s, lr.x + 12, lr.y + 11, bs->rssi);
                if (bs->security != WIFI_OPEN)
                    gfx_rrect(s, lr.x + 38, lr.y + 14, 8, 8, 2, TEXT_DIM, 220);
                text_draw_fit(s, lr.x + 52, lr.y + (lr.h - font_ui.line_h) / 2, lr.w - 138, &font_ui, bs->ssid, TEXT_HI);
                if (is_cur)
                    text_draw(s, lr.x + lr.w - 80, lr.y + (lr.h - font_ui.line_h) / 2, &font_ui, T("Connected"), 0x4ADE80);
            }
        }

        if (qs_wifi_pw_open) {
            int py = r.y + 306;
            gfx_fill(s, ox + 14, py - 8, r.w - 28, 1, EDGE_PANEL);
            text_draw_fit(s, ox + 16, py, r.w - 32, &font_ui_bold, qs_wifi_sel_ssid, TEXT_HI);
            struct rect box = { ox + 14, py + 28, r.w - 118, 32 };
            gfx_rrect(s, box.x, box.y, box.w, box.h, 10, 0x111318, 255);
            gfx_rrect_outline(s, box.x, box.y, box.w, box.h, 10, ACCENT, 220);
            if (qs_wifi_pw_len == 0) {
                text_draw(s, box.x + 10, box.y + (box.h - font_ui.line_h) / 2, &font_ui, T("Password..."), TEXT_DIM);
            } else {
                char dots[65];
                int dl = qs_wifi_pw_len > 24 ? 24 : qs_wifi_pw_len;
                for (int k = 0; k < dl; k++) dots[k] = '*';
                dots[dl] = 0;
                text_draw_fit(s, box.x + 10, box.y + (box.h - font_ui.line_h) / 2, box.w - 20, &font_ui, dots, TEXT_HI);
            }
            struct rect cb = status_pw_connect_rect();
            cb.x += dx;
            bool chv = (hot.kind == T_STATUS_CONNECT);
            gfx_rrect(s, cb.x, cb.y, cb.w, cb.h, 10, chv ? ACCENT_HOVER : ACCENT, 255);
            text_draw_center(s, (struct rect){ cb.x, cb.y + (cb.h - font_ui_bold.line_h) / 2, cb.w, font_ui_bold.line_h },
                             &font_ui_bold, T("Connect"), 0x111318);
        }
    } else if (status_subview == STATUS_SUB_BT) {
        /* Inline Bluetooth picker (auto-scan, zero Scan button) */
        struct rect bk = status_back_rect();
        bk.x += dx;
        if (hot.kind == T_STATUS_BACK)
            gfx_rrect(s, bk.x, bk.y, bk.w, bk.h, 15, RAISED_BG, 230);
        draw_chevron(s, bk.x + bk.w / 2, bk.y + bk.h / 2, -1, TEXT_HI);
        text_draw(s, bk.x + 38, bk.y + (bk.h - font_ui_bold.line_h) / 2, &font_ui_bold, T("Bluetooth"), TEXT_HI);

        struct rect tg = status_sub_toggle_rect();
        tg.x += dx;
        draw_qs_toggle(s, tg, bt_on, hot.kind == T_STATUS_SUB_TOGGLE);
        gfx_fill(s, ox + 14, r.y + 50, r.w - 28, 1, EDGE_PANEL);

        if (brc < 0 || !bst.active) {
            text_draw(s, ox + 20, r.y + 76, &font_ui, T("No Bluetooth adapter detected."), TEXT_DIM);
        } else if (!bt_on) {
            text_draw(s, ox + 20, r.y + 76, &font_ui, T("Bluetooth is turned off."), TEXT_DIM);
        } else if (qs_bt_count == 0) {
            text_draw(s, ox + 20, r.y + 76, &font_ui, T("Searching for Bluetooth devices..."), TEXT_DIM);
        } else {
            for (int i = 0; i < qs_bt_count && i < 7; i++) {
                struct bt_peer_info *bp = &qs_bt_list[i];
                struct rect lr = status_list_row_rect(i);
                lr.x += dx;
                bool hv = (hot.kind == T_STATUS_LIST_ROW && hot.index == i);
                if (hv || bp->connected)
                    gfx_rrect(s, lr.x, lr.y, lr.w, lr.h, 10, bp->connected ? rgb_mix(RAISED_BG, ACCENT, 45) : RAISED_BG, hv ? 255 : 210);
                gfx_image_tint(s, lr.x + 12, lr.y + (lr.h - 16) / 2, &icons[ICON_BLUETOOTH][ICON_16],
                               bp->connected ? ACCENT : TEXT, 255);
                text_draw_fit(s, lr.x + 36, lr.y + (lr.h - font_ui.line_h) / 2, lr.w - 118, &font_ui, bp->name, TEXT_HI);
                if (bp->connected) {
                    text_draw(s, lr.x + lr.w - 80, lr.y + (lr.h - font_ui.line_h) / 2, &font_ui, T("Connected"), 0x4ADE80);
                } else {
                    char rbuf[16];
                    ksnprintf(rbuf, sizeof rbuf, "%d dBm", (int)bp->rssi);
                    text_draw(s, lr.x + lr.w - 60, lr.y + (lr.h - font_ui.line_h) / 2, &font_ui, rbuf, TEXT_DIM);
                }
            }
        }
    }

    if (status_hint[0] && timer_ticks() - status_hint_t0 < STATUS_HINT_MS) {
        int hw = text_width(&font_ui, status_hint) + 28;
        gfx_rrect(s, r.x + dx + (r.w - hw) / 2, r.y - 38, hw, 28, 14, RAISED_BG, 245);
        gfx_rrect_outline(s, r.x + dx + (r.w - hw) / 2, r.y - 38, hw, 28, 14, EDGE_PANEL, 255);
        text_draw_center(s, (struct rect){ r.x + dx + (r.w - hw) / 2, r.y - 38 + (28 - font_ui.line_h) / 2, hw, font_ui.line_h },
                         &font_ui, status_hint, TEXT);
    }
}

static struct rect toast_damage_rect(void);


static void push_toast(const char *title, const char *body, uint32_t accent)
{
    audio_sound(toast_snd);
    toast_snd = SND_NOTIFY;
    int slot = -1;
    for (int i = 0; i < MAX_TOASTS; i++)
        if (!toasts[i].used) { slot = i; break; }
    if (slot < 0)
        slot = 0;   /* all full: replace the oldest rather than drop it silently */
    struct toast *t = &toasts[slot];
    t->used = true;
    t->closing = false;
    strlcpy(t->title, title ? title : "", sizeof t->title);
    strlcpy(t->body, body ? body : "", sizeof t->body);
    t->accent = accent;
    t->t0 = timer_ticks();
    add_damage(toast_damage_rect());
}

/* Everything the toast stack can touch (slide-in overshoot + shadow). Damaging only
 * this strip instead of the whole screen keeps a visible toast cheap: a full-screen
 * recomposite every frame starves the tick under slow emulation. */
static struct rect toast_damage_rect(void)
{
    int pad = THEME_SHADOW_SIZE_POPOVER + 8;
    int h = MAX_TOASTS * (TOAST_H + TOAST_GAP) + RAIL_STATUS_H + 8 + pad * 2;
    int w = rail_w() + 8 + TOAST_W + pad * 2;
    return (struct rect){ 0, H - h, w, h };
}

static struct rect toast_rect(int stack_k, int e)
{
    int rw = rail_w();
    int y = H - RAIL_STATUS_H - 8 - stack_k * (TOAST_H + TOAST_GAP) - TOAST_H;
    int slide = (TOAST_W + 16) * (256 - e) / 256;
    return (struct rect){ rw + 8 - slide, y, TOAST_W, TOAST_H };
}

/* WP-228: the volume OSD, a small Rail pill above the bottom edge for 1.5 s after a volume key. */
#define OSD_MS 1500
#define OSD_W  236
#define OSD_H  52
static bool osd_on;
static uint64_t osd_t0;
static struct rect osd_rect(void)
{
    return (struct rect){ (W + rail_w()) / 2 - OSD_W / 2, H - OSD_H - 84, OSD_W, OSD_H };
}
static struct rect osd_damage(void)
{
    struct rect r = osd_rect();
    return rect_inset(r, -40);
}
static void draw_osd(struct surface *s)
{
    if (!osd_on || rect_empty(rect_intersect(osd_damage(), s->clip)))
        return;
    uint64_t age = timer_ticks() - osd_t0;
    int a = 255;
    if (age < 100)
        a = (int)(255 * age / 100);
    else if (age + 300 > OSD_MS)
        a = age >= OSD_MS ? 0 : (int)(255 * (OSD_MS - age) / 300);
    struct rect r = osd_rect();
    gfx_shadow(s, r.x, r.y + 4, r.w, r.h, PANEL_RADIUS, THEME_SHADOW_SIZE_POPOVER, THEME_SHADOW_ALPHA_POPOVER * a / 255);
    gfx_rrect(s, r.x, r.y, r.w, r.h, PANEL_RADIUS, PANEL_BG, THEME_SURFACE_OVERLAY_A * a / 255);
    gfx_rrect_outline(s, r.x, r.y, r.w, r.h, PANEL_RADIUS, EDGE_PANEL, a);
    bool mute = audio_muted();
    gfx_image_tint(s, r.x + 16, r.y + (r.h - 16) / 2, &icons[ICON_VOLUME][ICON_16], mute ? TEXT_FAINT : TEXT_HI, a);
    if (mute) {
        gfx_line_aa(s, r.x + 18, r.y + r.h / 2 + 7, r.x + 30, r.y + r.h / 2 - 7, TEXT_HI, a);
        gfx_line_aa(s, r.x + 19, r.y + r.h / 2 + 7, r.x + 31, r.y + r.h / 2 - 7, TEXT_HI, a);
    }
    int bx = r.x + 46, bw = r.w - 46 - 58, by = r.y + r.h / 2 - 2;
    gfx_blend(s, bx, by, bw, 4, EDGE_PANEL, a);
    int fw = mute ? 0 : bw * audio_master() / 100;
    if (fw > 0)
        gfx_blend(s, bx, by, fw, 4, ACCENT, a);
    char num[8];
    if (mute)
        ksnprintf(num, sizeof num, "%s", T("mute"));
    else
        ksnprintf(num, sizeof num, "%d", audio_master());
    text_draw_a(s, r.x + r.w - 16 - text_width(&font_jbm13, num), r.y + (r.h - font_jbm13.line_h) / 2, &font_jbm13, num,
                mute ? TEXT_DIM : TEXT_HI, a);
}

/* Volume keys (Volume Up/Down/Mute, PS/2 E0 30/2E/20): dir +1, -1, or 0 for mute (WP-228). */
void gui_volume_key(int dir)
{
    if (dir == 0) {
        audio_set_mute(2);
    } else {
        if (audio_muted())
            audio_set_mute(0);
        audio_set_master(audio_master() + dir * 5);
    }
    if (!audio_muted())
        audio_sound(SND_TICK);
    if (active) {
        osd_on = true;
        osd_t0 = timer_ticks();
        add_damage(osd_damage());
        add_damage(rail_status_rect());
        if (status_open)
            add_damage(status_sheet_rect());
    }
}

void gui_brightness_key(int dir)
{
    brightness_level = clampi(brightness_level + dir * 100, 200, 1000);
    fb_set_brightness(brightness_level);
    audio_sound(SND_TICK);
    if (active) {
        add_damage((struct rect){ 0, 0, W, H });
        fb_blit((struct rect){ 0, 0, W, H });
        char msg[40];
        ksnprintf(msg, sizeof msg, "%d%%", brightness_level / 10);
        toast_snd = SND_TICK;
        push_toast(T("Brightness"), msg, ACCENT);
    }
}

static volatile bool screenshot_pending;

void gui_take_screenshot(void)
{
    screenshot_pending = true;
}

static void do_save_screenshot(void)
{
    screenshot_pending = false;
    struct surface *b = fb_backbuffer();
    if (!b || !b->px || b->w <= 0 || b->h <= 0)
        return;
    int sw = b->w, sh = b->h;
    int row_bytes = (sw * 3 + 3) & ~3;
    size_t img_sz = (size_t)row_bytes * (size_t)sh;
    size_t total_sz = 54 + img_sz;
    uint8_t *bmp = kmalloc(total_sz);
    if (!bmp)
        return;

    /* 54-byte standard 24-bit uncompressed BMP header (bottom-up BGR) */
    memset(bmp, 0, 54);
    bmp[0] = 'B'; bmp[1] = 'M';
    bmp[2] = (uint8_t)(total_sz & 0xFF);
    bmp[3] = (uint8_t)((total_sz >> 8) & 0xFF);
    bmp[4] = (uint8_t)((total_sz >> 16) & 0xFF);
    bmp[5] = (uint8_t)((total_sz >> 24) & 0xFF);
    bmp[10] = 54;
    bmp[14] = 40;
    bmp[18] = (uint8_t)(sw & 0xFF);
    bmp[19] = (uint8_t)((sw >> 8) & 0xFF);
    bmp[22] = (uint8_t)(sh & 0xFF);
    bmp[23] = (uint8_t)((sh >> 8) & 0xFF);
    bmp[26] = 1;
    bmp[28] = 24;
    bmp[34] = (uint8_t)(img_sz & 0xFF);
    bmp[35] = (uint8_t)((img_sz >> 8) & 0xFF);
    bmp[36] = (uint8_t)((img_sz >> 16) & 0xFF);
    bmp[37] = (uint8_t)((img_sz >> 24) & 0xFF);

    for (int y = 0; y < sh; y++) {
        const uint32_t *src = b->px + (size_t)(sh - 1 - y) * b->stride;
        uint8_t *dst = bmp + 54 + (size_t)y * (size_t)row_bytes;
        for (int x = 0; x < sw; x++) {
            uint32_t c = src[x];
            dst[x * 3 + 0] = (uint8_t)(c & 0xFF);         /* B */
            dst[x * 3 + 1] = (uint8_t)((c >> 8) & 0xFF);  /* G */
            dst[x * 3 + 2] = (uint8_t)((c >> 16) & 0xFF); /* R */
        }
    }

    vfs_mkdir_p("/home/Pictures");
    struct rtc_time tm;
    rtc_to_time(rtc_local_now(), &tm);
    char fname[48], path[80];
    ksnprintf(fname, sizeof fname, "shot-%04u%02u%02u-%02u%02u%02u.bmp",
              tm.year, tm.month, tm.day, tm.hour, tm.minute, tm.second);
    ksnprintf(path, sizeof path, "/home/Pictures/%s", fname);

    int rc = vfs_write_file(path, bmp, total_sz);
    kfree(bmp);
    if (rc >= 0) {
        toast_snd = SND_SHOT;
        push_toast(T("Screenshot saved"), fname, ACCENT);
    } else {
        toast_snd = SND_ERROR;
        push_toast(T("Screenshot failed"), path, 0xF2706B);
    }
}

static void draw_toasts(struct surface *s)
{
    int k = 0;
    for (int i = 0; i < MAX_TOASTS; i++) {
        struct toast *t = &toasts[i];
        if (!t->used)
            continue;
        uint64_t age = timer_ticks() - t->t0;
        int e;
        if (t->closing) {
            uint64_t ct = timer_ticks() - t->close_t0;
            int cp = ct >= TOAST_ANIM_MS ? 256 : (int)(ct * 256 / TOAST_ANIM_MS);
            e = 256 - cp;
        } else {
            int p = age >= TOAST_ANIM_MS ? 256 : (int)(age * 256 / TOAST_ANIM_MS);
            e = 256 - (256 - p) * (256 - p) / 256;
        }
        struct rect r = toast_rect(k++, e);
        gfx_shadow(s, r.x, r.y + 4, r.w, r.h, THEME_SHADOW_SIZE_POPOVER, THEME_SHADOW_SIZE_POPOVER,
                   THEME_SHADOW_ALPHA_POPOVER);
        gfx_rrect(s, r.x, r.y, r.w, r.h, PANEL_RADIUS, PANEL_BG, THEME_SURFACE_OVERLAY_A);
        struct rect saved = s->clip;
        s->clip = rect_intersect(saved, (struct rect){ r.x, r.y, WIN_ACCENT_EDGE, r.h });
        gfx_rrect_ex(s, r.x, r.y, WIN_ACCENT_EDGE + PANEL_RADIUS, r.h, PANEL_RADIUS, t->accent, t->accent, 255,
                     CORNER_TL | CORNER_BL);
        s->clip = saved;
        text_draw_fit(s, r.x + 16, r.y + 14, r.w - 32, &font_ui, t->title, TEXT_HI);
        text_draw_fit(s, r.x + 16, r.y + 14 + font_ui.line_h + 2, r.w - 32, &font_ui, t->body, TEXT_DIM);
    }
}

/* The command bar (docs/design/rail.md #3): replaces any start menu. */
static void draw_cmdbar(struct surface *s)
{
    if (rect_empty(rect_intersect(cmdbar_outer(), s->clip)))
        return;
    struct rect c = cmdbar_rect();
    int e, dy;
    if (cmdbar_open) {
        uint64_t t = timer_ticks() - cmdbar_t0;
        int p = t >= CMDBAR_ANIM_MS ? 256 : (int)(t * 256 / CMDBAR_ANIM_MS);
        e = 256 - (256 - p) * (256 - p) / 256;
        dy = (256 - e) * 8 / 256;
    } else {
        uint64_t t = timer_ticks() - cmdbar_close_t0;
        int p = t >= CMDBAR_ANIM_MS ? 256 : (int)(t * 256 / CMDBAR_ANIM_MS);
        e = 256 - p;
        dy = 0;
    }
    c.y += dy;
    gfx_shadow(s, c.x, c.y + 4, c.w, c.h, PANEL_RADIUS, THEME_SHADOW_SIZE_POPOVER, e * THEME_SHADOW_ALPHA_POPOVER / 256);
    gfx_rrect(s, c.x, c.y, c.w, c.h, PANEL_RADIUS, PANEL_BG, e * THEME_SURFACE_OVERLAY_A / 256);
    gfx_rrect_outline(s, c.x, c.y, c.w, c.h, PANEL_RADIUS, EDGE_PANEL, e * 255 / 256);
    gfx_circle_aa(s, c.x + 20, c.y + c.h / 2, 2, ACCENT, e * 255 / 256);   /* the amber caret */
    int ty = c.y + (c.h - font_ui.line_h) / 2;
    if (cmdbar_len) {
        int tw = text_draw(s, c.x + 36, ty, &font_ui, cmdbar_query, TEXT_HI);
        if (blink_on)
            gfx_fill(s, c.x + 37 + tw, ty + 1, 1, font_ui.line_h - 1, TEXT_HI);
    } else {
        text_draw(s, c.x + 36, ty, &font_ui, T("Search Monis..."), TEXT_FAINT);
    }
    for (int k = 0; k < nresults; k++) {
        struct rect r = cmdbar_row_rect(k);
        r.y += dy;
        bool hv = hot.kind == T_CMDBAR_ROW && hot.index == k;
        if (k == cmdbar_sel || hv)
            gfx_rrect(s, r.x, r.y, r.w, r.h, ROW_RADIUS, RAISED_BG, 255);
        if (k == cmdbar_sel)
            gfx_fill(s, r.x, r.y + 4, 2, r.h - 8, ACCENT);
        const struct cmdbar_result *res = &results[k];
        int icon = res->kind == RES_APP ? apps[res->app].icon :
                   res->kind == RES_SETTINGS ? ICON_SETTINGS :
                   res->kind == RES_RUN ? ICON_TERMINAL :
                   res->kind == RES_SEARCH ? ICON_SEARCH : ICON_CALC;
        if (res->kind == RES_APP)
            draw_app_glyph(s, res->app, r.x + 12, r.y + (r.h - 20) / 2, ICON_32, TEXT_DIM, 255);
        else
            gfx_image_tint(s, r.x + 12, r.y + (r.h - 20) / 2, &icons[icon][ICON_32], TEXT_DIM, 255);
        text_draw(s, r.x + 44, r.y + (r.h - font_ui.line_h) / 2, &font_ui, res->text, TEXT_HI);
        if (res->sub[0]) {
            int sw = text_width(&font_ui_bold, res->sub);
            text_draw(s, r.x + r.w - sw - 14, r.y + (r.h - font_ui.line_h) / 2, &font_ui_bold, res->sub, ACCENT);
        }
    }
}

static const struct image *cursor_img(void)
{
    if (cursor_shape == CURSOR_WAIT)
        return &cursor_wait_frames[(timer_ticks() / 90) % 8];
    return &cursors[cursor_shape];
}

static struct rect cursor_rect(void)
{
    const struct image *c = cursor_img();
    return (struct rect){ mx - c->hx, my - c->hy, c->w, c->h };
}

static void draw_shutdown_dialog(struct surface *s)
{
    struct rect dr = shutdown_dialog_rect();
    gfx_shadow(s, dr.x, dr.y + 4, dr.w, dr.h, 14, THEME_SHADOW_SIZE_POPOVER, THEME_SHADOW_ALPHA_POPOVER);
    gfx_rrect(s, dr.x, dr.y, dr.w, dr.h, 14, THEME_SURFACE_OVERLAY, 240);
    gfx_rrect_outline(s, dr.x, dr.y, dr.w, dr.h, 14, THEME_LINE, 200);

    const char *title = shutdown_target_action == 0 ? T("Restarting Monis...") : T("Shutting down Monis...");
    int tw = text_width(&font_ui_bold, title);
    text_draw(s, dr.x + (dr.w - tw) / 2, dr.y + 28, &font_ui_bold, title, TEXT_HI);

    int remaining = 4 - (int)((timer_ticks() - shutdown_dialog_t0) / 1000);
    if (remaining < 1)
        remaining = 1;
    char msg[64];
    ksnprintf(msg, sizeof msg, shutdown_target_action == 0 ? T("Restarting in %d seconds...") : T("Shutting down in %d seconds..."), remaining);
    int mw = text_width(&font_ui, msg);
    text_draw(s, dr.x + (dr.w - mw) / 2, dr.y + 68, &font_ui, msg, TEXT_DIM);

    struct rect br = shutdown_abort_btn_rect();
    bool hover = (hot.kind == T_MENU_ACTION && hot.index == 999) || (mx >= br.x && mx < br.x + br.w && my >= br.y && my < br.y + br.h);
    gfx_rrect(s, br.x, br.y, br.w, br.h, CTRL_RADIUS, hover ? ACCENT : RAISED_BG, hover ? 255 : 220);
    gfx_rrect_outline(s, br.x, br.y, br.w, br.h, CTRL_RADIUS, hover ? ACCENT : THEME_LINE, 220);
    const char *btn_text = T("Abort");
    int bw = text_width(&font_ui_bold, btn_text);
    text_draw(s, br.x + (br.w - bw) / 2, br.y + (br.h - font_ui_bold.line_h) / 2, &font_ui_bold, btn_text, hover ? ACCENT_INK : TEXT_HI);
}

static void compose_inner(struct rect r)
{
    back->clip = r;
    if (boot.state)
        return;                         /* WP-232: the boot sequence paints its own frames */
    if (locked) {
        /* draw_lock_screen repaints everything; a partial clip (a stale damage rect
         * from the frame that was in flight when Lock was pressed) left the right
         * part of the lock screen without its dim layer and clock. */
        back->clip = (struct rect){ 0, 0, W, H };
        draw_lock_screen(back, true);
        back->clip = (struct rect){ 0, 0, W, H };
        fb_blit((struct rect){ 0, 0, W, H });
        return;
    }
    if (ws_sliding && timer_ticks() - ws_anim_t0 >= WS_ANIM_MS)
        ws_sliding = false;
    /* Fast path: dirty rect lies wholly inside the opaque interior of the topmost
     * window and no shell overlay/toast/OSD/drag covers it. Skips wallpaper copy,
     * lower windows, shadow blur, and rounded-corner masking during Firefox video/scroll. */
    if (!ws_sliding && drag_mode == DRAG_NONE && !status_open && !status_closing &&
        !cmdbar_open && !cmdbar_closing && !kmenu.open && !alttab_open &&
        !shutdown_dialog_active && !osd_on && nz > 0) {
        bool any_toast = false;
        for (int ti = 0; ti < MAX_TOASTS; ti++)
            if (toasts[ti].used) { any_toast = true; break; }
        struct gwin *tw = &wins[zorder[nz - 1]];
        if (!any_toast && shown(tw) && !tw->anim && !tw->closing &&
            (tw->kind != WIN_APP || tw->presented) &&
            (tw->fullscreen || rect_empty(rect_intersect(r, rail_rect())))) {
            int th = title_h(tw);
            int bpad = (tw->maximized || tw->fullscreen) ? 0 : (RADIUS + 1);
            int spad = (tw->maximized || tw->fullscreen) ? 0 : 1;
            struct rect opaque = {
                tw->x + spad,
                tw->y + th + (tw->borderless ? bpad : 0),
                tw->w - 2 * spad,
                tw->h - th - (tw->borderless ? 2 * bpad : bpad)
            };
            struct rect client = { tw->x, tw->y + th, tw->w, tw->h - th };
            bool full_inside = opaque.w > 0 && opaque.h > 0 &&
                r.x >= opaque.x && r.y >= opaque.y &&
                r.x + r.w <= opaque.x + opaque.w &&
                r.y + r.h <= opaque.y + opaque.h;
            bool client_only = !full_inside && opaque.w > 0 && opaque.h > 0 &&
                r.x >= client.x && r.y >= client.y &&
                r.x + r.w <= client.x + client.w &&
                r.y + r.h <= client.y + client.h;
            if (full_inside || client_only) {
                struct rect fast = full_inside ? r : rect_intersect(r, opaque);
                if (!rect_empty(fast)) {
                    int sx = fast.x - tw->x;
                    int sy = fast.y - (tw->y + th);
                    struct rect cr = cursor_rect();
                    bool need_cursor = !tw->pointer_locked && !rect_empty(rect_intersect(cr, fast));
                    if (!need_cursor) {
                        /* Zero-copy direct Write-Combining blit straight to VRAM outside the BKL! */
                        const uint32_t *spx = tw->content.px;
                        int sstride = tw->content.stride;
                        tw->present_busy++;
                        uint32_t d = bkl_drop();
                        fb_blit_src(spx, sstride, sx, sy, fast);
                        bkl_retake(d);
                        tw->present_busy--;
                        if (!tw->present_busy)
                            wakeup_exact(&tw->present_busy);
                    } else {
                        for (int y = 0; y < fast.h; y++)
                            memcpy(&back->px[(size_t)(fast.y + y) * back->stride + fast.x],
                                   &tw->content.px[(size_t)(sy + y) * tw->content.stride + sx],
                                   (size_t)fast.w * 4);
                        gfx_image(back, cr.x, cr.y, cursor_img(), 255);
                        uint32_t d = bkl_drop();
                        fb_blit(fast);
                        bkl_retake(d);
                    }
                }
                if (full_inside) {
                    back->clip = (struct rect){ 0, 0, W, H };
                    return;
                }
                bool has_top = tw->borderless && r.y < opaque.y;
                bool has_bot = r.y + r.h > opaque.y + opaque.h;
                if (!has_top && !has_bot) {
                    back->clip = (struct rect){ 0, 0, W, H };
                    return;
                }
                /* Only composite the tiny rounded-corner edge strip(s) (<= RADIUS+1 px tall). */
                if (has_top && !has_bot) {
                    r = (struct rect){ r.x, r.y, r.w, opaque.y - r.y };
                    back->clip = r;
                } else if (has_bot && !has_top) {
                    int bot_y = opaque.y + opaque.h;
                    r = (struct rect){ r.x, bot_y, r.w, (r.y + r.h) - bot_y };
                    back->clip = r;
                } else {
                    /* Both top and bottom rounded strips on a borderless window: fast-path already
                     * blitted the interior; shrink to just the bottom strip and let top refresh on
                     * next chrome update, or composite bottom now. */
                    int bot_y = opaque.y + opaque.h;
                    r = (struct rect){ r.x, bot_y, r.w, (r.y + r.h) - bot_y };
                    back->clip = r;
                }
            }
        }
    }
    if (ws_sliding) {
        int e = ws_anim_progress();
        int off = W * e / 256;
        int from_x = ws_slide_dir > 0 ? -off : off;
        int to_x   = ws_slide_dir > 0 ? W - off : off - W;
        gfx_copy(back, from_x, 0, &ws_snap[0]);
        gfx_copy(back, to_x, 0, &ws_snap[1]);
    } else {
        for (int y = r.y; y < r.y + r.h; y++)
            memcpy(&back->px[(size_t)y * back->stride + r.x], &wallpaper[(size_t)y * W + r.x], (size_t)r.w * 4);
        draw_icons(back);
        draw_clock_widget(back);
        int f = focused();
        for (int i = 0; i < nz; i++) {
            int wi = zorder[i];
            struct gwin *w = &wins[wi];
            if (!w->used || w->hidden || (w->minimized && w->anim != ANIM_MIN) || w->workspace != current_ws)
                continue;
            if (rect_empty(rect_intersect(anim_area(w), r)))
                continue;
            if (w->anim)
                draw_animated(back, wi, wi == f);
            else
                draw_window_at(back, wi, w->x, w->y, wi == f,
                               wi == f ? THEME_SHADOW_ALPHA_FOCUS : THEME_SHADOW_ALPHA_BLUR);
        }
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
    int foc_i = focused();
    bool fs_top = foc_i >= 0 && wins[foc_i].fullscreen && shown(&wins[foc_i]);
    if (!fs_top)
        draw_rail(back);
    if (status_open || status_closing)
        draw_status_sheet(back);
    if (cmdbar_open || cmdbar_closing)
        draw_cmdbar(back);
    draw_toasts(back);
    draw_osd(back);
    draw_kmenu(back);
    draw_alttab(back);
    if (shutdown_dialog_active)
        draw_shutdown_dialog(back);
    if (!(foc_i >= 0 && wins[foc_i].pointer_locked && !gui_menu_open())) {
        struct rect cr = cursor_rect();
        gfx_image(back, cr.x, cr.y, cursor_img(), 255);
    }
    back->clip = (struct rect){ 0, 0, W, H };
    fb_blit(r);
}

static void compose(struct rect r)
{
    uint64_t t0 = rdtsc();
    compose_inner(r);
    prof_frame(rdtsc() - t0, r.w * r.h);
}

/* ---- input ---- */

static struct target hit_test(int x, int y)
{
    struct target t = { T_NONE, -1, 0, 0, { 0, 0, 0, 0 } };
    if (shutdown_dialog_active) {
        struct rect br = shutdown_abort_btn_rect();
        if (rect_contains(br, x, y))
            return (struct target){ T_MENU_ACTION, 999, 0, 0, br };
        return (struct target){ T_MENU_ACTION, 998, 0, 0, shutdown_dialog_rect() };
    }
    if (kmenu.open && rect_contains(kmenu_rect(), x, y)) {
        if (kmenu.mode == KMENU_MODE_CINNAMON) {
            for (int i = 0; i < 4; i++) {
                if (rect_contains(kmenu_action_rect(i), x, y))
                    return (struct target){ T_MENU_ACTION, i, 0, 0, kmenu_action_rect(i) };
            }
            if (rect_contains(kmenu_search_rect(), x, y))
                return (struct target){ T_MENU_SEARCH, 0, 0, 0, kmenu_search_rect() };
            for (int k = 0; k < kmenu.filtered_n; k++) {
                if (rect_contains(kmenu_row_rect(k), x, y))
                    return (struct target){ T_MENU_ITEM, k, 0, 0, kmenu_row_rect(k) };
            }
        } else {
            for (int i = 0; i < kmenu.n; i++)
                if (!kmenu.it[i].sep && rect_contains(kmenu_row_rect(i), x, y))
                    return (struct target){ T_MENU_ITEM, i, 0, 0, kmenu_row_rect(i) };
        }
        return (struct target){ T_MENU, -1, 0, 0, kmenu_rect() };
    }
    if (cmdbar_open) {
        struct rect c = cmdbar_rect();
        if (rect_contains(c, x, y))
            return (struct target){ T_CMDBAR, -1, 0, 0, c };
        for (int k = 0; k < nresults; k++)
            if (rect_contains(cmdbar_row_rect(k), x, y))
                return (struct target){ T_CMDBAR_ROW, k, 0, 0, cmdbar_row_rect(k) };
    }
    if (status_open) {
        if (status_subview == STATUS_SUB_MAIN) {
            if (rect_contains(status_gear_rect(), x, y))
                return (struct target){ T_STATUS_GEAR, 0, 0, 0, status_gear_rect() };
            for (int i = 0; i < 3; i++)
                if (rect_contains(status_power_row(i), x, y))
                    return (struct target){ T_STATUS_POWER, i, 0, 0, status_power_row(i) };
            for (int i = 0; i < 3; i++) {
                if ((i == 0 || i == 1) && rect_contains(status_tile_arrow_rect(i), x, y))
                    return (struct target){ T_STATUS_TILE_ARROW, i, 0, 0, status_tile_arrow_rect(i) };
                if (rect_contains(status_tile_main_rect(i), x, y))
                    return (struct target){ T_STATUS_TILE, i, 0, 0, status_tile_main_rect(i) };
            }
            if (rect_contains(status_mute_rect(), x, y))
                return (struct target){ T_STATUS_MUTE, 0, 0, 0, status_mute_rect() };
            if (rect_contains(rect_inset(status_sound_slider(), -6), x, y))
                return (struct target){ T_STATUS_SLIDER, 0, 0, 0, status_sound_slider() };
            if (rect_contains(rect_inset(status_disp_slider(), -6), x, y))
                return (struct target){ T_STATUS_SLIDER, 1, 0, 0, status_disp_slider() };
        } else {
            if (rect_contains(status_back_rect(), x, y))
                return (struct target){ T_STATUS_BACK, 0, 0, 0, status_back_rect() };
            if (rect_contains(status_sub_toggle_rect(), x, y))
                return (struct target){ T_STATUS_SUB_TOGGLE, 0, 0, 0, status_sub_toggle_rect() };
            if (status_subview == STATUS_SUB_WIFI && qs_wifi_pw_open && rect_contains(status_pw_connect_rect(), x, y))
                return (struct target){ T_STATUS_CONNECT, 0, 0, 0, status_pw_connect_rect() };
            int n = status_subview == STATUS_SUB_WIFI ? (qs_wifi_pw_open ? 5 : 6) : 6;
            int cnt = status_subview == STATUS_SUB_WIFI ? qs_wifi_count : qs_bt_count;
            if (cnt < n) n = cnt;
            for (int i = 0; i < n; i++)
                if (rect_contains(status_list_row_rect(i), x, y))
                    return (struct target){ T_STATUS_LIST_ROW, i, 0, 0, status_list_row_rect(i) };
        }
        if (rect_contains(status_sheet_rect(), x, y))
            return (struct target){ T_STATUS_SHEET, -1, 0, 0, status_sheet_rect() };
    }
    if (rect_contains(rail_mark_rect(), x, y))
        return (struct target){ T_RAIL_MARK, 0, 0, 0, rail_mark_rect() };
    {
        int list[APP_ALL];
        int n = rail_apps(list);
        for (int k = 0; k < n; k++)
            if (rect_contains(rail_item_rect(k), x, y))
                return (struct target){ T_RAIL_APP, k, 0, 0, rail_item_rect(k) };
    }
    for (int i = 0; i < NWORKSPACES; i++)
        if (rect_contains(rect_inset(rail_ws_bar_rect(i), -6), x, y))
            return (struct target){ T_RAIL_WS, i, 0, 0, rail_ws_bar_rect(i) };
    if (rect_contains(rail_status_rect(), x, y))
        return (struct target){ T_RAIL_STATUS, 0, 0, 0, rail_status_rect() };
    if (rect_contains(rail_rect(), x, y))
        return (struct target){ T_RAIL, -1, 0, 0, rail_rect() };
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
        for (int k = 0; k < 3 && !w->borderless; k++)
            if (rect_contains(button_rect(w, k), x, y))
                return (struct target){ T_WIN, wi, parts[k], 0, button_rect(w, k) };
        if (!w->borderless && y < fr.y + TITLE_H)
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
    return t.kind == T_ICON || t.kind == T_RAIL_MARK || t.kind == T_RAIL_APP || t.kind == T_RAIL_WS ||
           t.kind == T_RAIL_STATUS || t.kind == T_CMDBAR_ROW || t.kind == T_STATUS_POWER ||
           t.kind == T_STATUS_TILE || t.kind == T_STATUS_TILE_ARROW || t.kind == T_STATUS_BACK ||
           t.kind == T_STATUS_SUB_TOGGLE || t.kind == T_STATUS_LIST_ROW || t.kind == T_STATUS_CONNECT ||
           t.kind == T_STATUS_GEAR || t.kind == T_STATUS_MUTE || t.kind == T_MENU_ITEM || t.kind == T_MENU_ACTION ||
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
    if (t.kind == T_WIN && t.part == P_CLIENT) {
        const struct gwin *w = &wins[t.index];
        if (w->kind == WIN_APP)
            return w->presented ? w->cursor : CURSOR_WAIT;
        return CURSOR_TEXT;
    }
    if (t.kind == T_CMDBAR || t.kind == T_MENU_SEARCH)
        return CURSOR_TEXT;
    if (t.kind == T_RAIL_MARK || t.kind == T_RAIL_APP || t.kind == T_RAIL_WS || t.kind == T_RAIL_STATUS ||
        t.kind == T_CMDBAR_ROW || t.kind == T_STATUS_POWER || t.kind == T_STATUS_TILE ||
        t.kind == T_STATUS_TILE_ARROW || t.kind == T_STATUS_BACK || t.kind == T_STATUS_SUB_TOGGLE ||
        t.kind == T_STATUS_LIST_ROW || t.kind == T_STATUS_CONNECT || t.kind == T_STATUS_GEAR ||
        t.kind == T_STATUS_MUTE || t.kind == T_STATUS_SLIDER || t.kind == T_MENU_ITEM || t.kind == T_MENU_ACTION ||
        (t.kind == T_WIN && (t.part == P_CLOSE || t.part == P_MAX || t.part == P_MIN)))
        return CURSOR_HAND;
    return CURSOR_ARROW;
}

/* rail icons draw their label chip to the right of their own hit rect --
 * widen the hover damage so it actually repaints. */
static struct rect hover_damage_rect(struct target t)
{
    if (t.kind == T_RAIL_APP)
        return (struct rect){ t.r.x, t.r.y - 4, t.r.w + 220, t.r.h + 8 };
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
        if (t.kind == T_MENU_ITEM && kmenu.sel != t.index) {
            kmenu.sel = t.index;
            kmenu.action_hover = -1;
            add_damage(kmenu_outer());
        } else if (t.kind == T_MENU_ACTION && kmenu.action_hover != t.index) {
            kmenu.action_hover = t.index;
            add_damage(kmenu_outer());
        } else if (kmenu.open && t.kind != T_MENU_ACTION && kmenu.action_hover >= 0) {
            kmenu.action_hover = -1;
            add_damage(kmenu_outer());
        }
        if (t.kind == T_RAIL_APP) {
            rail_hover_app = t.index;
            rail_hover_t0 = timer_ticks();
        } else {
            rail_hover_app = -1;
        }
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
    if (shutdown_dialog_active) {
        shutdown_dialog_active = false;
        add_damage((struct rect){ 0, 0, W, H });
        return;
    }
    struct target t = hit_test(mx, my);
    uint64_t now = timer_ticks();
    bool dbl = same_target(t, last_click) && now - last_click_tick < DBLCLICK_MS;
    last_click = t;
    last_click_tick = now;

    if (alttab_open)
        return;
    if (kmenu.open) {
        if (t.kind == T_MENU_ITEM) {
            if (kmenu.mode == KMENU_MODE_CINNAMON)
                kmenu_activate_cinnamon(t.index);
            else
                kmenu_activate(t.index);
        } else if (t.kind == T_MENU_ACTION) {
            kmenu_action_activate(t.index);
        } else if (t.kind == T_MENU_SEARCH) {
            /* search box clicked */
        } else if (t.kind != T_MENU) {
            kmenu_close();
        }
        return;
    }
    if (cmdbar_open && t.kind != T_CMDBAR && t.kind != T_CMDBAR_ROW) {
        set_cmdbar(false);
        return;
    }
    if (status_open && t.kind != T_RAIL_STATUS && t.kind != T_STATUS_SHEET && t.kind != T_STATUS_POWER &&
        t.kind != T_STATUS_SLIDER && t.kind != T_STATUS_TILE && t.kind != T_STATUS_TILE_ARROW &&
        t.kind != T_STATUS_BACK && t.kind != T_STATUS_SUB_TOGGLE && t.kind != T_STATUS_LIST_ROW &&
        t.kind != T_STATUS_CONNECT && t.kind != T_STATUS_GEAR && t.kind != T_STATUS_MUTE) {
        set_status(false);
    }
    if (t.kind != T_ICON && selected_icon >= 0) {
        add_damage(icon_rect(selected_icon));
        selected_icon = -1;
    }
    switch (t.kind) {
    case T_RAIL_MARK:
        kmenu_toggle();
        break;
    case T_RAIL_STATUS:
        set_status(!status_open);
        break;
    case T_RAIL_WS:
        if (t.index != current_ws)
            gui_switch_workspace(t.index > current_ws ? 1 : -1);
        break;
    case T_RAIL_APP: {
        int list[APP_ALL];
        rail_apps(list);
        int app = list[t.index];
        int wl[MAXWIN];
        int nw = app_windows(app, wl);
        if (nw == 0) {
            gui_launch(app);
        } else {
            int f = focused();
            int cur = -1;
            for (int i = 0; i < nw; i++)
                if (wl[i] == f) { cur = i; break; }
            if (cur >= 0 && !wins[wl[cur]].minimized) {
                minimize(wl[cur]);
            } else {
                int next = cur >= 0 ? (cur + 1) % nw : 0;
                restore(wl[next]);
            }
        }
        break;
    }
    case T_CMDBAR_ROW:
        cmdbar_sel = t.index;
        launch_selected();
        break;
    case T_STATUS_POWER:
        if (t.index == 0) {                      /* Lock: back to the lock screen */
            set_status(false);
            locked = true;
            persist_flush();
            audio_sound(SND_LOCK);
            add_damage((struct rect){ 0, 0, W, H });
        } else {
            power_action(t.index == 1 ? 0 : 1);  /* 1 Restart, 2 Shut down */
        }
        break;
    case T_STATUS_SLIDER:
        slider_drag = t.index;
        slider_set_from_mouse(t.index, mx);
        add_damage(status_sheet_rect());
        break;
    case T_STATUS_TILE:
        status_tile_click(t.index);
        add_damage(status_sheet_rect());
        add_damage(rail_status_rect());
        break;
    case T_STATUS_TILE_ARROW:
        status_tile_arrow_click(t.index);
        break;
    case T_STATUS_BACK:
        ui_snd(SND_CLICK);
        status_subview = STATUS_SUB_MAIN;
        qs_wifi_pw_open = false;
        qs_wifi_pw[0] = 0;
        qs_wifi_pw_len = 0;
        add_damage((struct rect){ 0, 0, W, H });
        break;
    case T_STATUS_SUB_TOGGLE:
        ui_snd(SND_CLICK);
        if (status_subview == STATUS_SUB_WIFI)
            status_wifi_toggle();
        else if (status_subview == STATUS_SUB_BT)
            status_bt_toggle();
        add_damage(status_sheet_rect());
        add_damage(rail_status_rect());
        break;
    case T_STATUS_LIST_ROW:
        status_list_row_click(t.index);
        add_damage(status_sheet_rect());
        add_damage(rail_status_rect());
        break;
    case T_STATUS_CONNECT:
        ui_snd(SND_CLICK);
        qs_wifi_connect_selected();
        add_damage(status_sheet_rect());
        add_damage(rail_status_rect());
        break;
    case T_STATUS_MUTE:
        ui_snd(SND_CLICK);
        audio_set_mute(2);
        add_damage(status_sheet_rect());
        add_damage(rail_status_rect());
        break;
    case T_STATUS_GEAR:
        ui_snd(SND_CLICK);
        set_status(false);
        gui_launch(APP_SETTINGS);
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
            push_simple(w, WEV_MOUSE_DOWN, mx - w->x, my - w->y - title_h(w));
        } else if (t.part == P_MAX || (t.part == P_TITLE && dbl)) {
            toggle_max(t.index);
        } else if (t.part == P_MIN) {
            minimize(t.index);
        } else if (t.part == P_TITLE) {
            begin_move(t.index);
        } else if (t.part == P_EDGE) {
            begin_resize(t.index, t.edges);
        }
        break;
    }
    default:
        break;
    }
}

static void release(void)
{
    if (slider_drag >= 0) {
        if (slider_drag == 0)
            audio_sound(SND_TICK);                  /* the volume-change tick, once per drag */
        slider_drag = -1;
        add_damage(status_sheet_rect());
    }
    if (capture >= 0) {
        struct gwin *w = &wins[capture];
        if (w->used && w->kind == WIN_APP)
            push_simple(w, WEV_MOUSE_UP, mx - w->x, my - w->y - title_h(w));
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
    update_hover();
}

static void rclick(void)
{
    if (alttab_open)
        return;
    if (kmenu.open)
        kmenu_close();
    if (cmdbar_open) {
        set_cmdbar(false);
        return;
    }
    struct target t = hit_test(mx, my);
    if (t.kind == T_DESKTOP || t.kind == T_ICON) {
        open_desktop_menu();
    } else if (t.kind == T_WIN && t.part == P_CLIENT && wins[t.index].kind == WIN_APP) {
        struct gwin *w = &wins[t.index];
        focus(t.index);
        push_simple(w, WEV_CONTEXT, mx - w->x, my - w->y - title_h(w));
    }
}

static void gui_mouse_raw(int dx, int dy, uint8_t buttons);

/* WP-233: a tablet reports where the pointer is, not how far it moved. */
void gui_mouse_abs(int x, int y, uint8_t buttons)
{
    gui_mouse_raw(clampi(x, 0, W - 1) - mx, clampi(y, 0, H - 1) - my, buttons);
}

void gui_cycle_mouse_sens(int dir)
{
    static const int steps[] = { 35, 65, 100, 145 };
    int best = 0, best_d = 999;
    for (int i = 0; i < 4; i++) {
        int d = steps[i] - mouse_sens;
        if (d < 0) d = -d;
        if (d < best_d) { best_d = d; best = i; }
    }
    int next = (best + (dir < 0 ? 3 : 1)) & 3;
    mouse_sens = steps[next];
    ms_acc_x = ms_acc_y = 0;
    if (active) {
        char body[32];
        ksnprintf(body, sizeof body, "Sensitivity: %d%%", mouse_sens);
        toast_snd = SND_CLICK;
        push_toast("Mouse DPI", body, ACCENT);
    }
}

void gui_mouse(int dx, int dy, uint8_t buttons)
{
    if (dx || dy) {
        ms_acc_x += dx * mouse_sens;
        ms_acc_y += dy * mouse_sens;
        dx = ms_acc_x / 100;
        dy = ms_acc_y / 100;
        ms_acc_x -= dx * 100;
        ms_acc_y -= dy * 100;
    }
    gui_mouse_raw(dx, dy, buttons);
}

static void gui_mouse_raw(int dx, int dy, uint8_t buttons)
{
    if (!active)
        return;
    bool down = buttons & 1, was_down = mbuttons & 1;
    bool rdown = buttons & 2, was_rdown = mbuttons & 2;
    bool mdown = buttons & 4, was_mdown = mbuttons & 4;
    if (boot.state)
        return;                                 /* WP-232: input waits for the boot sequence */
    if (locked) {
        mbuttons = buttons;
        if (dx || dy) {                         /* WP-273: track the pointer for the logo button */
            mx = clampi(mx + dx, 0, W - 1);
            my = clampi(my + dy, 0, H - 1);
            add_damage((struct rect){ 0, 0, W, H });
        }
        if (down && !was_down && lock_logo_hit(mx, my)) {
            locked = false;
            audio_sound(SND_UNLOCK);
            add_damage((struct rect){ 0, 0, W, H });
        }
        return;
    }
    /* Pointer-locked gaming mode (zwp_pointer_constraints_v1 / zwp_relative_pointer_v1):
     * keep cursor hidden and deliver unclamped relative deltas + button transitions directly. */
    if (!gui_menu_open()) {
        int f = focused();
        if (f >= 0 && wins[f].kind == WIN_APP && wins[f].pointer_locked) {
            struct gwin *w = &wins[f];
            uint8_t prev_b = mbuttons;
            mbuttons = buttons;
            if (dx || dy)
                push_simple(w, WEV_MOUSE_REL, dx, dy);
            if ((buttons & ~prev_b) != 0)
                push_simple(w, WEV_MOUSE_DOWN, mx - w->x, my - w->y - title_h(w));
            if ((prev_b & ~buttons) != 0)
                push_simple(w, WEV_MOUSE_UP, mx - w->x, my - w->y - title_h(w));
            return;
        }
    }
    add_damage(cursor_rect());
    mx = clampi(mx + dx, 0, W - 1);
    my = clampi(my + dy, 0, H - 1);
    mbuttons = buttons;

    if (drag_mode == DRAG_MOVE && down) {
        struct gwin *w = &wins[drag_win];
        add_damage(win_outer(w));
        int rw = rail_w();
        w->x = clampi(mx - drag_dx, rw, W - 60);   /* windows never go under the rail */
        w->y = clampi(my - drag_dy, 0, H - TITLE_H);
        add_damage(win_outer(w));
        int side = 0;
        if (my <= SNAP_MARGIN)
            side = 3;
        else if (mx <= rw + SNAP_MARGIN)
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
    } else if (slider_drag >= 0 && down) {
        slider_set_from_mouse(slider_drag, mx);
        if (slider_drag == 0)
            add_damage(status_sheet_rect());
    } else if (drag_mode == DRAG_RESIZE && down) {
        struct rect r = drag_start;
        int ddx = mx - drag_mx, ddy = my - drag_my;
        int MINW = wins[drag_win].min_w ? MAX(MIN_W, wins[drag_win].min_w) : MIN_W;
        int MINH = wins[drag_win].min_h ? MAX(MIN_H, wins[drag_win].min_h + title_h(&wins[drag_win])) : MIN_H;
        if (drag_edges & EDGE_L) { r.x += ddx; r.w -= ddx; if (r.w < MINW) { r.x -= MINW - r.w; r.w = MINW; } }
        if (drag_edges & EDGE_R) { r.w += ddx; if (r.w < MINW) r.w = MINW; }
        if (drag_edges & EDGE_T) { r.y += ddy; r.h -= ddy; if (r.h < MINH) { r.y -= MINH - r.h; r.h = MINH; } }
        if (drag_edges & EDGE_B) { r.h += ddy; if (r.h < MINH) r.h = MINH; }
        if (r.y < 0) { r.h += r.y; r.y = 0; }
        add_damage(rect_inset(drag_rect, -2));
        drag_rect = r;
        add_damage(rect_inset(drag_rect, -2));
    }
    if (drag_mode == DRAG_NONE) {
        update_hover();
        int aw = capture >= 0 ? capture : ((hot.kind == T_WIN && hot.part == P_CLIENT) ? hot.index : -1);
        if ((dx || dy) && aw >= 0 && wins[aw].kind == WIN_APP)
            push_simple(&wins[aw], WEV_MOUSE_MOVE, mx - wins[aw].x, my - wins[aw].y - title_h(&wins[aw]));
    }
    add_damage(cursor_rect());
    if (down && !was_down)
        click();
    else if (!down && was_down)
        release();
    if (rdown && !was_rdown)
        rclick();
    else if (!rdown && was_rdown) {
        struct target t = hit_test(mx, my);
        if (t.kind == T_WIN && t.part == P_CLIENT && wins[t.index].kind == WIN_APP && wins[t.index].raw_keys)
            push_simple(&wins[t.index], WEV_MOUSE_UP, mx - wins[t.index].x, my - wins[t.index].y - title_h(&wins[t.index]));
    }
    if (mdown && !was_mdown && !cmdbar_open && !alttab_open) {
        struct target t = hit_test(mx, my);
        if (t.kind == T_WIN && t.part == P_CLIENT && wins[t.index].kind == WIN_APP) {
            focus(t.index);
            push_simple(&wins[t.index], WEV_MIDDLE, mx - wins[t.index].x, my - wins[t.index].y - title_h(&wins[t.index]));
        }
    } else if (!mdown && was_mdown) {
        struct target t = hit_test(mx, my);
        if (t.kind == T_WIN && t.part == P_CLIENT && wins[t.index].kind == WIN_APP && wins[t.index].raw_keys)
            push_simple(&wins[t.index], WEV_MOUSE_UP, mx - wins[t.index].x, my - wins[t.index].y - title_h(&wins[t.index]));
    }
}

/* ---- the frame clock ---- */

void gui_tick(void)
{
    if (!active)
        return;
    uint64_t now = timer_ticks();
    static uint64_t last_bat_tick;
    static struct battery_info last_bat_ui;
    if (now - last_bat_tick >= 2000) {
        last_bat_tick = now;
        struct battery_info cur_bat;
        power_battery_info(&cur_bat);
        if (cur_bat.present != last_bat_ui.present ||
            cur_bat.charging != last_bat_ui.charging ||
            cur_bat.percent != last_bat_ui.percent) {
            last_bat_ui = cur_bat;
            add_damage(rail_status_rect());
            if (status_open)
                add_damage(status_sheet_rect());
        }
        int tc = cpu_temp_c();
        char tbuf[48];
        int tlen = tc >= 0 ? ksnprintf(tbuf, sizeof tbuf, "CPU Temp: %d C\n", tc)
                           : ksnprintf(tbuf, sizeof tbuf, "CPU Temp: N/A\n");
        vfs_write_file("/proc/thermal", tbuf, (size_t)tlen);
    }
    uint64_t minute = rtc_now() / 60;
    if (minute != last_minute) {
        last_minute = minute;
        add_damage(locked ? (struct rect){ 0, 0, W, H } : rail_status_rect());
        if (show_clock && !locked)
            add_damage(clock_rect());
    }
    if (screenshot_pending)
        do_save_screenshot();
    if (boot.state) {
        boot_step(now);
        return;
    }
    if (locked) {
        if (damaged) {
            damaged = false;
            need_render = false;
            ndmg = 0;
            compose((struct rect){ 0, 0, W, H });
        }
        return;
    }
    if (now - last_blink >= BLINK_MS) {
        last_blink = now;
        blink_on = !blink_on;
        int f = focused();
        if (f >= 0)
            mark_cursor(&wins[f]);
        if (cmdbar_open && cmdbar_len)
            add_damage(cmdbar_rect());
    }
    bool animating = false;
    if (shutdown_dialog_active) {
        if (now - shutdown_dialog_t0 >= 4000) {
            shutdown_dialog_active = false;
            power_action_execute(shutdown_target_action);
            return;
        } else {
            animating = true;
            add_damage(shutdown_dialog_rect());
        }
    }
    if (cursor_shape == CURSOR_WAIT) {
        animating = true;
        add_damage(cursor_rect());
    }
    if (alttab_open && now - alttab_t0 < AT_ANIM_MS + FRAME_MS) {
        animating = true;
        add_damage(alttab_outer());
    }
    if (kmenu.open && now - kmenu.t0 < KMENU_ANIM_MS + FRAME_MS) {
        animating = true;
        add_damage(kmenu_outer());
    }
    for (int i = 0; i < MAXWIN; i++)
        if (wins[i].used && wins[i].anim) {
            animating = true;
            add_damage(anim_area(&wins[i]));
        }
    if (ws_sliding) {
        animating = true;
        add_damage((struct rect){ 0, 0, W, H });
    }
    if (cmdbar_open && now - cmdbar_t0 < CMDBAR_ANIM_MS + FRAME_MS) {
        animating = true;
        add_damage(cmdbar_outer());
    }
    if (cmdbar_closing) {
        if (now - cmdbar_close_t0 >= CMDBAR_ANIM_MS)
            cmdbar_closing = false;
        else
            animating = true;
        add_damage(cmdbar_outer());
    }
    if (status_open && status_subview != STATUS_SUB_MAIN) {
        static uint64_t last_qs_poll;
        if (now - last_qs_poll >= 1000) {
            last_qs_poll = now;
            if (status_subview == STATUS_SUB_WIFI)
                qs_wifi_refresh(true);
            else if (status_subview == STATUS_SUB_BT)
                qs_bt_refresh(true);
            add_damage(status_sheet_rect());
        }
    }
    if (status_open && now - status_t0 < CMDBAR_ANIM_MS + FRAME_MS) {
        animating = true;
        add_damage((struct rect){ 0, 0, W, H });
    }
    if (status_closing) {
        if (now - status_close_t0 >= CMDBAR_ANIM_MS)
            status_closing = false;
        else
            animating = true;
        add_damage((struct rect){ 0, 0, W, H });
    }
    if (status_hint[0]) {
        if (timer_ticks() - status_hint_t0 < STATUS_HINT_MS + FRAME_MS) {
            animating = true;
            add_damage(rect_inset(status_sheet_rect(), -48));
        } else {
            status_hint[0] = 0;
        }
    }
    if (osd_on) {
        animating = true;
        add_damage(osd_damage());
        if (now - osd_t0 >= OSD_MS)
            osd_on = false;
    }
    for (int i = 0; i < MAX_TOASTS; i++) {
        struct toast *t = &toasts[i];
        if (!t->used)
            continue;
        animating = true;
        add_damage(toast_damage_rect());
        if (!t->closing && now - t->t0 >= TOAST_AUTO_MS) {
            t->closing = true;
            t->close_t0 = now;
        } else if (t->closing && now - t->close_t0 >= TOAST_ANIM_MS) {
            t->used = false;
        }
    }
    if (rail_hover_app >= 0 && now - rail_hover_t0 < HOVER_LABEL_MS + FRAME_MS) {
        animating = true;
        add_damage(hover_damage_rect((struct target){ T_RAIL_APP, rail_hover_app, 0, 0, rail_item_rect(rail_hover_app) }));
    }
    if (fb_direct_busy)
        return;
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
        struct rect list[MAXDMG];
        int cnt = ndmg;
        for (int i = 0; i < cnt; i++)
            list[i] = dmg[i];
        damaged = false;
        ndmg = 0;
        for (int i = 0; i < cnt; i++)
            compose(list[i]);
    }
    need_render = false;
}

/* WP-232: the first frame of the LumOS boot sequence, shown from the moment the framebuffer is up:
 * pure black with the full logo core (maroon + white) centred, box = 160/300 of the screen height.
 * The timeline itself (chime, dots, fly) starts in gui_init() once audio is ready. permille is
 * ignored; the call is kept so the boot code can report progress without drawing anything. */
void gui_bootscreen(int permille)
{
    (void)permille;
    struct surface *b = fb_backbuffer();
    extern bool cmdline_has(const char *word);
    if (!b || active || boot.painted || cmdline_has("pcidiag"))   /* WP-295: the diagnostic needs the text console */
        return;
    boot.painted = true;
    gfx_fill(b, 0, 0, b->w, b->h, 0x000000);
    int size8 = b->h * 160 / 300 * 8;
    gfx_lumos_logo(b, b->w * 4, b->h * 4, size8, 256, NULL, 0, 255);
    console_suspend();
    fb_blit((struct rect){ 0, 0, b->w, b->h });
}

void gui_init(void)
{
    back = fb_backbuffer();
    if (!back)
        return;
    fb_bench();                          /* WP-242: the back buffer still holds the boot frame, so this is invisible */
    fb_set_brightness(brightness_level);
    W = back->w;
    H = back->h;
    wallpaper = kmalloc((size_t)W * H * 4);
    if (!wallpaper)
        return;
    apps[APP_FIREFOX].cimg = app_icon_find("firefox");
    apps[APP_MINECRAFT].cimg = app_icon_find("prismlauncher");
    build_wallpaper();
    mx = rail_w() + 40;
    my = H / 2;
    drag_win = -1;
    hot.kind = T_NONE;
    cmdbar_refresh();
    active = true;
    locked = false;                                 /* WP-232: boot straight to the desktop; Lock still shows the lock screen */
    console_suspend();
    add_damage((struct rect){ 0, 0, W, H });
    audio_startup_arm();                            /* the startup sound, once saved settings applied */
    if (boot.painted) {                             /* WP-232: the boot sequence runs on the lock screen */
        boot.state = 1;
        boot.wait_t0 = timer_ticks();
    }
    gui_start_compositor();
}

/* WP-313: Preemptible kernel compositor thread */
struct task *kcompositor_task = NULL;

static void gui_drain_launches(void)
{
    while (launch_qh != launch_qt) {
        struct pending_launch item = launch_q[launch_qh];
        launch_qh = (launch_qh + 1) % LAUNCH_Q_SIZE;
        if (item.is_term)
            launch_terminal_cmd_now(item.arg);
        else
            launch_app_now(item.app, item.has_arg ? item.arg : NULL);
    }
}

static int gui_thread_worker(void *arg)
{
    (void)arg;
    for (;;) {
        gui_drain_launches();
        gui_tick();
        if (launch_qh != launch_qt)
            continue;
        uint64_t now_t = timer_ticks();
        uint64_t next_t = last_frame + FRAME_MS;
        current->wake_tick = next_t > now_t ? next_t : now_t + 1;    /* exact 60 FPS cadence, wakes immediately on launch/present */
        sleep_on(&gui_launch_chan);
        current->wake_tick = 0;
    }
    return 0;
}

void gui_start_compositor(void)
{
    if (!kcompositor_task && active) {
        kcompositor_task = kthread_create(gui_thread_worker, NULL, "kcompositor");
    }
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
    bool bl = (d->flags & WIN_BORDERLESS) != 0;
    int cw = clampi(d->w, 120, W - 40), ch = clampi(d->h, 80, H - (bl ? 0 : TITLE_H) - 20);
    uint32_t *px = kmalloc((size_t)cw * ch * 4);
    if (!px)
        return -ENOMEM;
    struct gwin *w = &wins[wi];
    memset(w, 0, sizeof *w);
    w->content = (struct surface){ px, cw, ch, cw, { 0, 0, cw, ch } };
    gfx_fill(&w->content, 0, 0, cw, ch, THEME_SURFACE_WINDOW);
    w->used = true;
    w->kind = WIN_APP;
    w->owner_pid = current->pid;
    w->flags = d->flags;
    w->borderless = bl;
    w->icon = (d->icon >= 0 && d->icon < ICON_COUNT) ? d->icon : ICON_APP;
    w->app = APP_LINUX;                        /* best-effort: match the built-in app by its icon */
    for (int i = 0; i < APP_COUNT; i++)
        if (apps[i].icon == w->icon) { w->app = i; break; }
    w->workspace = current_ws;
    strlcpy(w->title, d->title, sizeof w->title);
    if (strstr(w->title, "Minecraft"))
        w->app = APP_MINECRAFT;
    w->w = cw;
    w->h = ch + title_h(w);
    int rw = rail_w();
    if (w->app == APP_MINECRAFT) {
        w->x = clampi(rw + (W - rw - w->w) / 2, rw, MAX(rw, W - w->w));
        w->y = clampi((H - w->h) / 2, 0, MAX(0, H - w->h));
    } else {
        int n = cascade++ % 6;
        w->x = clampi(rw + (W - rw - w->w) / 2 - 60 + n * 30, rw, MAX(rw, W - w->w));
        w->y = clampi((H - w->h) / 2 - 40 + n * 30, 0, MAX(0, H - w->h));
    }
    zorder[nz++] = wi;
    focus(wi);
    start_anim(w, ANIM_OPEN);
    add_damage(rail_rect());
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
    int sf = (w->scale_factor == 2 || w->scale_factor == 3) ? w->scale_factor : 1;
    int cw_lim = sf > 1 ? (w->content.w + sf - 1) / sf : w->content.w;
    int ch_lim = sf > 1 ? (w->content.h + sf - 1) / sf : w->content.h;
    struct rect r = rect_intersect((struct rect){ b->x, b->y, b->w, b->h },
                                   (struct rect){ 0, 0, cw_lim, ch_lim });
    if (rect_empty(r))
        return 0;
    /* Always update w->content.px so toggling pointer_locked (e.g. pressing Esc in Minecraft)
     * never exposes a stale/black backing buffer for a frame. */
    uint32_t *dst = w->content.px;
    int dstride = w->content.stride;
    int dw = w->content.w, dh = w->content.h;
    w->present_busy++;
    uint32_t d = bkl_drop();
    if (sf > 1) {
        for (int y = r.y; y < r.y + r.h; y++) {
            int dy = y * sf;
            if (dy >= dh) break;
            const uint32_t *sp = b->pixels + (size_t)y * b->stride + r.x;
            uint32_t *dp0 = &dst[(size_t)dy * dstride + r.x * sf];
            int sw = r.w;
            if (r.x * sf + sw * sf > dw) sw = (dw - r.x * sf) / sf;
            if (sf == 2) {
                uint64_t *d64 = (uint64_t *)dp0;
                for (int i = 0; i < sw; i++) {
                    uint64_t c = sp[i];
                    d64[i] = c | (c << 32);
                }
            } else {
                uint32_t *dp = dp0;
                for (int i = 0; i < sw; i++) {
                    uint32_t c = sp[i];
                    dp[0] = c; dp[1] = c; dp[2] = c;
                    dp += 3;
                }
            }
            for (int k = 1; k < sf && dy + k < dh; k++)
                memcpy(&dst[(size_t)(dy + k) * dstride + r.x * sf], dp0, (size_t)sw * (size_t)sf * 4);
        }
    } else {
        for (int y = r.y; y < r.y + r.h; y++)
            memcpy(&dst[(size_t)y * dstride + r.x], b->pixels + (size_t)y * b->stride + r.x, (size_t)r.w * 4);
    }
    bkl_retake(d);
    w->present_busy--;
    if (!w->present_busy)
        wakeup_exact(&w->present_busy);
    w = app_win(id);
    if (!w)
        return -EBADF;
    if (!w->presented && hot.kind == T_WIN && hot.index == id - 1 && hot.part == P_CLIENT) {
        add_damage(cursor_rect());
        cursor_shape = w->cursor;
        add_damage(cursor_rect());
    }
    w->presented = true;
    if (shown(w)) {
        add_damage((struct rect){ w->x + r.x * sf, w->y + title_h(w) + r.y * sf, r.w * sf, r.h * sf });
        if (kcompositor_task && timer_ticks() - last_frame >= FRAME_MS)
            wakeup_exact(&gui_launch_chan);
    }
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
    add_damage(rail_rect());
}

/* WP-291: the language changed. Window titles that are just the app name are re-translated,
 * every GUI program gets a same-size WEV_RESIZE so it redraws in the new language, and the
 * whole screen is repainted. */
void gui_lang_changed(void)
{
    if (!active)
        return;
    for (int i = 0; i < MAXWIN; i++) {
        struct gwin *w = &wins[i];
        if (!w->used)
            continue;
        if (w->app >= 0 && w->app < APP_ALL && apps[w->app].name &&
            (!strcmp(w->title, apps[w->app].name) ||
             !strcmp(w->title, i18n_tr_lang(LANG_TR, apps[w->app].name))))
            strlcpy(w->title, T(apps[w->app].name), sizeof w->title);
        if (w->kind == WIN_APP && w->presented) {
            struct win_event ev;
            memset(&ev, 0, sizeof ev);
            ev.type = WEV_RESIZE;
            ev.w = w->content.w;
            ev.h = w->content.h;
            ev.buttons = (w->maximized ? WSTATE_MAXIMIZED : 0) | (w->snapped == 1 ? WSTATE_TILED_L : 0) |
                         (w->snapped == 2 ? WSTATE_TILED_R : 0);
            push_event(w, &ev);
        }
    }
    add_damage((struct rect){ 0, 0, W, H });
}

int gui_app_ctl(int id, int op, uint64_t arg)
{
    if (!active)
        return -ENODEV;
    if (op == WINCTL_WALLPAPER) {
        if (arg >= WALLPAPER_COUNT)
            return -EINVAL;
        if ((int)arg == wallpaper_preset && wallpaper)
            return 0;
        int rw = W, rh = H, preset = (int)arg;
        uint32_t *tmp = kmalloc((size_t)rw * rh * 4);
        if (tmp) {
            uint32_t d = bkl_drop();
            wallpaper_render(tmp, rw, rh, preset);
            bkl_retake(d);
            if (!active || W != rw || H != rh) {
                kfree(tmp);
                return active ? 0 : -ENODEV;
            }
            if (wallpaper)
                kfree(wallpaper);
            wallpaper = tmp;
            wallpaper_preset = preset;
        } else {
            wallpaper_preset = preset;
            build_wallpaper();
        }
        add_damage((struct rect){ 0, 0, W, H });
        return 0;
    }
    if (op == WINCTL_LANG) {
        i18n_set((int)arg);
        return 0;
    }
    if (op == WINCTL_DATE_FORMAT) {
        if (arg > 2)
            return -EINVAL;
        gui_set_date_format((int)arg);
        return 0;
    }
    if (op == WINCTL_SCREEN)
        return (W << 16) | H;
    if (op == WINCTL_SET_RESOLUTION) {
        int nw = (int)(arg >> 16) & 0xFFFF;
        int nh = (int)arg & 0xFFFF;
        if (nw < 640 || nh < 480 || nw > 3840 || nh > 2160)
            return -EINVAL;
        if (nw == W && nh == H)
            return 0;
        uint32_t *new_wp = kmalloc((size_t)nw * nh * 4);
        if (!new_wp)
            return -ENOMEM;
        int preset = wallpaper_preset;
        uint32_t d = bkl_drop();
        wallpaper_render(new_wp, nw, nh, preset);
        bkl_retake(d);
        if (!active) {
            kfree(new_wp);
            return -ENODEV;
        }
        if (fb_set_resolution(nw, nh) < 0) {
            kfree(new_wp);
            return -EIO;
        }
        if (wallpaper)
            kfree(wallpaper);
        wallpaper = new_wp;
        back = fb_backbuffer();
        W = back->w;
        H = back->h;
        mx = clampi(mx, 0, W - 1);
        my = clampi(my, 0, H - 1);
        if (W != nw || H != nh || wallpaper_preset != preset)
            build_wallpaper();
        int rw = rail_w();
        for (int i = 0; i < MAXWIN; i++) {
            struct gwin *win = &wins[i];
            if (!win->used)
                continue;
            if (win->x + win->w > W)
                win->x = MAX(rw, W - win->w);
            if (win->y + win->h > H)
                win->y = MAX(0, H - win->h);
        }
        add_damage((struct rect){ 0, 0, W, H });
        return 0;
    }
    if (op == WINCTL_SHOW_CLOCK) {
        show_clock = arg != 0;
        add_damage((struct rect){ 0, 0, W, H });
        return 0;
    }
    if (op == WINCTL_SHOW_ICONS) {
        show_desktop_icons = arg != 0;
        add_damage((struct rect){ 0, 0, W, H });
        return 0;
    }
    if (op == WINCTL_BRIGHTNESS) {
        if (arg == 0)
            return brightness_level;
        if (arg < 200) arg = 200;
        if (arg > 1000) arg = 1000;
        brightness_level = (int)arg;
        fb_set_brightness(brightness_level);
        add_damage((struct rect){ 0, 0, W, H });
        return brightness_level;
    }
    if (op == WINCTL_MOUSE_SENS) {
        if (arg == 0)
            return mouse_sens;
        if (arg < 20) arg = 20;
        if (arg > 200) arg = 200;
        mouse_sens = (int)arg;
        ms_acc_x = ms_acc_y = 0;
        return mouse_sens;
    }
    if (op == WINCTL_NIGHT_LIGHT) {
        if (arg == 2)
            return fb_get_night_light() ? 1 : 0;
        fb_set_night_light(arg != 0);
        add_damage((struct rect){ 0, 0, W, H });
        fb_blit((struct rect){ 0, 0, W, H });
        return fb_get_night_light() ? 1 : 0;
    }
    if (op == WINCTL_NOTIFY) {
        const struct win_notify *n = (const struct win_notify *)arg;
        /* WP-293: the toast sound follows the level the caller gave (0 = plain notification) */
        static const int level_snd[] = { SND_NOTIFY, SND_INFO, SND_WARNING, SND_ERROR, SND_COMPLETE };
        toast_snd = n->level < ARRAY_SIZE(level_snd) ? level_snd[n->level] : SND_NOTIFY;
        /* docs/design/rail.md #5: "the app accent comes from the calling
         * app's accent". A GUI program's own WIN_APP window (if it has one)
         * tells us which app it is; a plain CLI tool running in a terminal
         * (e.g. user/bin/notify.c) has none, so fall back to the Terminal
         * accent since that's the app the notification visually comes from. */
        uint32_t accent = ACCENT_TERMINAL;
        for (int i = 0; i < MAXWIN; i++)
            if (wins[i].used && wins[i].kind == WIN_APP && wins[i].owner_pid == current->pid) {
                int a = wins[i].app;
                accent = apps[a >= 0 && a < APP_ALL ? a : APP_TERMINAL].accent;
                break;
            }
        push_toast(n->title, n->body, accent);
        return 0;
    }
    struct gwin *w = app_win(id);
    if (!w)
        return -EBADF;
    switch (op) {
    case WINCTL_SET_TITLE:
        strlcpy(w->title, (const char *)arg, sizeof w->title);
        if (!w->appid[0] && strstr(w->title, "Minecraft"))
            set_appid(w, "minecraft");
        add_damage((struct rect){ w->x, w->y, w->w, TITLE_H });
        add_damage(rail_rect());
        return 0;
    case WINCTL_CLOSE:
        app_close(id - 1);
        return 0;
    case WINCTL_CURSOR:
        if (arg >= CURSOR_COUNT)
            return -EINVAL;
        w->cursor = (int)arg;
        if (hot.kind == T_WIN && hot.index == id - 1 && hot.part == P_CLIENT && w->presented && (int)arg != cursor_shape) {
            add_damage(cursor_rect());
            cursor_shape = (int)arg;
            add_damage(cursor_rect());
        }
        return 0;
    case WINCTL_SET_MIN:
        w->min_w = (int)(arg >> 16) & 0xFFFF;
        w->min_h = (int)arg & 0xFFFF;
        return 0;
    case WINCTL_SET_APP_ID:
        set_appid(w, (const char *)arg);
        return 0;
    case WINCTL_BORDERLESS:
        set_borderless(id - 1, arg != 0);
        return 0;
    case WINCTL_SCALE2X:
        w->scale_factor = (arg == 2 || arg == 3) ? (int)arg : (arg ? 2 : 1);
        return 0;
    case WINCTL_MOVE:
    case WINCTL_RESIZE:
        /* client-initiated drag (xdg_toplevel.move / .resize): only while the left button is held */
        if (!(mbuttons & 1) || drag_mode != DRAG_NONE || w->minimized || !resizable(w))
            return -EINVAL;
        if (capture == id - 1) {
            push_simple(w, WEV_MOUSE_UP, mx - w->x, my - w->y - title_h(w));
            capture = -1;
        }
        if (op == WINCTL_MOVE) {
            begin_move(id - 1);
        } else if (arg & 15) {
            if (w->maximized)
                return -EINVAL;
            begin_resize(id - 1, (int)arg & 15);
        }
        return 0;
    case WINCTL_MAXIMIZE:
        if (!resizable(w))
            return -EINVAL;
        if ((arg != 0) != w->maximized)
            toggle_max(id - 1);
        else
            push_state_event(w);              /* nothing to do: still answer the client's request */
        return 0;
    case WINCTL_MINIMIZE:
        if (!w->minimized)
            minimize(id - 1);
        return 0;
    case WINCTL_POINTER_LOCK:
        w->pointer_locked = (arg != 0);
        add_damage(cursor_rect());
        return 0;
    case WINCTL_RAW_KEYS:
        w->raw_keys = (arg != 0);
        return 0;
    case WINCTL_FULLSCREEN:
        if (arg != 0 && !w->fullscreen) {
            w->fs_x = w->x; w->fs_y = w->y; w->fs_w = w->w; w->fs_h = w->h;
            w->fs_borderless = w->borderless;
            w->fullscreen = true;
            w->borderless = true;
            w->maximized = false;
            set_geometry(id - 1, 0, 0, W, H);
            add_damage((struct rect){ 0, 0, W, H });
        } else if (arg == 0 && w->fullscreen) {
            w->fullscreen = false;
            w->borderless = w->fs_borderless;
            set_geometry(id - 1, w->fs_x, w->fs_y, w->fs_w, w->fs_h);
            add_damage((struct rect){ 0, 0, W, H });
        } else {
            push_state_event(w);
        }
        return 0;
    }
    return -EINVAL;
}

void gui_process_exit(int pid)
{
    if (!active)
        return;
    if (pid > 0 && pid == firefox_pid) {
        firefox_pid = 0;
        if (!firefox_mapped) {
            toast_snd = SND_ERROR;
            push_toast("Firefox", T("Firefox exited before opening a window"), ACCENT_BROWSER);
        }
    }
    for (int i = 0; i < MAXWIN; i++)
        if (wins[i].used && wins[i].kind == WIN_APP && wins[i].owner_pid == pid)
            app_close(i);
}

void gui_notify_sound(const char *title, const char *body, uint32_t accent, int snd)
{
    if (!active)
        return;
    toast_snd = snd;
    push_toast(title, body, accent);
}

void gui_notify(const char *title, const char *body, uint32_t accent)
{
    gui_notify_sound(title, body, accent, SND_NOTIFY);
}

bool gui_app_raw_key(int evdev_code, bool pressed, uint32_t mods)
{
    if (!active || boot.state || locked || gui_menu_open())
        return false;
    int f = focused();
    if (f < 0 || wins[f].kind != WIN_APP || !wins[f].raw_keys)
        return false;
    struct win_event ev;
    memset(&ev, 0, sizeof ev);
    ev.type = WEV_RAW_KEY;
    ev.key = evdev_code;
    ev.buttons = pressed ? 1u : 0u;
    ev.layout = (uint32_t)keyboard_get_keymap();
    ev.mods = mods;
    push_event(&wins[f], &ev);
    return true;
}

void gui_app_key(int key, uint32_t mods)
{
    if (boot.state)
        return;
    if (locked) {
        if (key == '\n' || key == '\r' || key == ' ') {
            locked = false;
            audio_sound(SND_UNLOCK);
            add_damage((struct rect){ 0, 0, W, H });
        }
        return;
    }
    int f = focused();
    if (f < 0 || wins[f].kind != WIN_APP || wins[f].raw_keys)
        return;
    struct win_event ev;
    memset(&ev, 0, sizeof ev);
    ev.type = WEV_KEY;
    ev.key = key;
    ev.cp = (key > 0 && key < 0x100) ? (uint32_t)key : 0;
    ev.layout = (uint32_t)keyboard_get_keymap();
    ev.mods = mods;
    push_event(&wins[f], &ev);
}

/* WP-290: a typed character as a Unicode code point. `key` carries it for ASCII (old apps) and is 0
 * for everything else, so apps that only know bytes ignore characters they cannot draw. */
void gui_app_char(uint32_t cp, uint32_t mods)
{
    if (boot.state)
        return;
    if (locked) {
        gui_app_key((int)cp, mods);
        return;
    }
    int f = focused();
    if (f < 0 || wins[f].kind != WIN_APP || wins[f].raw_keys)
        return;
    struct win_event ev;
    memset(&ev, 0, sizeof ev);
    ev.type = WEV_KEY;
    ev.key = cp < 0x80 ? (int)cp : 0;
    ev.cp = cp;
    ev.layout = (uint32_t)keyboard_get_keymap();
    ev.mods = mods;
    push_event(&wins[f], &ev);
}

void gui_app_seq(const char *seq, uint32_t mods)
{
    static const struct { const char *s; int key; } map[] = {
        { "\x1b[A", WK_UP }, { "\x1b[B", WK_DOWN }, { "\x1b[C", WK_RIGHT }, { "\x1b[D", WK_LEFT },
        { "\x1b[H", WK_HOME }, { "\x1b[F", WK_END }, { "\x1b[5~", WK_PGUP }, { "\x1b[6~", WK_PGDN },
        { "\x1b[3~", WK_DELETE }, { "\x1b[2~", WK_INSERT },
        { "\x1bOQ", WK_F2 }, { "\x1b[15~", WK_F5 },
    };
    for (size_t i = 0; i < ARRAY_SIZE(map); i++)
        if (!strcmp(seq, map[i].s)) {
            gui_app_key(map[i].key, mods);
            return;
        }
}

void gui_wheel(int dz)
{
    if (!active)
        return;
    struct gwin *w = NULL;
    int f = focused();
    if (!gui_menu_open() && f >= 0 && wins[f].used && !wins[f].closing &&
        wins[f].kind == WIN_APP && wins[f].pointer_locked) {
        w = &wins[f];
    } else if (hot.kind == T_WIN) {
        w = &wins[hot.index];
    }
    if (!w || !w->used || w->closing)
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
