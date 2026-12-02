/* Monis Setup & Live Desktop Welcome screen (/bin/setup).
 * Lets the user either jump straight into the Live Desktop (no disk install needed)
 * or install/configure persistent Monis settings & home directories. */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <fcntl.h>
#include <sys/stat.h>
#include <gui.h>
#include <monis.h>
#include <monis/keymap.h>
#include <monis/i18n.h>

static int sel_lang = LANG_EN;
static int sel_keymap = KEYMAP_US;
static bool installed_done = false;
static char status_msg[96] = "";

static void mark_file(const char *path, const char *content)
{
    int fd = open(path, O_WRONLY | O_CREAT | O_TRUNC, 0644);
    if (fd >= 0) {
        if (content)
            write(fd, content, strlen(content));
        close(fd);
    }
}

static void do_live_desktop(void)
{
    mark_file("/tmp/.monis_live", "live=1\n");
}

static void do_install(void)
{
    static const char *const dirs[] = {
        "/home/Desktop", "/home/Documents", "/home/Downloads",
        "/home/Pictures", "/home/Music", "/home/.wcl",
        "/home/.wcl/Program Files", "/home/.wcl/AppData"
    };
    for (unsigned i = 0; i < sizeof(dirs) / sizeof(dirs[0]); i++)
        mkdir(dirs[i], 0755);

    char cfg[128];
    snprintf(cfg, sizeof cfg, "lang=%s\nkeymap=%s\n",
             sel_lang == LANG_TR ? "tr" : "en", kbd_layout_name(sel_keymap));
    mark_file("/home/.settings", cfg);
    mark_file("/home/.monis_installed", "installed=1\n");
    mark_file("/tmp/.monis_live", "live=1\n");
    sys_win_ctl(0, WINCTL_LANG, (unsigned long)sel_lang);
    installed_done = true;
    snprintf(status_msg, sizeof status_msg, "%s", "Monis installed! Ready to use.");
}

static void draw(struct ui *ui, bool *should_exit)
{
    struct surface *s = &ui->win->s;
    gfx_fill(s, 0, 0, s->w, s->h, UI_BG);

    text_draw(s, 28, 22, &font_title, T("Welcome to Monis"), THEME_TEXT_HI);
    text_draw(s, 28, 54, &font_ui,
              T("Choose Live Desktop to run without installing, or Install for persistent setup."),
              THEME_TEXT_DIM);

    /* Card 1: Try Live Desktop */
    struct rect c1 = { 28, 92, s->w - 56, 96 };
    gfx_rrect(s, c1.x, c1.y, c1.w, c1.h, 10, THEME_SURFACE_RAIL, 255);
    gfx_rrect_outline(s, c1.x, c1.y, c1.w, c1.h, 10, THEME_LINE, 255);
    text_draw(s, c1.x + 18, c1.y + 16, &font_ui_bold, T("Try Live Desktop"), THEME_TEXT_HI);
    text_draw_fit(s, c1.x + 18, c1.y + 42, c1.w - 190, &font_ui,
                  T("Use Monis right now from USB/RAM without installing every time."), THEME_TEXT_DIM);
    if (ui_button(ui, 10, (struct rect){ c1.x + c1.w - 160, c1.y + 30, 142, 36 },
                  T("Live Desktop"), true)) {
        do_live_desktop();
        *should_exit = true;
    }

    /* Card 2: Install Monis */
    struct rect c2 = { 28, 204, s->w - 56, 174 };
    gfx_rrect(s, c2.x, c2.y, c2.w, c2.h, 10, THEME_SURFACE_RAIL, 255);
    gfx_rrect_outline(s, c2.x, c2.y, c2.w, c2.h, 10, THEME_LINE, 255);
    text_draw(s, c2.x + 18, c2.y + 16, &font_ui_bold, T("Install Monis"), THEME_TEXT_HI);
    text_draw_fit(s, c2.x + 18, c2.y + 40, c2.w - 36, &font_ui,
                  T("Initialize persistent /home, app folders, language, and keyboard layout."), THEME_TEXT_DIM);

    if (ui_button(ui, 20, (struct rect){ c2.x + 18, c2.y + 74, 120, 32 },
                  sel_lang == LANG_EN ? "Lang: EN" : "Lang: TR", false)) {
        sel_lang = (sel_lang == LANG_EN) ? LANG_TR : LANG_EN;
    }
    if (ui_button(ui, 21, (struct rect){ c2.x + 148, c2.y + 74, 130, 32 },
                  sel_keymap == KEYMAP_TR ? "Keymap: TR-Q" : "Keymap: US", false)) {
        sel_keymap = (sel_keymap == KEYMAP_TR) ? KEYMAP_US : KEYMAP_TR;
    }
    if (ui_button(ui, 22, (struct rect){ c2.x + c2.w - 160, c2.y + 120, 142, 36 },
                  installed_done ? T("Continue") : T("Install Monis"), !installed_done)) {
        if (!installed_done) {
            do_install();
        } else {
            *should_exit = true;
        }
    }
    if (status_msg[0])
        text_draw(s, c2.x + 18, c2.y + 128, &font_ui, status_msg, THEME_ACCENT);

    text_draw_center(s, (struct rect){ 20, s->h - 24, s->w - 40, font_ui.line_h }, &font_ui,
                     "Monis OS is provided AS IS, without warranty of any kind. See /usr/share/doc/licenses/.",
                     THEME_TEXT_FAINT);
}

int main(void)
{
    struct window w;
    struct ui ui = { 0 };
    if (win_open(&w, T("Monis Setup"), 580, 410, ICON_SETTINGS, 0) < 0)
        return 1;
    ui.win = &w;
    bool should_exit = false;
    draw(&ui, &should_exit);
    ui_end(&ui);
    win_present(&w);

    while (!should_exit) {
        struct win_event ev;
        int r = win_wait(&w, &ev, 500);
        if (r < 0)
            break;
        if (r == 0)
            continue;
        if (ev.type == WEV_CLOSE || (ev.type == WEV_KEY && ev.key == 27)) {
            do_live_desktop();
            break;
        }
        ui_feed(&ui, &ev);
        draw(&ui, &should_exit);
        ui_end(&ui);
        win_present(&w);
    }
    win_close(&w);
    return 0;
}
