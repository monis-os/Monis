#pragma once
#include "types.h"
#include <monis/gfx.h>

struct tty;

enum { APP_TERMINAL, APP_FILES, APP_NOTES, APP_CALC, APP_MONITOR, APP_SETTINGS, APP_SNAKE, APP_INFO, APP_FIREFOX, APP_MINES, APP_SOLITAIRE, APP_2048, APP_MINECRAFT, APP_COUNT,
       APP_LINUX = APP_COUNT,   /* windows owned by Linux programs via the bridge: not launchable, rail-only */
       APP_DYN = APP_COUNT + 1 };   /* WP-227: APP_DYN.. are rail entries for unknown Wayland app ids */
#define APP_DYN_MAX 8
#define APP_DESK (APP_DYN + APP_DYN_MAX)   /* installed Linux programs, from the .desktop files in /usr/share/applications */
#define APP_DESK_MAX 24
#define APP_ALL (APP_DESK + APP_DESK_MAX)
enum { MENU_KEY_UP = 1, MENU_KEY_DOWN, MENU_KEY_ENTER, MENU_KEY_ESC, MENU_KEY_LEFT, MENU_KEY_RIGHT };

/* gui.c: the desktop (compositor, window manager, taskbar, start menu) */
struct task;
extern struct task *kcompositor_task;
void gui_start_compositor(void);
void gui_init(void);
void gui_bootscreen(int permille);     /* WP-216: Rail boot screen + progress line */
bool gui_active(void);
void gui_tick(void);
void gui_mouse(int dx, int dy, uint8_t buttons);
void gui_cycle_mouse_sens(int dir);
void gui_mouse_abs(int x, int y, uint8_t buttons);   /* WP-233: tablets, screen coordinates */
void gui_wheel(int dz);             /* dz > 0: wheel turned towards the user */
struct tty *gui_focus_tty(void);
void gui_cycle_focus(void);
void gui_close_focused(void);
void gui_toggle_menu(void);
void gui_notify_sound(const char *title, const char *body, uint32_t accent, int snd);   /* snd: SND_* (abi.h) */
void gui_volume_key(int dir);   /* +1 / -1 / 0 = mute (keyboard, WP-228) */
void gui_brightness_key(int dir); /* +1 / -1 laptop Fn brightness step */
void gui_take_screenshot(void); /* PrintScreen -> /home/Pictures/screenshot-*.bmp */
void draw_battery(struct surface *s, int x, int y, int percent, bool charging, uint32_t col);
void gui_set_date_format(int fmt);
int  gui_get_date_format(void);
bool gui_menu_open(void);
void gui_menu_key(int key);
void gui_menu_char(uint32_t cp);
void gui_alttab(int dir);            /* Alt+Tab (+1) / Alt+Shift+Tab (-1) */
void gui_alt_released(void);         /* Alt let go: commit the Alt+Tab choice */
void gui_show_desktop(void);         /* Super+D */
void gui_snap(int dir);              /* Super+arrows: 1 left, 2 right, 3 up, 4 down */
void gui_switch_workspace(int dir);   /* -1 previous, +1 next: Ctrl+Alt+Left/Right */
int gui_launch(int app);
void gui_owner_exited(void *win);
/* A toast (docs/design/rail.md #5) posted directly by kernel code that has
 * no owning window (e.g. kernel/net/wifi/wifi.c's connect/disconnect
 * events); `accent` is one of the ACCENT_* tokens in monis/theme.h. */
void gui_notify(const char *title, const char *body, uint32_t accent);

/* windows of GUI programs (see win_* system calls) */
#include <monis/abi.h>
int gui_app_create(const struct win_desc *d);
int gui_app_present(int id, const struct win_blit *b);
int gui_app_event(int id, struct win_event *ev, int timeout_ms);
int gui_app_ctl(int id, int op, uint64_t arg);
void gui_lang_changed(void);     /* WP-291: the language was switched: repaint, retitle, tell the apps */
void gui_app_key(int key, uint32_t mods);
void gui_app_char(uint32_t cp, uint32_t mods);   /* a typed character (Unicode code point) */
void gui_app_seq(const char *seq, uint32_t mods);
bool gui_app_raw_key(int evdev_code, bool pressed, uint32_t mods);
void gui_process_exit(int pid);
