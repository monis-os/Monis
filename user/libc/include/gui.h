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
 * browser-lite, files, settings) gets the Rail look -- graphite surfaces,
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

/* immediate-mode UI: feed every event, draw the whole window, call ui_end() */
struct ui {
    struct window *win;
    int mx, my;
    bool down, pressed, released, dbl;
    int key;                      /* WEV_KEY value this frame, 0 = none */
    uint32_t mods;
    int wheel;
    int active, focus;            /* widget ids */
    int64_t last_press;
};

void ui_feed(struct ui *ui, const struct win_event *ev);
void ui_end(struct ui *ui);
bool ui_hover(struct ui *ui, struct rect r);
bool ui_button(struct ui *ui, int id, struct rect r, const char *label, bool primary);
bool ui_tool_button(struct ui *ui, int id, struct rect r, const struct image *icon, const char *label);
bool ui_row(struct ui *ui, int id, struct rect r, bool selected);
bool ui_textbox(struct ui *ui, int id, struct rect r, char *buf, int cap, const char *placeholder);
bool ui_toggle(struct ui *ui, int id, struct rect r, bool *value);
bool ui_slider(struct ui *ui, int id, struct rect r, float *value, bool enabled);
void ui_panel(struct surface *s, struct rect r);
void ui_section(struct surface *s, int x, int y, const char *label);
void ui_sidebar(struct surface *s, struct rect r);

#endif
