/* A small immediate-mode toolkit: every frame the program redraws its window
 * and asks each widget whether it was used. */
#include <gui.h>
#include <monis/utf8.h>
#include <string.h>
#include <stdio.h>
#include <unistd.h>
#include <sys/stat.h>
#include <monis.h>
#include <monis/theme.h>
#include <monis/i18n.h>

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
        ui->mmods = ev->mods;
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
    case WEV_CONTEXT:
        ui->mx = ev->x;
        ui->my = ev->y;
        ui->rpressed = true;
        ui->mmods = ev->mods;
        break;
    case WEV_KEY:
        ui->key = ev->key;
        ui->cp = ev->cp;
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

void ui_cursor(struct ui *ui, int shape)
{
    ui->want_cursor = shape;
}

bool ui_blocked(struct ui *ui)
{
    return ui->modal && !ui->in_modal;
}

int ui_timeout(struct ui *ui, int normal_ms)
{
    bool a = ui->anim;
    ui->anim = false;
    return a ? 16 : normal_ms;
}

void ui_end(struct ui *ui)
{
    if (ui->win && ui->win->open && ui->want_cursor != ui->set_cursor) {
        sys_win_ctl(ui->win->id, WINCTL_CURSOR, (unsigned long)ui->want_cursor);
        ui->set_cursor = ui->want_cursor;
    }
    ui->want_cursor = 0;
    ui->in_modal = false;
    ui->rpressed = false;
    ui->pressed = ui->released = ui->dbl = false;
    ui->key = 0;
    ui->cp = 0;
    ui->wheel = 0;
    if (!ui->down)
        ui->active = 0;
}

bool ui_hover(struct ui *ui, struct rect r)
{
    if (ui->modal && !ui->in_modal)
        return false;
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
    if (fire)
        sound_play("click");                   /* WP-293: soft click; the kernel rate limits */
    if (ui_hover(ui, r))
        ui_cursor(ui, CURSOR_HAND);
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
    text_draw_center(s, r, &font_ui, T(label), primary ? THEME_ACCENT_INK : WTEXT);
    return fire;
}

bool ui_tool_button(struct ui *ui, int id, struct rect r, const struct image *icon, const char *label)
{
    struct surface *s = &ui->win->s;
    bool fire = clicked(ui, id, r);
    if (ui_hover(ui, r))
        ui_cursor(ui, CURSOR_HAND);
    if (ui_hover(ui, r))
        gfx_rrect(s, r.x, r.y, r.w, r.h, WCTRL_RADIUS, 0xFFFFFF, ui->active == id ? 30 : 18);
    int x = r.x + 8;
    if (icon) {
        gfx_image(s, x, r.y + (r.h - icon->h) / 2, icon, 255);
        x += icon->w + 6;
    }
    if (label)
        text_draw(s, x, r.y + (r.h - font_ui.line_h) / 2, &font_ui, T(label), WTEXT);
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
    if (ui_hover(ui, r))
        ui_cursor(ui, CURSOR_TEXT);
    if (focused && (ui->key || ui->cp) && (!ui->modal || ui->in_modal)) {
        int len = (int)strlen(buf);
        int k = ui->key;
        if (k == '\b' || k == 127) {
            if (len)
                buf[utf8_prev(buf, len)] = 0;               /* WP-290: one character */
            ui->key = 0;
        } else if (k == '\n' || k == '\r') {
            enter = true;
            ui->key = 0;
        } else if (ui_char(ui)) {
            char u[4];
            int n = utf8_encode(ui_char(ui), u);
            if (len + n < cap) {
                memcpy(buf + len, u, (size_t)n);
                buf[len + n] = 0;
            }
            ui->key = 0;
            ui->cp = 0;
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
            text_draw(&clip, r.x + 10, ty, &font_ui, T(placeholder), WTEXT_FAINT);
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
        if (in)
            ui_cursor(ui, CURSOR_HAND);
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
    text_draw(s, x, y, &font_caps, T(label), WTEXT_DIM);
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
        sound_play("click");
    if (ui_hover(ui, r))
        ui_cursor(ui, CURSOR_HAND);
    if (fire)
        *value = !*value;
    int h = r.h, w = r.w;
    gfx_rrect(s, r.x, r.y, w, h, h / 2, *value ? WACCENT : 0x3C4252, 255);   /* off track must read against the card */
    int kx = *value ? r.x + w - h + 3 : r.x + 3;
    gfx_circle_aa(s, kx + (h - 6) / 2, r.y + h / 2, (h - 6) / 2, 0xFFFFFF, 255);
    return fire;
}

void ui_panel(struct surface *s, struct rect r)
{
    gfx_rrect(s, r.x, r.y, r.w, r.h, WPANEL_RADIUS, WPANEL_BG, 255);
    gfx_rrect_outline(s, r.x, r.y, r.w, r.h, WPANEL_RADIUS, WBORDER, 255);
}

/* ---- text wrapping ---- */

/* Splits text into lines no wider than maxw (at spaces, or mid-word when a word is
 * too long); '\n' forces a break. Returns the number of lines written. */
int ui_text_wrap(const struct font *f, const char *text, int maxw, int *starts, int *lens, int max_lines)
{
    int n = 0, i = 0, len = (int)strlen(text);
    while (i <= len && n < max_lines) {
        int line_start = i, last_space = -1, w = 0, j = i;
        while (j < len && text[j] != '\n') {
            int adv = f->glyphs[(uint8_t)text[j]].adv;
            if (w + adv > maxw && j > line_start) {
                if (last_space > line_start)
                    j = last_space;
                break;
            }
            if (text[j] == ' ')
                last_space = j;
            w += adv;
            j++;
        }
        starts[n] = line_start;
        lens[n] = j - line_start;
        n++;
        if (j < len && (text[j] == '\n' || text[j] == ' '))
            j++;
        if (j >= len)
            break;
        i = j;
    }
    return n;
}

/* ---- clipboard ---- */

void ui_clip_set(const char *text)
{
    mkdir("/tmp", 0777);
    FILE *f = fopen("/tmp/.clipboard", "w");
    if (!f)
        return;
    fputs(text, f);
    fclose(f);
}

int ui_clip_get(char *out, int cap)
{
    out[0] = 0;
    FILE *f = fopen("/tmp/.clipboard", "r");
    if (!f)
        return 0;
    int n = (int)fread(out, 1, (size_t)cap - 1, f);
    out[n > 0 ? n : 0] = 0;
    fclose(f);
    return n > 0 ? n : 0;
}

/* ---- popover context menu ---- */

#define MENU_ROW_H 32
#define MENU_SEP_H 9
#define MENU_PAD   6
#define POPUP_ANIM_MS 130

static int menu_item_h(const struct ui_menu *m, int i) { return m->it[i].sep ? MENU_SEP_H : MENU_ROW_H; }

static struct rect menu_row(const struct ui_menu *m, int i)
{
    int y = m->y + MENU_PAD;
    for (int k = 0; k < i; k++)
        y += menu_item_h(m, k);
    return (struct rect){ m->x + MENU_PAD, y, m->w - 2 * MENU_PAD, menu_item_h(m, i) };
}

static int popup_ease(int64_t t0)
{
    int64_t t = uptime_ms() - t0;
    int p = t >= POPUP_ANIM_MS ? 256 : (int)(t * 256 / POPUP_ANIM_MS);
    return 256 - (256 - p) * (256 - p) / 256;
}

void ui_menu_show(struct ui *ui, struct ui_menu *m, int x, int y, const struct ui_menu_item *items, int n)
{
    sound_play("menu_open");                    /* WP-293 */
    if (n > UI_MENU_MAX)
        n = UI_MENU_MAX;
    memcpy(m->it, items, (size_t)n * sizeof items[0]);
    m->n = n;
    int w = 0, h = 2 * MENU_PAD;
    for (int i = 0; i < n; i++) {
        h += m->it[i].sep ? MENU_SEP_H : MENU_ROW_H;
        if (!m->it[i].sep) {
            int lw = text_width(&font_ui, T(m->it[i].label));
            if (m->it[i].shortcut && m->it[i].shortcut[0])
                lw += text_width(&font_ui, m->it[i].shortcut) + 28;
            if (lw > w)
                w = lw;
        }
    }
    m->w = w + 40 + 18 + 2 * MENU_PAD;
    if (m->w < 200)
        m->w = 200;
    m->h = h;
    struct surface *s = &ui->win->s;
    m->x = x + m->w > s->w - 6 ? s->w - m->w - 6 : x;
    if (m->x < 6)
        m->x = 6;
    m->y = y + h > s->h - 6 ? y - h : y;
    if (m->y < 6)
        m->y = 6;
    m->sel = -1;
    m->last_mx = ui->mx;
    m->last_my = ui->my;
    m->t0 = uptime_ms();
    m->fresh = true;
    m->open = true;
    ui->modal = true;
}

static void menu_close(struct ui *ui, struct ui_menu *m)
{
    m->open = false;
    ui->modal = false;
}

int ui_menu_run(struct ui *ui, struct ui_menu *m)
{
    if (!m->open)
        return 0;
    struct surface *s = &ui->win->s;
    ui->in_modal = true;
    int chosen = 0;
    struct rect box = { m->x, m->y, m->w, m->h };
    bool inside = rect_contains(box, ui->mx, ui->my);
    int hover = -1;
    for (int i = 0; i < m->n && inside; i++)
        if (!m->it[i].sep && rect_contains(menu_row(m, i), ui->mx, ui->my))
            hover = i;
    if (hover >= 0 && (ui->mx != m->last_mx || ui->my != m->last_my))
        m->sel = hover;
    m->last_mx = ui->mx;
    m->last_my = ui->my;
    int k = ui->key;
    if (k == WK_UP || k == WK_DOWN) {
        int step = k == WK_UP ? -1 : 1, i = m->sel;
        for (int t = 0; t < m->n; t++) {
            i = i < 0 ? (step > 0 ? 0 : m->n - 1) : (i + step + m->n) % m->n;
            if (!m->it[i].sep && !m->it[i].disabled)
                break;
        }
        m->sel = i;
        ui->key = 0;
    } else if (k == '\n' || k == '\r') {
        if (m->sel >= 0 && !m->it[m->sel].disabled)
            chosen = m->it[m->sel].id;
        menu_close(ui, m);
        ui->key = 0;
    } else if (k == 27) {
        menu_close(ui, m);
        ui->key = 0;
    }
    if (m->open && !m->fresh && (ui->pressed || ui->rpressed)) {
        if (ui->pressed && hover >= 0 && !m->it[hover].disabled)
            chosen = m->it[hover].id;
        menu_close(ui, m);
    }
    m->fresh = false;
    if (chosen)
        sound_play("menu_select");              /* WP-293 */
    if (!m->open)
        return chosen;
    int e = popup_ease(m->t0);
    if (e < 256)
        ui->anim = true;
    int a = e > 255 ? 255 : e;
    int dy = (256 - e) * 6 / 256;
    gfx_shadow(s, m->x, m->y + dy + 4, m->w, m->h, 10, THEME_SHADOW_SIZE_POPOVER, a * THEME_SHADOW_ALPHA_POPOVER / 255);
    gfx_rrect(s, m->x, m->y + dy, m->w, m->h, 10, THEME_SURFACE_OVERLAY, a);
    gfx_rrect_outline(s, m->x, m->y + dy, m->w, m->h, 10, WBORDER, a);
    for (int i = 0; i < m->n; i++) {
        struct rect r = menu_row(m, i);
        r.y += dy;
        if (m->it[i].sep) {
            gfx_blend(s, r.x + 6, r.y + r.h / 2, r.w - 12, 1, WBORDER, a);
            continue;
        }
        bool dis = m->it[i].disabled;
        if (i == m->sel && !dis)
            gfx_rrect(s, r.x, r.y, r.w, r.h, 6, WRAISED_BG, a);
        if (m->it[i].icon >= 0)
            gfx_image_tint(s, r.x + 10, r.y + (r.h - 20) / 2, &icons[m->it[i].icon][ICON_32],
                           dis ? WTEXT_FAINT : (i == m->sel ? WTEXT_HI : WTEXT_DIM), a);
        text_draw_a(s, r.x + 40, r.y + (r.h - font_ui.line_h) / 2, &font_ui, T(m->it[i].label), dis ? WTEXT_FAINT : WTEXT_HI, a);
        if (m->it[i].shortcut && m->it[i].shortcut[0]) {
            int sw = text_width(&font_ui, m->it[i].shortcut);
            text_draw_a(s, r.x + r.w - sw - 12, r.y + (r.h - font_ui.line_h) / 2, &font_ui, m->it[i].shortcut, WTEXT_FAINT, a);
        }
    }
    if (hover >= 0)
        ui_cursor(ui, CURSOR_ARROW);
    return chosen;
}

/* ---- modal dialog sheet ---- */

void ui_dialog_show(struct ui *ui, struct ui_dialog *d, const char *title, const char *body,
                    const char *primary, const char *secondary, const char *tertiary)
{
    memset(d, 0, sizeof *d);
    strncpy(d->title, title ? T(title) : "", sizeof d->title - 1);
    strncpy(d->body, body ? T(body) : "", sizeof d->body - 1);
    if (primary)
        strncpy(d->btn[0], T(primary), sizeof d->btn[0] - 1);
    if (secondary)
        strncpy(d->btn[1], T(secondary), sizeof d->btn[1] - 1);
    if (tertiary)
        strncpy(d->btn[2], T(tertiary), sizeof d->btn[2] - 1);
    d->t0 = uptime_ms();
    d->fresh = true;
    d->open = true;
    ui->modal = true;
    if (title) {                       /* WP-228/293: dialogs have a sound: error, warning, question or information */
        static const char *const bad[] = { "error", "couldn", "cannot", "can't", "failed", "unable", "wrong" };
        static const char *const warn[] = { "warning", "permanently", "discard", "overwrite", "unsaved", "delete" };
        char low[64];
        size_t n = 0;
        for (; title[n] && n < sizeof low - 1; n++)
            low[n] = (char)(title[n] >= 'A' && title[n] <= 'Z' ? title[n] + 32 : title[n]);
        low[n] = 0;
        const char *snd = secondary ? (n && low[n - 1] == '?' ? "question" : NULL) : "info";
        for (size_t i = 0; i < sizeof warn / sizeof warn[0]; i++)
            if (strstr(low, warn[i]))
                snd = "warning";
        for (size_t i = 0; i < sizeof bad / sizeof bad[0]; i++)
            if (strstr(low, bad[i]))
                snd = "error";
        if (snd)
            sound_play(snd);
    }
    ui->focus = 0;
}

int ui_dialog_run(struct ui *ui, struct ui_dialog *d)
{
    if (!d->open)
        return 0;
    struct surface *s = &ui->win->s;
    ui->in_modal = true;
    int result = 0;
    int last = d->btn[2][0] ? 3 : d->btn[1][0] ? 2 : 1;
    if (ui->key == '\n' || ui->key == '\r') {
        result = 1;
        ui->key = 0;
    } else if (ui->key == 27) {
        result = last;
        ui->key = 0;
    }
    int e = popup_ease(d->t0);
    if (e < 256)
        ui->anim = true;
    int a = e > 255 ? 255 : e;
    gfx_blend(s, 0, 0, s->w, s->h, 0x000000, 150 * a / 255);
    int sw = s->w - 40 < 420 ? s->w - 40 : 420;
    int starts[12], lens[12];
    int nl = ui_text_wrap(&font_ui, d->body, sw - 48, starts, lens, 12);
    int sh = 24 + 22 + 12 + nl * 19 + 22 + 34 + 22;
    int sx = (s->w - sw) / 2, sy = (s->h - sh) / 2 - 10 + (256 - e) * 10 / 256;
    gfx_shadow(s, sx, sy + 8, sw, sh, 12, 40, a * 130 / 255);
    gfx_rrect(s, sx, sy, sw, sh, 12, THEME_SURFACE_OVERLAY, a);
    gfx_rrect_outline(s, sx, sy, sw, sh, 12, WBORDER, a);
    /* WP-273: the status icon (LumOS Studio: top-left, y 22 inside the dialog, 2 px higher than the
     * first draft); the title sits to its right */
    bool bad = false;                                  /* error-ish titles get the red icon */
    {
        static const char *const words[] = { "error", "warning", "couldn", "cannot", "can't", "failed", "unable", "wrong" };
        char low[64];
        size_t n = 0;
        for (; d->title[n] && n < sizeof low - 1; n++)
            low[n] = (char)(d->title[n] >= 'A' && d->title[n] <= 'Z' ? d->title[n] + 32 : d->title[n]);
        low[n] = 0;
        for (size_t i = 0; i < sizeof words / sizeof words[0]; i++)
            if (strstr(low, words[i]))
                bad = true;
    }
    gfx_image_tint(s, sx + 24, sy + 22, &icons[ICON_INFO][ICON_40], bad ? 0xF08A90 : 0x8FB4F0, a);
    text_draw_a(s, sx + 24 + 24 + 12, sy + 22 + (24 - font_title.line_h) / 2, &font_title, d->title, WTEXT_HI, a);
    int ty = sy + 22 + 12 + 14;
    for (int i = 0; i < nl; i++) {
        char line[128];
        int n = lens[i] < 127 ? lens[i] : 127;
        memcpy(line, d->body + starts[i], (size_t)n);
        line[n] = 0;
        text_draw_a(s, sx + 24, ty + i * 19, &font_ui, line, WTEXT, a);
    }
    /* buttons: tertiary | secondary | primary, right-aligned */
    int bx = sx + sw - 24, by = sy + sh - 22 - 34;
    for (int b = 0; b < 3; b++) {
        if (!d->btn[b][0])
            continue;
        int bw = text_width(&font_ui, d->btn[b]) + 36;
        if (bw < 88)
            bw = 88;
        bx -= bw;
        if (ui_button(ui, 9100 + b, (struct rect){ bx, by, bw, 34 }, d->btn[b], b == 0) && !d->fresh)
            result = b + 1;
        bx -= 10;
    }
    d->fresh = false;
    if (result) {
        d->open = false;
        ui->modal = false;
    }
    return result;
}

/* ---- scroll area with a hover scrollbar ---- */

void ui_scroll_area(struct ui *ui, int id, struct rect area, int content_h, int *scroll)
{
    struct surface *s = &ui->win->s;
    int max = content_h > area.h ? content_h - area.h : 0;
    static int grab;
    bool over = ui_hover(ui, area);
    if (over && ui->wheel)
        *scroll -= ui->wheel * 48;
    if (max > 0) {
        int th = area.h * area.h / content_h;
        if (th < 28)
            th = 28;
        int span = area.h - th;
        int ty = area.y + (max ? span * *scroll / max : 0);
        struct rect hit = { area.x + area.w - 16, area.y, 16, area.h };
        struct rect thumb = { area.x + area.w - 9, ty, 6, th };
        bool on_thumb = ui_hover(ui, (struct rect){ hit.x, ty, hit.w, th });
        if (ui->pressed && ui_hover(ui, hit)) {
            if (on_thumb) {
                ui->active = id;
                grab = ui->my - ty;
            } else {
                *scroll += ui->my < ty ? -area.h * 3 / 4 : area.h * 3 / 4;
            }
        }
        if (ui->active == id && ui->down && span > 0) {
            *scroll = (ui->my - grab - area.y) * max / span;
            ty = area.y + span * (*scroll < 0 ? 0 : *scroll > max ? max : *scroll) / max;
            thumb.y = ty;
        }
        if (*scroll < 0)
            *scroll = 0;
        if (*scroll > max)
            *scroll = max;
        ty = area.y + span * *scroll / max;
        thumb.y = ty;
        if (over || ui->active == id) {
            uint32_t c = (on_thumb || ui->active == id) ? WTEXT_DIM : WTEXT_FAINT;
            gfx_rrect(s, thumb.x, thumb.y, thumb.w, thumb.h, 3, c, 210);
        }
    } else {
        *scroll = 0;
    }
}
