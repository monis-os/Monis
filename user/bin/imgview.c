/* user/bin/imgview.c - a small image viewer: PNG / JPEG / GIF scaled to fit the window. */
#include <gui.h>
#include <image.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <monis.h>
#include <monis/i18n.h>

static struct bitmap orig, scaled;
static int scaled_for_w, scaled_for_h;

static void draw(struct ui *ui, const char *name)
{
    struct surface *s = &ui->win->s;
    gfx_fill(s, 0, 0, s->w, s->h, THEME_BG_BASE);
    int bar = 36;
    int aw = s->w - 32, ah = s->h - bar - 32;
    if (aw < 16 || ah < 16)
        return;
    if (scaled_for_w != aw || scaled_for_h != ah) {
        bitmap_free(&scaled);
        int dw = orig.w, dh = orig.h;
        if (dw > aw || dh > ah) {
            if ((long)orig.w * ah > (long)orig.h * aw) {
                dw = aw;
                dh = orig.h * aw / orig.w;
            } else {
                dh = ah;
                dw = orig.w * ah / orig.h;
            }
        }
        if (dw < 1) dw = 1;
        if (dh < 1) dh = 1;
        if (dw == orig.w && dh == orig.h) {
            scaled.w = dw;
            scaled.h = dh;
            scaled.px = malloc((size_t)dw * dh * 4);
            if (scaled.px)
                memcpy(scaled.px, orig.px, (size_t)dw * dh * 4);
        } else {
            bitmap_scale(&orig, &scaled, dw, dh);
        }
        scaled_for_w = aw;
        scaled_for_h = ah;
    }
    if (scaled.px) {
        int x0 = 16 + (aw - scaled.w) / 2, y0 = 16 + (ah - scaled.h) / 2;
        for (int y = 0; y < scaled.h; y++)
            for (int x = 0; x < scaled.w; x++) {
                uint32_t p = scaled.px[y * scaled.w + x];
                uint32_t a = p >> 24;
                uint32_t bg = THEME_BG_BASE;
                uint32_t r = (((p >> 16) & 0xFF) * a + ((bg >> 16) & 0xFF) * (255 - a)) / 255;
                uint32_t g = (((p >> 8) & 0xFF) * a + ((bg >> 8) & 0xFF) * (255 - a)) / 255;
                uint32_t b = ((p & 0xFF) * a + (bg & 0xFF) * (255 - a)) / 255;
                gfx_pixel(s, x0 + x, y0 + y, (r << 16) | (g << 8) | b);
            }
        gfx_rrect_outline(s, x0, y0, scaled.w, scaled.h, 2, THEME_LINE, 255);
    }
    char cap[160];
    snprintf(cap, sizeof cap, "%s   |   %d x %d", name, orig.w, orig.h);
    text_draw_fit(s, 16, s->h - bar + (bar - font_ui.line_h) / 2, s->w - 32, &font_ui, cap, THEME_TEXT_DIM);
}

int main(int argc, char **argv)
{
    if (argc < 2)
        return 1;
    FILE *f = fopen(argv[1], "r");
    if (!f)
        return 1;
    size_t cap = 1 << 20, n = 0;
    uint8_t *data = malloc(cap);
    while (data) {
        size_t got = fread(data + n, 1, cap - n, f);
        n += got;
        if (n < cap)
            break;
        cap *= 2;
        if (cap > (16u << 20))
            break;
        data = realloc(data, cap);
    }
    fclose(f);
    if (!data || image_decode(data, n, &orig, 8000000) != 0)
        return 1;
    free(data);
    const char *base = strrchr(argv[1], '/');
    base = base ? base + 1 : argv[1];

    struct window w;
    struct ui ui = { 0 };
    char title[96];
    snprintf(title, sizeof title, T("Image - %s"), base);
    int ww = orig.w + 32 > 960 ? 960 : orig.w + 32;
    int wh = orig.h + 36 + 32 > 640 ? 640 : orig.h + 36 + 32;
    if (ww < 480) ww = 480;
    if (wh < 360) wh = 360;
    if (win_open(&w, title, ww, wh, ICON_FILES, WIN_RESIZABLE) < 0)
        return 1;
    sys_win_ctl(w.id, WINCTL_SET_MIN, (unsigned long)((360 << 16) | 260));
    ui.win = &w;
    draw(&ui, base);
    ui_end(&ui);
    win_present(&w);
    for (;;) {
        struct win_event ev;
        int r = win_wait(&w, &ev, 3000);
        if (r < 0)
            break;
        if (r > 0) {
            if (ev.type == WEV_CLOSE || (ev.type == WEV_KEY && ev.key == 27))
                break;
            ui_feed(&ui, &ev);
        }
        draw(&ui, base);
        ui_end(&ui);
        win_present(&w);
    }
    win_close(&w);
    return 0;
}
