/* libgui: windows for Monis programs plus a small immediate-mode toolkit. */
#ifndef _GUI_H
#define _GUI_H

#include <stdbool.h>
#include <monis/gfx.h>
#include <monis/abi.h>

/* theme */
#define UI_BG      0x1E2027
#define UI_PANEL   0x262930
#define UI_FIELD   0x16171B
#define UI_TEXT    0xEEF1F6
#define UI_DIM     0x98A1B0
#define UI_ACCENT  0x3D8BFD
#define UI_BORDER  0x3A3F4B
#define UI_HOVER   0x30333B
#define UI_DANGER  0xE5484D
#define UI_GOOD    0x3FB950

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
void ui_panel(struct surface *s, struct rect r);

#endif
