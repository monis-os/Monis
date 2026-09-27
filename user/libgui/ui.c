/* A small immediate-mode toolkit: every frame the program redraws its window
 * and asks each widget whether it was used. */
#include <gui.h>
#include <string.h>
#include <monis.h>
#include <monis/theme.h>

/* Widget colours/radii come from the shared theme tokens (kernel and user
 * apps draw the same chrome from the same source) rather than from the
 * separate UI_* constants in <gui.h>, so a new theme.h is enough to
 * re-skin every app. This is a token refactor only -- no new styling. */
#define WCTRL_RADIUS  THEME_RADIUS_CONTROL
#define WPANEL_RADIUS THEME_RADIUS_PANEL
#define WACCENT       THEME_ACCENT
#define WPANEL_BG     THEME_SURFACE_WINDOW
#define WFIELD_BG     THEME_SURFACE_RAISED
#define WTEXT         THEME_TEXT
#define WTEXT_DIM     THEME_TEXT_DIM
#define WBORDER       THEME_LINE

void ui_feed(struct ui *ui, const struct win_event *ev)
{
    switch (ev->type) {
    case WEV_MOUSE_MOVE:
        ui->mx = ev->x;
        ui->my = ev->y;
        break;
    case WEV_MOUSE_DOWN: {
        int64_t now = uptime_ms();
        ui->mx = ev->x;
        ui->my = ev->y;
        ui->down = true;
        ui->pressed = true;
        ui->dbl = now - ui->last_press < 500;
        ui->last_press = ui->dbl ? 0 : now;
        break;
    }
    case WEV_MOUSE_UP:
        ui->mx = ev->x;
        ui->my = ev->y;
        ui->down = false;
        ui->released = true;
        break;
    case WEV_KEY:
        ui->key = ev->key;
        ui->mods = ev->mods;
        break;
    case WEV_WHEEL:
        ui->wheel += ev->y;
        break;
    case WEV_FOCUS:
        if (!ev->x)
            ui->down = false;
        break;
    }
}

void ui_end(struct ui *ui)
{
    ui->pressed = ui->released = ui->dbl = false;
    ui->key = 0;
    ui->wheel = 0;
    if (!ui->down)
        ui->active = 0;
}

bool ui_hover(struct ui *ui, struct rect r)
{
    return rect_contains(r, ui->mx, ui->my);
}

/* press inside arms the widget, release inside fires it */
static bool clicked(struct ui *ui, int id, struct rect r)
{
    bool in = ui_hover(ui, r);
    if (ui->pressed && in)
        ui->active = id;
    if (ui->released && ui->active == id) {
        ui->active = 0;
        return in;
    }
    return false;
}

bool ui_button(struct ui *ui, int id, struct rect r, const char *label, bool primary)
{
    struct surface *s = &ui->win->s;
    bool fire = clicked(ui, id, r);
    uint32_t bg = primary ? WACCENT : WPANEL_BG;
    if (ui_hover(ui, r))
        bg = rgb_mix(bg, 0xFFFFFF, primary ? 28 : 16);
    if (ui->active == id && ui->down)
        bg = rgb_mix(bg, 0x000000, 50);
    gfx_rrect(s, r.x, r.y, r.w, r.h, WCTRL_RADIUS, bg, 255);
    if (!primary)
        gfx_rrect_outline(s, r.x, r.y, r.w, r.h, WCTRL_RADIUS, WBORDER, 255);
    text_draw_center(s, r, &font_ui, label, primary ? THEME_ACCENT_INK : WTEXT);
    return fire;
}

bool ui_tool_button(struct ui *ui, int id, struct rect r, const struct image *icon, const char *label)
{
    struct surface *s = &ui->win->s;
    bool fire = clicked(ui, id, r);
    if (ui_hover(ui, r))
        gfx_rrect(s, r.x, r.y, r.w, r.h, WCTRL_RADIUS, 0xFFFFFF, ui->active == id ? 30 : 18);
    int x = r.x + 8;
    if (icon) {
        gfx_image(s, x, r.y + (r.h - icon->h) / 2, icon, 255);
        x += icon->w + 6;
    }
    if (label)
        text_draw(s, x, r.y + (r.h - font_ui.line_h) / 2, &font_ui, label, WTEXT);
    return fire;
}

bool ui_row(struct ui *ui, int id, struct rect r, bool selected)
{
    struct surface *s = &ui->win->s;
    bool in = ui_hover(ui, r);
    if (selected)
        gfx_rrect(s, r.x, r.y, r.w, r.h, WCTRL_RADIUS, WACCENT, 70);
    else if (in)
        gfx_rrect(s, r.x, r.y, r.w, r.h, WCTRL_RADIUS, 0xFFFFFF, 14);
    (void)id;
    return ui->pressed && in;
}

bool ui_textbox(struct ui *ui, int id, struct rect r, char *buf, int cap, const char *placeholder)
{
    struct surface *s = &ui->win->s;
    if (ui->pressed)
        ui->focus = ui_hover(ui, r) ? id : (ui->focus == id ? 0 : ui->focus);
    bool focused = ui->focus == id;
    bool enter = false;
    if (focused && ui->key) {
        int len = (int)strlen(buf);
        int k = ui->key;
        if (k == '\b' || k == 127) {
            if (len)
                buf[len - 1] = 0;
            ui->key = 0;
        } else if (k == '\n' || k == '\r') {
            enter = true;
            ui->key = 0;
        } else if (k >= 32 && k < 256 && k != 127 && len < cap - 1) {
            buf[len] = (char)k;
            buf[len + 1] = 0;
            ui->key = 0;
        }
    }
    gfx_rrect(s, r.x, r.y, r.w, r.h, WCTRL_RADIUS, WFIELD_BG, 255);
    gfx_rrect_outline(s, r.x, r.y, r.w, r.h, WCTRL_RADIUS, focused ? WACCENT : WBORDER, 255);
    int ty = r.y + (r.h - font_ui.line_h) / 2;
    struct surface clip = *s;
    clip.clip = rect_intersect(s->clip, rect_inset(r, 2));
    if (buf[0]) {
        int w = text_width(&font_ui, buf);
        int x = r.x + 10;
        if (w > r.w - 24)
            x = r.x + r.w - 14 - w;           /* keep the end of long text visible */
        text_draw(&clip, x, ty, &font_ui, buf, WTEXT);
        if (focused)
            gfx_fill(&clip, x + w + 1, ty + 1, 1, font_ui.line_h - 1, WTEXT);
    } else {
        if (placeholder)
            text_draw(&clip, r.x + 10, ty, &font_ui, placeholder, WTEXT_DIM);
        if (focused)
            gfx_fill(&clip, r.x + 10, ty + 1, 1, font_ui.line_h - 1, WTEXT);
    }
    return enter;
}

bool ui_toggle(struct ui *ui, int id, struct rect r, bool *value)
{
    struct surface *s = &ui->win->s;
    bool fire = clicked(ui, id, r);
    if (fire)
        *value = !*value;
    int h = r.h, w = r.w;
    gfx_rrect(s, r.x, r.y, w, h, h / 2, *value ? WACCENT : THEME_SURFACE_RAISED, 255);
    int kx = *value ? r.x + w - h + 3 : r.x + 3;
    gfx_circle_aa(s, kx + (h - 6) / 2, r.y + h / 2, (h - 6) / 2, 0xFFFFFF, 255);
    return fire;
}

void ui_panel(struct surface *s, struct rect r)
{
    gfx_rrect(s, r.x, r.y, r.w, r.h, WPANEL_RADIUS, WPANEL_BG, 255);
    gfx_rrect_outline(s, r.x, r.y, r.w, r.h, WPANEL_RADIUS, WBORDER, 255);
}
