/* libgui: windows for Monis programs plus a small immediate-mode toolkit. */
#ifndef _GUI_H
#define _GUI_H

#include <stdbool.h>
#include <monis/gfx.h>
#include <monis/abi.h>
#include <monis/theme.h>

/* theme: these UI_* names are the historical app-facing aliases; they now
 * resolve to the Rail tokens (include/monis/theme.h, docs/design/rail.md
 * #1) so every app that still draws with UI_* (calculator, monitor, notes,
 * files, settings) gets the Rail look -- graphite surfaces,
 * one amber accent -- instead of the old blue theme, without each call site
 * needing to change. New code should prefer the THEME_* tokens directly. */
#define UI_BG      THEME_SURFACE_WINDOW
#define UI_PANEL   THEME_SURFACE_WINDOW
#define UI_FIELD   THEME_SURFACE_RAISED
#define UI_TEXT    THEME_TEXT_HI
#define UI_DIM     THEME_TEXT_DIM
#define UI_ACCENT  THEME_ACCENT
#define UI_BORDER  THEME_LINE
#define UI_HOVER   THEME_SURFACE_RAISED
#define UI_DANGER  THEME_DANGER
#define UI_GOOD    THEME_OK

struct window {
    int id;
    struct surface s;             /* draw here, then win_present() */
    bool open;
};

int win_open(struct window *w, const char *title, int width, int height, int icon, uint32_t flags);
void win_present(struct window *w);
void win_present_rect(struct window *w, struct rect r);
/* 1 = event, 0 = timeout (timeout_ms < 0 waits forever). The surface is
 * reallocated automatically when a WEV_RESIZE arrives. */
int win_wait(struct window *w, struct win_event *ev, int timeout_ms);
void win_set_title(struct window *w, const char *title);
void win_close(struct window *w);
void win_notify(struct window *w, const char *title, const char *body);
void win_notify_level(struct window *w, const char *title, const char *body, int level);   /* NOTIFY_* (abi.h): picks the sound */

/* immediate-mode UI: feed every event, draw the whole window, call ui_end() */
struct ui {
    struct window *win;
    int mx, my;
    bool down, pressed, released, dbl;
    int key;                      /* WEV_KEY value this frame, 0 = none (also 0 for non-ASCII characters) */
    uint32_t cp;                  /* WEV_KEY: Unicode code point typed this frame, 0 = none (WP-290) */
    uint32_t mods;                /* modifiers of the key event */
    uint32_t mmods;               /* modifiers at the last mouse press */
    int wheel;
    int active, focus;            /* widget ids */
    int64_t last_press;
    bool rpressed;                /* right button pressed this frame (WEV_CONTEXT) */
    int want_cursor, set_cursor;  /* CURSOR_* requested by the widgets this frame / last sent */
    bool modal, in_modal;         /* a menu/dialog is open: other widgets see no pointer */
    bool anim;                    /* an animation is running: poll again soon (see ui_timeout) */
};

void ui_feed(struct ui *ui, const struct win_event *ev);
void ui_end(struct ui *ui);
bool ui_hover(struct ui *ui, struct rect r);
bool ui_button(struct ui *ui, int id, struct rect r, const char *label, bool primary);
bool ui_tool_button(struct ui *ui, int id, struct rect r, const struct image *icon, const char *label);
bool ui_row(struct ui *ui, int id, struct rect r, bool selected);
/* a printable typed character this frame (a Unicode code point), 0 if none */
static inline uint32_t ui_char(const struct ui *ui) { return ui->cp >= 32 && ui->cp != 127 && (ui->mods & MOD_CTRL) == 0 ? ui->cp : 0; }
bool ui_textbox(struct ui *ui, int id, struct rect r, char *buf, int cap, const char *placeholder);
bool ui_toggle(struct ui *ui, int id, struct rect r, bool *value);
bool ui_slider(struct ui *ui, int id, struct rect r, float *value, bool enabled);
void ui_panel(struct surface *s, struct rect r);
void ui_section(struct surface *s, int x, int y, const char *label);
void ui_sidebar(struct surface *s, struct rect r);
void ui_cursor(struct ui *ui, int shape);          /* CURSOR_HAND etc. while hovering this frame */
int ui_timeout(struct ui *ui, int normal_ms);      /* event wait timeout: ~16 ms while animating */
bool ui_blocked(struct ui *ui);                    /* true while a modal popup swallows the input */

/* context menu (popover: surface.overlay, radius 10, 32px rows, 120ms fade).
 * Draw it LAST in the frame; ui_menu_run returns the chosen id (> 0), or 0. */
#define UI_MENU_MAX 10
struct ui_menu_item {
    const char *label, *shortcut;   /* shortcut may be NULL */
    int icon;                       /* ICON_*, or -1 */
    int id;                         /* > 0 */
    bool sep, disabled;
};
struct ui_menu {
    bool open;
    int x, y, w, h, n, sel;
    struct ui_menu_item it[UI_MENU_MAX];
    int64_t t0;
    int last_mx, last_my;
    bool fresh;
};
void ui_menu_show(struct ui *ui, struct ui_menu *m, int x, int y, const struct ui_menu_item *items, int n);
int ui_menu_run(struct ui *ui, struct ui_menu *m);

/* modal sheet: dimmed backdrop, radius 12, primary amber button, Enter/Esc.
 * ui_dialog_run returns 1 (primary), 2 (secondary), 3 (tertiary) or 0. Esc picks the
 * last button present. Draw it LAST in the frame. */
struct ui_dialog {
    bool open;
    char title[64], body[320], btn[3][24];
    int64_t t0;
    bool fresh;
};
void ui_dialog_show(struct ui *ui, struct ui_dialog *d, const char *title, const char *body,
                    const char *primary, const char *secondary, const char *tertiary);
int ui_dialog_run(struct ui *ui, struct ui_dialog *d);

/* scroll area: wheel + a 6 px rounded scrollbar that appears on hover. content_h is the full
 * content height; *scroll is the offset in pixels (clamped). */
void ui_scroll_area(struct ui *ui, int id, struct rect area, int content_h, int *scroll);

/* a tiny clipboard (a file in /tmp) shared by all programs */
void ui_clip_set(const char *text);
int ui_clip_get(char *out, int cap);

/* helpers */
int ui_text_wrap(const struct font *f, const char *text, int maxw, int *starts, int *lens, int max_lines);

#endif
