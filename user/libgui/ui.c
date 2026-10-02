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
#define WROW_RADIUS   THEME_RADIUS_ROW
#define WPANEL_RADIUS THEME_RADIUS_PANEL
#define WACCENT       THEME_ACCENT
#define WPANEL_BG     THEME_SURFACE_WINDOW    /* panels/sheets: surface.window */
#define WRAISED_BG    THEME_SURFACE_RAISED    /* buttons/fields/list hover: surface.raised */
#define WSIDEBAR_BG   THEME_SURFACE_RAIL       /* Settings/Files sidebar: surface.rail */
#define WFIELD_BG     THEME_SURFACE_RAISED
#define WTEXT         THEME_TEXT
#define WTEXT_HI      THEME_TEXT_HI
#define WTEXT_DIM     THEME_TEXT_DIM
#define WTEXT_FAINT   THEME_TEXT_FAINT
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
    /* docs/design/rail.md #7: buttons are surface.raised; primary = accent
     * bg + accent.ink text; hover lightens. */
    uint32_t bg = primary ? WACCENT : WRAISED_BG;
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
    /* docs/design/rail.md #7: list rows -- hover surface.raised, selection
     * accent.soft (+ the caller tints its own label text.hi). */
    if (selected)
        gfx_rrect(s, r.x, r.y, r.w, r.h, WROW_RADIUS, WACCENT, THEME_ACCENT_SOFT_A);
    else if (in)
        gfx_rrect(s, r.x, r.y, r.w, r.h, WROW_RADIUS, WRAISED_BG, 255);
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
    /* docs/design/rail.md #7: text fields are surface.raised, 1px line,
     * focus = a 2px accent ring; placeholder text.faint. */
    gfx_rrect(s, r.x, r.y, r.w, r.h, WCTRL_RADIUS, WFIELD_BG, 255);
    if (focused) {
        gfx_rrect_outline(s, r.x, r.y, r.w, r.h, WCTRL_RADIUS, WACCENT, 255);
        gfx_rrect_outline(s, r.x - 1, r.y - 1, r.w + 2, r.h + 2, WCTRL_RADIUS + 1, WACCENT, 130);
    } else {
        gfx_rrect_outline(s, r.x, r.y, r.w, r.h, WCTRL_RADIUS, WBORDER, 255);
    }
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
            text_draw(&clip, r.x + 10, ty, &font_ui, placeholder, WTEXT_FAINT);
        if (focused)
            gfx_fill(&clip, r.x + 10, ty + 1, 1, font_ui.line_h - 1, WTEXT);
    }
    return enter;
}

/* Sliders (docs/design/rail.md #7): a 4px track line, accent fill up to the
 * value, a 14px knob. `value` is 0..1 and updated while the pointer drags
 * inside the knob's row; `enabled` false shows a disabled, inert control
 * (used by the Status sheet's Sound slider until a sound driver exists). */
bool ui_slider(struct ui *ui, int id, struct rect r, float *value, bool enabled)
{
    struct surface *s = &ui->win->s;
    if (*value < 0) *value = 0;
    if (*value > 1) *value = 1;
    int cy = r.y + r.h / 2;
    int knob = 14;
    int track_x0 = r.x + knob / 2, track_w = r.w - knob;
    bool changed = false;
    if (enabled) {
        bool in = ui_hover(ui, r);
        if (ui->pressed && in)
            ui->active = id;
        if (ui->active == id && ui->down) {
            float v = (float)(ui->mx - track_x0) / (float)track_w;
            *value = v < 0 ? 0 : v > 1 ? 1 : v;
            changed = true;
        }
    }
    int fillw = (int)(track_w * *value);
    uint32_t track_c = enabled ? WBORDER : rgb_mix(WBORDER, WPANEL_BG, 40);
    uint32_t fill_c = enabled ? WACCENT : WTEXT_FAINT;
    gfx_fill(s, track_x0, cy - 2, track_w, 4, track_c);
    if (fillw > 0)
        gfx_fill(s, track_x0, cy - 2, fillw, 4, fill_c);
    int kx = track_x0 + fillw;
    gfx_circle_aa(s, kx, cy, knob / 2, enabled ? 0xFFFFFF : WTEXT_FAINT, 255);
    return changed;
}

/* Section header (docs/design/rail.md #7): 11px caps, text.dim. */
void ui_section(struct surface *s, int x, int y, const char *label)
{
    text_draw(s, x, y, &font_caps, label, WTEXT_DIM);
}

/* The 200px sidebar surface used by Settings and Files
 * (docs/design/rail.md #7: "Sidebars ... surface.rail colour, 200px"). */
void ui_sidebar(struct surface *s, struct rect r)
{
    gfx_fill(s, r.x, r.y, r.w, r.h, WSIDEBAR_BG);
    gfx_fill(s, r.x + r.w - 1, r.y, 1, r.h, WBORDER);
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
