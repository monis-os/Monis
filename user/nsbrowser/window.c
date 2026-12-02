#include <stdbool.h>
#include <stdint.h>
#include "utils/errors.h"
/* gui_window_table + browser chrome: tab strip, toolbar, address bar,
 * status line -- drawn with libgui's immediate mode toolkit (ui_*).
 * All tabs (browser_window + gui_window pairs) live inside ONE Monis OS
 * window (g_win); only the active tab is redrawn/scrolled/clicked into,
 * background tabs keep loading via the normal schedule/fetch machinery
 * which runs regardless of which tab is on screen.
 *
 * Layout, top to bottom:
 *   tab strip (title + close x per tab, "+")            TABSTRIP_H px
 *   toolbar (back, forward, reload/stop, home, url)      TOOLBAR_H px
 *   page area (browser content, scrolled)                fills the middle
 *   vertical scrollbar                                   along the right edge
 *   status line                                          STATUS_H px
 *
 * NetSurf's "struct rect" (x0,y0,x1,y1) and Monis's "struct rect" (x,y,w,h)
 * are two different, incompatibly-laid-out types that happen to share a
 * tag name; gui_shim.h renames Monis's to "struct monis_rect" for this
 * file so both can be used without collision (see gui_shim.h).
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <math.h>
#include "netsurf/window.h"
#include "netsurf/browser_window.h"
#include "netsurf/mouse.h"
#include "netsurf/keypress.h"
#include "netsurf/plotters.h"
#include "utils/nsurl.h"
#include "desktop/browser_history.h"
#include "gui_shim.h"

extern struct surface *ns_plot_surface;
extern struct plotter_table ns_plotters;

#define TABSTRIP_H  32
#define TOOLBAR_H   40
#define STATUS_H    20
#define SCROLLBAR_W 14
#define BTN_W       28
#define BTN_H       28
#define MAX_TABS    10
#define TAB_MAXW    220
#define TAB_MINW    90
#define TAB_PLUSW   30
#define NEWTAB_URL  "file:///usr/share/netsurf/newtab.html"
/* Google answers a non-JS browser with a "click here" interstitial; Bing and
 * Brave were still loading their JS-built results after 12s in testing.
 * DuckDuckGo's static HTML endpoint renders full, readable results with no
 * JS -- verified in QEMU. Keep the engine choice here; newtab.html mirrors
 * it in its form action + placeholder text. */
#define SEARCH_ENGINE_NAME "DuckDuckGo"
#define SEARCH_URL_BASE    "https://html.duckduckgo.com/html/?q="

#define ID_ADDRESS 1
#define ID_BACK    10
#define ID_FWD     11
#define ID_RELOAD  12
#define ID_HOME    13

struct gui_window {
    struct browser_window *bw;
    char title[160];
    char url_buf[512];
    char status[256];
    int scrollx, scrolly;
    int content_w, content_h;
    bool throbbing;
    int64_t load_t0;
    uint8_t press_buttons; /* buttons bitmask latched at WEV_MOUSE_DOWN, since the
                             * kernel's WEV_MOUSE_UP carries the POST-release button
                             * state (always 0) in ev->buttons, not which button was
                             * released -- see kernel/gui/gui.c release()/push_simple(). */
    /* caret, as reported by the core via place_caret/remove_caret */
    bool caret_on;
    int caret_x, caret_y, caret_h;
};

static struct window g_win;
static bool g_win_open;
static struct ui ui;

static struct gui_window *g_tabs[MAX_TABS];
static int g_ntabs;
static int g_active = -1;

static bool addr_fresh; /* address bar just focused: next keystroke replaces all text */

static int64_t uptime_ms(void); /* fwd decl, defined below using a static counter */

static struct gui_window *active(void)
{
    return (g_active >= 0 && g_active < g_ntabs) ? g_tabs[g_active] : NULL;
}

static void apply_win_title(struct gui_window *gw)
{
    char buf[192];
    const char *t = (gw && gw->title[0]) ? gw->title : "New Tab";
    snprintf(buf, sizeof buf, "%s - Web Browser", t);
    win_set_title(&g_win, buf);
}

static struct monis_rect page_rect(void)
{
    struct monis_rect r = { 0, TABSTRIP_H + TOOLBAR_H, g_win.s.w - SCROLLBAR_W,
                             g_win.s.h - TABSTRIP_H - TOOLBAR_H - STATUS_H };
    if (r.w < 0) r.w = 0;
    if (r.h < 0) r.h = 0;
    return r;
}

static void navigate(struct gui_window *gw, const char *url_text)
{
    nsurl *url;
    if (nsurl_create(url_text, &url) != NSERROR_OK)
        return;
    browser_window_navigate(gw->bw, url, NULL, BW_NAVIGATE_HISTORY, NULL, NULL, NULL);
    nsurl_unref(url);
}

/* percent-encodes a search query for a GET request */
static void url_encode(char *out, size_t cap, const char *in)
{
    static const char hex[] = "0123456789ABCDEF";
    size_t o = 0;
    for (const unsigned char *p = (const unsigned char *)in; *p && o + 4 < cap; p++) {
        unsigned char c = *p;
        if ((c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') ||
            c == '-' || c == '_' || c == '.' || c == '~') {
            out[o++] = (char)c;
        } else if (c == ' ') {
            out[o++] = '+';
        } else {
            out[o++] = '%';
            out[o++] = hex[c >> 4];
            out[o++] = hex[c & 0xF];
        }
    }
    out[o] = 0;
}

static bool has_scheme(const char *s)
{
    return !strncmp(s, "http://", 7) || !strncmp(s, "https://", 8) ||
           !strncmp(s, "file://", 7) || !strncmp(s, "about:", 6);
}

/* address bar Enter: scheme as-is; no-space+dot (or "localhost") -> https://;
 * otherwise a search via SEARCH_URL_BASE. */
static void smart_navigate(struct gui_window *gw, const char *text)
{
    char buf[900];
    if (!text || !*text)
        return;
    if (has_scheme(text)) {
        snprintf(buf, sizeof buf, "%s", text);
    } else {
        bool has_space = strchr(text, ' ') != NULL;
        bool has_dot = strchr(text, '.') != NULL;
        bool is_localhost = !strcmp(text, "localhost");
        if (!has_space && (has_dot || is_localhost))
            snprintf(buf, sizeof buf, "https://%s", text);
        else {
            char enc[700];
            url_encode(enc, sizeof enc, text);
            snprintf(buf, sizeof buf, "%s%s", SEARCH_URL_BASE, enc);
        }
    }
    navigate(gw, buf);
}

/* ---- tab management ---- */

void ns_tab_new(const char *url)
{
    if (g_ntabs >= MAX_TABS)
        return;
    nsurl *nu;
    if (nsurl_create(url ? url : NEWTAB_URL, &nu) != NSERROR_OK)
        return;
    struct browser_window *bw;
    browser_window_create(BW_CREATE_HISTORY, nu, NULL, NULL, &bw);
    nsurl_unref(nu);
}

void ns_tab_close(int idx)
{
    if (idx < 0 || idx >= g_ntabs)
        return;
    browser_window_destroy(g_tabs[idx]->bw); /* -> ns_destroy() below */
}

void ns_tab_switch(int idx)
{
    if (idx < 0 || idx >= g_ntabs || idx == g_active)
        return;
    g_active = idx;
    apply_win_title(g_tabs[g_active]);
}

int ns_tab_count(void) { return g_ntabs; }
bool ns_should_quit(void) { return g_win_open == false; }

void ns_reformat_all(void)
{
    for (int i = 0; i < g_ntabs; i++)
        browser_window_schedule_reformat(g_tabs[i]->bw);
}

/* ---- gui_window_table ---- */

static struct gui_window *ns_create(struct browser_window *bw, struct gui_window *existing,
                                     gui_window_create_flags flags)
{
    (void)existing; (void)flags;
    if (g_ntabs >= MAX_TABS)
        return NULL;
    if (!g_win_open) {
        if (win_open(&g_win, "New Tab - Web Browser", 1000, 700, ICON_BROWSER, WIN_RESIZABLE) != 0)
            return NULL;
        g_win_open = true;
        ui.win = &g_win;
    }
    struct gui_window *gw = calloc(1, sizeof(*gw));
    gw->bw = bw;
    snprintf(gw->title, sizeof gw->title, "New Tab");
    g_tabs[g_ntabs++] = gw;
    g_active = g_ntabs - 1;
    apply_win_title(gw);
    /* Monis: a non-HTML top-level content (e.g. SVG) only gets its
     * svgtiny_parse()/dimensions via content_reformat(), which core only
     * calls automatically at CONTENT_MSG_READY with the *current*
     * viewport size -- but that race depends on this gui_window already
     * being wired up. Match frontends/framebuffer's
     * create_normal_browser_window()/resize_browser_widget(), which
     * schedules a reformat as soon as the browser widget/window exists,
     * so the first layout pass is never skipped. */
    browser_window_schedule_reformat(bw);
    return gw;
}

static void ns_destroy(struct gui_window *gw)
{
    int idx = -1;
    for (int i = 0; i < g_ntabs; i++)
        if (g_tabs[i] == gw) { idx = i; break; }
    if (idx < 0) { free(gw); return; }
    for (int i = idx; i < g_ntabs - 1; i++)
        g_tabs[i] = g_tabs[i + 1];
    g_ntabs--;
    free(gw);
    if (g_active >= g_ntabs)
        g_active = g_ntabs - 1;
    if (g_ntabs == 0) {
        if (g_win_open) { win_close(&g_win); g_win_open = false; }
    } else {
        apply_win_title(g_tabs[g_active]);
    }
}

static nserror ns_invalidate(struct gui_window *gw, const struct rect *r)
{
    (void)gw; (void)r;
    /* Redraw is driven from the main loop each iteration; nothing to do
     * here beyond noting that a redraw is owed, which main.c already
     * assumes every loop tick. */
    return NSERROR_OK;
}

static bool ns_get_scroll(struct gui_window *gw, int *sx, int *sy)
{
    *sx = gw->scrollx;
    *sy = gw->scrolly;
    return true;
}

static void clamp_scroll(struct gui_window *gw)
{
    struct monis_rect pr = page_rect();
    int maxx = gw->content_w - pr.w;
    int maxy = gw->content_h - pr.h;
    if (maxx < 0) maxx = 0;
    if (maxy < 0) maxy = 0;
    if (gw->scrollx < 0) gw->scrollx = 0;
    if (gw->scrolly < 0) gw->scrolly = 0;
    if (gw->scrollx > maxx) gw->scrollx = maxx;
    if (gw->scrolly > maxy) gw->scrolly = maxy;
}

static nserror ns_set_scroll(struct gui_window *gw, const struct rect *r)
{
    gw->scrollx = r->x0;
    gw->scrolly = r->y0;
    clamp_scroll(gw);
    return NSERROR_OK;
}

static nserror ns_get_dimensions(struct gui_window *gw, int *width, int *height)
{
    (void)gw;
    struct monis_rect pr = page_rect();
    *width = pr.w;
    *height = pr.h;
    return NSERROR_OK;
}

static void ns_set_title(struct gui_window *gw, const char *title)
{
    snprintf(gw->title, sizeof gw->title, "%s", (title && title[0]) ? title : "New Tab");
    if (gw == active())
        apply_win_title(gw);
}

/* Monis: the address bar shows an empty box (grey "Search or enter address"
 * placeholder, via ui_textbox) instead of the New Tab page's own internal
 * file:// URL -- that URL is an implementation detail nobody types or wants
 * to see, same as a browser's real "new tab" page. Typing still works as
 * before; this only affects what's shown when nothing has been typed. */
static void set_addr_from_url(struct gui_window *gw, const char *s)
{
    if (s && !strcmp(s, NEWTAB_URL))
        s = "";
    snprintf(gw->url_buf, sizeof(gw->url_buf), "%s", s ? s : "");
}

static nserror ns_set_url(struct gui_window *gw, struct nsurl *url)
{
    set_addr_from_url(gw, nsurl_access(url));
    return NSERROR_OK;
}

static void ns_set_status(struct gui_window *gw, const char *text)
{
    snprintf(gw->status, sizeof(gw->status), "%s", text ? text : "");
}

static void ns_set_pointer(struct gui_window *gw, enum gui_pointer_shape shape)
{
    (void)gw; (void)shape; /* no-op: Monis has no per-window cursor shape API used here */
}

static void ns_place_caret(struct gui_window *gw, int x, int y, int height, const struct rect *clip)
{
    (void)clip;
    gw->caret_on = true;
    gw->caret_x = x;
    gw->caret_y = y;
    gw->caret_h = height;
}

/* ---- .event: folds update_extent/remove_caret/start_throbber/stop_throbber/
 * scroll_start/new_content/start_selection/page_info_change into one switch
 * (3.10+ gui_window_table collapses these no-argument callbacks). */
static nserror ns_event(struct gui_window *gw, enum gui_window_event event)
{
    switch (event) {
    case GW_EVENT_UPDATE_EXTENT:
        browser_window_get_extents(gw->bw, false, &gw->content_w, &gw->content_h);
        clamp_scroll(gw);
        break;
    case GW_EVENT_REMOVE_CARET:
        gw->caret_on = false;
        break;
    case GW_EVENT_START_THROBBER:
        gw->throbbing = true;
        gw->load_t0 = uptime_ms();
        break;
    case GW_EVENT_STOP_THROBBER:
        gw->throbbing = false;
        break;
    case GW_EVENT_SCROLL_START:
    case GW_EVENT_NEW_CONTENT:
    case GW_EVENT_START_SELECTION:
    case GW_EVENT_PAGE_INFO_CHANGE:
    default:
        break;
    }
    return NSERROR_OK;
}

static struct gui_window_table ns_window_table_s = {
    .create = ns_create,
    .destroy = ns_destroy,
    .invalidate = ns_invalidate,
    .get_scroll = ns_get_scroll,
    .set_scroll = ns_set_scroll,
    .get_dimensions = ns_get_dimensions,
    .event = ns_event,
    .set_title = ns_set_title,
    .set_url = ns_set_url,
    .set_status = ns_set_status,
    .set_pointer = ns_set_pointer,
    .place_caret = ns_place_caret,
};
struct gui_window_table *ns_window_table = &ns_window_table_s;

/* millisecond clock, monotonic-ish for our purposes (used only for the
 * loading pulse); driven off a free-running counter incremented by main.c's
 * loop via ns_tick(). */
static int64_t g_ticks_ms;
void ns_tick(int elapsed_ms) { g_ticks_ms += elapsed_ms; }
static int64_t uptime_ms(void) { return g_ticks_ms; }

/* ---- tab strip ---- */

static void draw_tabstrip(void)
{
    struct surface *s = &g_win.s;
    int W = s->w;
    gfx_fill(s, 0, 0, W, TABSTRIP_H, 0x15171B);
    int avail = W - TAB_PLUSW;
    int tw = g_ntabs ? avail / g_ntabs : avail;
    tw = tw > TAB_MAXW ? TAB_MAXW : tw < TAB_MINW ? TAB_MINW : tw;
    int x = 0, clicked_close = -1, clicked_tab = -1;
    for (int i = 0; i < g_ntabs; i++) {
        struct monis_rect tr = { x, 3, tw - 2, TABSTRIP_H - 3 };
        bool is_active = i == g_active;
        bool hov = ui_hover(&ui, tr);
        uint32_t bg = is_active ? UI_PANEL : hov ? 0x2A2D34 : 0x1B1D22;
        gfx_rrect_ex(s, tr.x, tr.y, tr.w, tr.h, 7, bg, bg, 255, CORNER_TL | CORNER_TR);
        struct gui_window *ti = g_tabs[i];
        int ix = tr.x + 8;
        if (ti->throbbing) {
            int phase = (int)((uptime_ms() / 120) % 6);
            int a = 90 + phase * 25;
            gfx_circle_aa(s, ix + 4, tr.y + tr.h / 2, 4, UI_ACCENT, a > 255 ? 255 : a);
        } else {
            gfx_circle_aa(s, ix + 4, tr.y + tr.h / 2, 4, is_active ? UI_TEXT : UI_DIM, 160);
        }
        bool show_close = is_active || hov;
        int text_x = ix + 14;
        int text_w = tr.w - (text_x - tr.x) - (show_close ? 20 : 6);
        if (text_w < 8) text_w = 8;
        text_draw_fit(s, text_x, tr.y + (tr.h - font_ui.line_h) / 2, text_w, &font_ui,
                       ti->title[0] ? ti->title : "New Tab", is_active ? UI_TEXT : UI_DIM);
        if (show_close) {
            struct monis_rect cr = { tr.x + tr.w - 20, tr.y + (tr.h - 14) / 2, 14, 14 };
            bool chov = ui_hover(&ui, cr);
            if (chov)
                gfx_rrect(s, cr.x, cr.y, cr.w, cr.h, 3, 0xFFFFFF, 30);
            gfx_line_aa(s, cr.x + 3, cr.y + 3, cr.x + 11, cr.y + 11, UI_DIM, 255);
            gfx_line_aa(s, cr.x + 11, cr.y + 3, cr.x + 3, cr.y + 11, UI_DIM, 255);
            if (ui.pressed && chov)
                clicked_close = i;
        }
        if (ui.pressed && hov && clicked_close != i)
            clicked_tab = i;
        x += tw;
    }
    struct monis_rect pr = { x + 2, 4, 24, 24 };
    bool phov = ui_hover(&ui, pr);
    if (phov)
        gfx_rrect(s, pr.x, pr.y, pr.w, pr.h, 5, 0xFFFFFF, 24);
    gfx_line_aa(s, pr.x + 12, pr.y + 5, pr.x + 12, pr.y + 19, UI_DIM, 255);
    gfx_line_aa(s, pr.x + 5, pr.y + 12, pr.x + 19, pr.y + 12, UI_DIM, 255);
    bool plus_click = ui.pressed && phov;

    if (clicked_close >= 0)
        ns_tab_close(clicked_close);
    else if (clicked_tab >= 0)
        ns_tab_switch(clicked_tab);
    else if (plus_click)
        ns_tab_new(NEWTAB_URL);
}

/* ---- toolbar icon buttons ----
 * Reimplements ui_button()'s press/hover behaviour (its "clicked" helper is
 * static to ui.c) so the icon can be drawn instead of a text label. */

static bool icon_button(int id, struct monis_rect r, bool enabled)
{
    bool hov = enabled && ui_hover(&ui, r);
    if (ui.pressed && hov)
        ui.active = id;
    bool fire = false;
    if (ui.released && ui.active == id) {
        ui.active = 0;
        fire = hov;
    }
    struct surface *s = &g_win.s;
    uint32_t bg = UI_PANEL;
    if (hov)
        bg = rgb_mix(bg, 0xFFFFFF, 16);
    if (ui.active == id && ui.down && hov)
        bg = rgb_mix(bg, 0x000000, 50);
    gfx_rrect(s, r.x, r.y, r.w, r.h, 6, bg, 255);
    return fire && enabled;
}

static uint32_t icon_color(bool enabled, bool hov)
{
    if (!enabled)
        return UI_BORDER; /* greyed out */
    return hov ? UI_TEXT : UI_DIM;
}

static void draw_back_icon(struct monis_rect r, bool enabled)
{
    uint32_t c = icon_color(enabled, ui_hover(&ui, r));
    int cx = r.x + r.w / 2, cy = r.y + r.h / 2;
    struct surface *s = &g_win.s;
    gfx_line_aa(s, cx + 5, cy - 7, cx - 5, cy, c, 255);
    gfx_line_aa(s, cx - 5, cy, cx + 5, cy + 7, c, 255);
}

static void draw_fwd_icon(struct monis_rect r, bool enabled)
{
    uint32_t c = icon_color(enabled, ui_hover(&ui, r));
    int cx = r.x + r.w / 2, cy = r.y + r.h / 2;
    struct surface *s = &g_win.s;
    gfx_line_aa(s, cx - 5, cy - 7, cx + 5, cy, c, 255);
    gfx_line_aa(s, cx + 5, cy, cx - 5, cy + 7, c, 255);
}

/* circular reload arrow: a ~270 degree ring made of short AA segments plus an
 * arrowhead at the open end; while loading, drawn as an X (stop) instead. */
static void draw_reload_icon(struct monis_rect r, bool loading)
{
    struct surface *s = &g_win.s;
    uint32_t c = UI_DIM;
    int cx = r.x + r.w / 2, cy = r.y + r.h / 2;
    if (loading) {
        gfx_line_aa(s, cx - 6, cy - 6, cx + 6, cy + 6, UI_TEXT, 255);
        gfx_line_aa(s, cx + 6, cy - 6, cx - 6, cy + 6, UI_TEXT, 255);
        return;
    }
    if (ui_hover(&ui, r))
        c = UI_TEXT;
    int rad = 7;
    float start = -0.35f * (float)M_PI, end = 1.15f * (float)M_PI;
    int segs = 16;
    float px = 0, py = 0;
    for (int i = 0; i <= segs; i++) {
        float t = start + (end - start) * i / segs;
        float x = cx + rad * cosf(t), y = cy + rad * sinf(t);
        if (i > 0)
            gfx_line_aa(s, (int)px, (int)py, (int)x, (int)y, c, 255);
        px = x; py = y;
    }
    /* arrowhead at the ring's trailing (start) end */
    float hx = cx + rad * cosf(start), hy = cy + rad * sinf(start);
    gfx_line_aa(s, (int)hx, (int)hy, (int)hx - 5, (int)hy - 2, c, 255);
    gfx_line_aa(s, (int)hx, (int)hy, (int)hx - 1, (int)hy - 6, c, 255);
}

static void draw_home_icon(struct monis_rect r, bool enabled)
{
    uint32_t c = icon_color(enabled, ui_hover(&ui, r));
    struct surface *s = &g_win.s;
    int cx = r.x + r.w / 2, cy = r.y + r.h / 2;
    /* roof */
    gfx_line_aa(s, cx - 8, cy, cx, cy - 8, c, 255);
    gfx_line_aa(s, cx, cy - 8, cx + 8, cy, c, 255);
    /* walls + base */
    gfx_line_aa(s, cx - 6, cy - 1, cx - 6, cy + 8, c, 255);
    gfx_line_aa(s, cx + 6, cy - 1, cx + 6, cy + 8, c, 255);
    gfx_line_aa(s, cx - 6, cy + 8, cx + 6, cy + 8, c, 255);
    /* door */
    gfx_line_aa(s, cx - 2, cy + 8, cx - 2, cy + 2, c, 255);
    gfx_line_aa(s, cx + 2, cy + 8, cx + 2, cy + 2, c, 255);
    gfx_line_aa(s, cx - 2, cy + 2, cx + 2, cy + 2, c, 255);
}

/* ---- toolbar ---- */

static void draw_toolbar(struct gui_window *gw)
{
    struct surface *s = &g_win.s;
    int y = TABSTRIP_H;
    gfx_fill(s, 0, y, s->w, TOOLBAR_H, UI_PANEL);
    gfx_fill(s, 0, y + TOOLBAR_H - 1, s->w, 1, UI_BORDER);

    bool can_back = browser_window_back_available(gw->bw);
    bool can_fwd = browser_window_forward_available(gw->bw);

    int by = y + (TOOLBAR_H - BTN_H) / 2;
    struct monis_rect back_r = { 4, by, BTN_W, BTN_H };
    struct monis_rect fwd_r  = { 4 + BTN_W + 2, by, BTN_W, BTN_H };
    struct monis_rect rel_r  = { 4 + 2*(BTN_W + 2), by, BTN_W, BTN_H };
    struct monis_rect home_r = { 4 + 3*(BTN_W + 2), by, BTN_W, BTN_H };
    int lock_w = 18;
    int addr_x = 4 + 4*(BTN_W + 2) + 6 + lock_w;
    struct monis_rect url_r  = { addr_x, y + 5, s->w - addr_x - 8, TOOLBAR_H - 10 };

    if (icon_button(ID_BACK, back_r, can_back) && can_back)
        browser_window_history_back(gw->bw, false);
    draw_back_icon(back_r, can_back);

    if (icon_button(ID_FWD, fwd_r, can_fwd) && can_fwd)
        browser_window_history_forward(gw->bw, false);
    draw_fwd_icon(fwd_r, can_fwd);

    if (icon_button(ID_RELOAD, rel_r, true)) {
        if (gw->throbbing)
            browser_window_stop(gw->bw);
        else
            browser_window_reload(gw->bw, true);
    }
    draw_reload_icon(rel_r, gw->throbbing);

    if (icon_button(ID_HOME, home_r, true))
        navigate(gw, NEWTAB_URL);
    draw_home_icon(home_r, true);

    int was_focus = ui.focus;
    if (addr_fresh && ui.focus == ID_ADDRESS && ui.key) {
        int k = ui.key;
        if (k >= 32 && k < 256 && k != 127)
            gw->url_buf[0] = 0;
        else if (k == '\b' || k == 127) {
            gw->url_buf[0] = 0;
            ui.key = 0;
        }
        addr_fresh = false;
    }
    /* padlock hint: green closed lock for https, dim open shackle otherwise */
    {
        bool secure = !strncmp(gw->url_buf, "https://", 8);
        int lx = url_r.x - lock_w, lcy = url_r.y + url_r.h / 2;
        uint32_t lc = secure ? UI_GOOD : UI_DIM;
        gfx_rrect(s, lx + 5, lcy - 1, 8, 7, 2, lc, secure ? 255 : 130);
        if (secure) {
            gfx_line_aa(s, lx + 6, lcy - 1, lx + 6, lcy - 4, lc, 255);
            gfx_line_aa(s, lx + 6, lcy - 4, lx + 12, lcy - 4, lc, 255);
            gfx_line_aa(s, lx + 12, lcy - 4, lx + 12, lcy - 1, lc, 255);
        } else {
            gfx_line_aa(s, lx + 6, lcy - 1, lx + 6, lcy - 5, lc, 130);
            gfx_line_aa(s, lx + 6, lcy - 5, lx + 11, lcy - 5, lc, 130);
        }
    }
    bool enter = ui_textbox(&ui, ID_ADDRESS, url_r, gw->url_buf, sizeof(gw->url_buf), "Search or enter address");
    if (ui.focus == ID_ADDRESS && was_focus != ID_ADDRESS)
        addr_fresh = true;
    if (ui.focus != ID_ADDRESS)
        addr_fresh = false;
    if (addr_fresh && gw->url_buf[0]) { /* show the just-focused text as "selected" */
        int tw = text_width(&font_ui, gw->url_buf);
        gfx_blend(s, url_r.x + 8, url_r.y + 7, tw + 4 < url_r.w - 16 ? tw + 4 : url_r.w - 16, url_r.h - 14, UI_ACCENT, 110);
    }
    if (enter)
        smart_navigate(gw, gw->url_buf);

    if (gw->throbbing) { /* indeterminate progress bar under the toolbar */
        int64_t t = uptime_ms() - gw->load_t0;
        int W = s->w, seg = W / 4;
        int pos = (int)((t / 3) % (W + seg)) - seg;
        gfx_fill(s, pos < 0 ? 0 : pos, y + TOOLBAR_H - 2, pos < 0 ? seg + pos : seg, 2, UI_ACCENT);
    }
}

/* ---- input + focus helpers exposed to main.c ---- */

void ns_focus_address(void)
{
    ui.focus = ID_ADDRESS;
    addr_fresh = true;
}

static void stop_or_restore(struct gui_window *gw)
{
    if (gw->throbbing) {
        browser_window_stop(gw->bw);
    } else {
        const char *s = nsurl_access(browser_window_access_url(gw->bw));
        if (s)
            set_addr_from_url(gw, s);
    }
}

/* Handles global shortcuts, then forwards the event to the active tab's
 * page (mouse/scroll/keys) when it isn't consumed here. Called once per
 * event by main.c before ns_draw_frame(). */
/* Returns true when the event was fully consumed as a global shortcut: the
 * caller must then redraw with ns_draw_frame(NULL) instead of ns_draw_frame(ev)
 * so ui_feed() never sees the shortcut keypress (it would otherwise land in
 * ui.key and be misread by the address textbox on this same frame). */
/* Unicode code points of code page 437 bytes 0x80..0xFF (what the keyboard driver sends
 * for ç ü ö ğ ş ı İ and friends) */
static const uint16_t cp437_high[128] = {
    0x00C7, 0x00FC, 0x00E9, 0x00E2, 0x00E4, 0x00E0, 0x00E5, 0x00E7, 0x00EA, 0x00EB, 0x00E8, 0x00EF, 0x00EE, 0x00EC, 0x00C4, 0x00C5,
    0x00C9, 0x00E6, 0x00C6, 0x00F4, 0x00F6, 0x00F2, 0x00FB, 0x00F9, 0x00FF, 0x00D6, 0x00DC, 0x00A2, 0x00A3, 0x00A5, 0x20A7, 0x0192,
    0x00E1, 0x00ED, 0x00F3, 0x00FA, 0x00F1, 0x00D1, 0x00AA, 0x00BA, 0x00BF, 0x2310, 0x00AC, 0x00BD, 0x00BC, 0x00A1, 0x00AB, 0x00BB,
    0x2591, 0x2592, 0x2593, 0x2502, 0x2524, 0x2561, 0x2562, 0x2556, 0x2555, 0x2563, 0x2551, 0x2557, 0x255D, 0x255C, 0x255B, 0x2510,
    0x2514, 0x2534, 0x252C, 0x251C, 0x2500, 0x253C, 0x255E, 0x255F, 0x255A, 0x2554, 0x2569, 0x2566, 0x2560, 0x2550, 0x256C, 0x2567,
    0x2568, 0x2564, 0x2565, 0x2559, 0x2558, 0x2552, 0x2553, 0x256B, 0x256A, 0x2518, 0x250C, 0x2588, 0x2584, 0x258C, 0x2590, 0x2580,
    0x03B1, 0x00DF, 0x0393, 0x03C0, 0x03A3, 0x03C3, 0x00B5, 0x03C4, 0x03A6, 0x0398, 0x03A9, 0x03B4, 0x221E, 0x03C6, 0x03B5, 0x2229,
    0x2261, 0x00B1, 0x2265, 0x2264, 0x2320, 0x2321, 0x00F7, 0x2248, 0x00B0, 0x2219, 0x00B7, 0x221A, 0x207F, 0x00B2, 0x25A0, 0x00A0,
};

bool ns_dispatch_event(const struct win_event *ev)
{
    struct gui_window *gw = active();
    if (!gw)
        return false;

    if (ev->type == WEV_KEY) {
        uint32_t m = ev->mods;
        int32_t k = ev->key;
        if ((m & MOD_CTRL) && (k == 't' || k == 'T' || k == 20)) { ns_tab_new(NEWTAB_URL); return true; }
        if ((m & MOD_CTRL) && (k == 'w' || k == 'W' || k == 23)) { ns_tab_close(g_active); return true; }
        if ((m & MOD_CTRL) && k == '\t') {
            if (g_ntabs > 1)
                ns_tab_switch((g_active + ((m & MOD_SHIFT) ? g_ntabs - 1 : 1)) % g_ntabs);
            return true;
        }
        if ((m & MOD_CTRL) && (k == 'l' || k == 'L' || k == 12)) { ns_focus_address(); return true; }
        if ((m & MOD_CTRL) && (k == 'r' || k == 'R' || k == 18)) { browser_window_reload(gw->bw, true); return true; }
        if ((m & MOD_ALT) && k == WK_LEFT) { if (browser_window_back_available(gw->bw)) browser_window_history_back(gw->bw, false); return true; }
        if ((m & MOD_ALT) && k == WK_RIGHT) { if (browser_window_forward_available(gw->bw)) browser_window_history_forward(gw->bw, false); return true; }
        if (k == NS_KEY_ESCAPE || k == 27) { stop_or_restore(gw); return true; }
    }

    struct monis_rect pr = page_rect();
    bool in_page = ev->type != WEV_RESIZE && ev->type != WEV_KEY &&
                   rect_contains(pr, ev->x, ev->y);

    switch (ev->type) {
    case WEV_MOUSE_MOVE:
        if (in_page)
            browser_window_mouse_track(gw->bw, BROWSER_MOUSE_HOVER,
                                        ev->x - pr.x + gw->scrollx, ev->y - pr.y + gw->scrolly);
        return false;
    case WEV_MOUSE_DOWN:
        gw->press_buttons = ev->buttons;
        if (in_page) {
            browser_mouse_state st = (ev->buttons & 1) ? BROWSER_MOUSE_PRESS_1 : BROWSER_MOUSE_PRESS_2;
            browser_window_mouse_click(gw->bw, st, ev->x - pr.x + gw->scrollx, ev->y - pr.y + gw->scrolly);
        }
        return false;
    case WEV_MOUSE_UP:
        if (in_page) {
            browser_mouse_state st = (gw->press_buttons & 1) ? BROWSER_MOUSE_CLICK_1 : BROWSER_MOUSE_CLICK_2;
            browser_window_mouse_click(gw->bw, st, ev->x - pr.x + gw->scrollx, ev->y - pr.y + gw->scrolly);
        }
        return false;
    case WEV_WHEEL:
        gw->scrolly += ev->y * 40; /* ev->y: > 0 means scroll down, per kernel/gui/gui.c gui_wheel() */
        clamp_scroll(gw);
        return false;
    case WEV_KEY: {
        int32_t k = ev->key;
        if (ui.focus == ID_ADDRESS)
            return false; /* let ui_feed()/ui_textbox() in the draw phase handle it */
        uint32_t ns_key = 0;
        switch (k) {
        case WK_UP:    gw->scrolly -= 40; clamp_scroll(gw); return true;
        case WK_DOWN:  gw->scrolly += 40; clamp_scroll(gw); return true;
        case WK_PGUP:  gw->scrolly -= pr.h; clamp_scroll(gw); return true;
        case WK_PGDN:  gw->scrolly += pr.h; clamp_scroll(gw); return true;
        case WK_HOME:  gw->scrolly = 0; return true;
        case WK_END:   gw->scrolly = gw->content_h; clamp_scroll(gw); return true;
        case WK_LEFT:  ns_key = NS_KEY_LEFT; break;
        case WK_RIGHT: ns_key = NS_KEY_RIGHT; break;
        case WK_DELETE: ns_key = NS_KEY_DELETE_RIGHT; break;
        default:
            /* printable ASCII and UTF-8 continuation/lead bytes (0x20..0xFF)
             * plus backspace (8) and enter (13) pass straight through as the
             * literal codepoint/byte; browser_window_key_press feeds a UTF-8
             * capable text input when a form field has focus. */
            if (k > 0 && k < 0x80)
                ns_key = (uint32_t)k;
            else if (k >= 0x80 && k < 0x100)       /* the keyboard driver speaks code page 437 */
                ns_key = cp437_high[k - 0x80];
            break;
        }
        if (ns_key)
            browser_window_key_press(gw->bw, ns_key);
        return true;
    }
    default:
        return false;
    }
}

void ns_draw_frame(const struct win_event *ev)
{
    struct gui_window *gw = active();
    struct surface *s = &g_win.s;
    ui_feed(&ui, ev); /* harmless if already fed by ns_dispatch_event; ui_end() below settles state */

    draw_tabstrip();
    if (!gw) { /* last tab just closed via strip click before a redraw happened */
        ui_end(&ui);
        return;
    }
    draw_toolbar(gw);

    /* page area: clip to it, set as plot target, ask the core to redraw */
    struct monis_rect pr = page_rect();
    s->clip = pr;
    ns_plot_surface = s;
    struct rect clip = { pr.x, pr.y, pr.x + pr.w, pr.y + pr.h };
    struct redraw_context ctx = { .interactive = true, .background_images = true,
                                   .plot = &ns_plotters, .priv = gw };
    gfx_fill(s, pr.x, pr.y, pr.w, pr.h, 0xFFFFFF);
    browser_window_redraw(gw->bw, pr.x - gw->scrollx, pr.y - gw->scrolly, &clip, &ctx);
    if (gw->caret_on) {
        int cx = pr.x - gw->scrollx + gw->caret_x, cy = pr.y - gw->scrolly + gw->caret_y;
        if ((int)((uptime_ms() / 500) % 2) == 0)
            gfx_fill(s, cx, cy, 1, gw->caret_h, 0x1F2328);
    }
    s->clip = (struct monis_rect){ 0, 0, s->w, s->h };

    /* vertical scrollbar */
    struct monis_rect sb = { s->w - SCROLLBAR_W, pr.y, SCROLLBAR_W, pr.h };
    gfx_fill(s, sb.x, sb.y, sb.w, sb.h, UI_PANEL);
    if (gw->content_h > pr.h && pr.h > 0) {
        int thumb_h = pr.h * pr.h / gw->content_h;
        if (thumb_h < 16) thumb_h = 16;
        int track = pr.h - thumb_h;
        int maxy = gw->content_h - pr.h;
        int thumb_y = sb.y + (maxy > 0 ? track * gw->scrolly / maxy : 0);
        gfx_fill(s, sb.x + 2, thumb_y, sb.w - 4, thumb_h, UI_BORDER);
    }

    /* status line */
    struct monis_rect st = { 0, s->h - STATUS_H, s->w, STATUS_H };
    gfx_fill(s, st.x, st.y, st.w, st.h, UI_PANEL);
    text_draw(s, st.x + 4, st.y + 2, &font_ui,
              gw->throbbing ? "Loading..." : (gw->status[0] ? gw->status : ""), UI_DIM);

    ui_end(&ui);
}

struct gui_window *ns_current_window(void) { return active(); }
struct window *ns_current_os_window(void) { return g_win_open ? &g_win : NULL; }
