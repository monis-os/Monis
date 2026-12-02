/* The boot console: a terminal drawn either in VGA text mode (80x25) or as
 * text on the framebuffer. Row 0 is the status bar. Once the desktop starts
 * it stops drawing, but keeps collecting kernel messages. */
#include "drivers.h"
#include "term.h"
#include "gfx.h"
#include "arch.h"
#include "lib.h"

#define MAX_COLS 160
#define MAX_ROWS 80
#define HISTORY  400

static volatile uint16_t *const vga = (volatile uint16_t *)(HHDM_BASE + 0xB8000);

static struct term con;
static uint16_t cells[MAX_COLS * MAX_ROWS];
static uint16_t hist[HISTORY * MAX_COLS];
static bool fbmode, suspended;
static int fb_cur_x = -1, fb_cur_y = -1;

/* ---- VGA text backend ---- */

static void vga_cursor(struct term *t)
{
    if (suspended)
        return;
    if (term_cursor_visible(t)) {
        uint16_t pos = (uint16_t)((t->cy + 1) * 80 + t->cx);
        outb(0x3D4, 0x0A);
        outb(0x3D5, 14);
        outb(0x3D4, 0x0B);
        outb(0x3D5, 15);
        outb(0x3D4, 0x0F);
        outb(0x3D5, pos & 0xFF);
        outb(0x3D4, 0x0E);
        outb(0x3D5, pos >> 8);
    } else {
        outb(0x3D4, 0x0A);
        outb(0x3D5, 0x20);
    }
}

static void vga_draw(struct term *t, int x, int y)
{
    if (!suspended)
        vga[(y + 1) * 80 + x] = t->cells[y * t->cols + x];
}

static void vga_refresh(struct term *t)
{
    if (suspended)
        return;
    for (int y = 0; y < t->rows; y++)
        for (int x = 0; x < t->cols; x++)
            vga[(y + 1) * 80 + x] = term_view_cell(t, x, y);
}

static const struct term_ops vga_ops = { vga_draw, vga_refresh, vga_cursor };

/* ---- framebuffer text backend ---- */

static void fb_cell(struct term *t, int x, int y, bool cursor)
{
    uint16_t c = term_view_cell(t, x, y);
    uint32_t fg = term_palette[(c >> 8) & 15], bg = term_palette[(c >> 12) & 15];
    if (cursor) {
        uint32_t tmp = fg;
        fg = bg;
        bg = tmp;
    }
    fb_glyph_front(x * 8, (y + 1) * 16, (uint8_t)c, fg, bg);
}

static void fbc_cursor(struct term *t)
{
    if (suspended)
        return;
    if (fb_cur_x >= 0 && fb_cur_x < t->cols && fb_cur_y < t->rows)
        fb_cell(t, fb_cur_x, fb_cur_y, false);
    fb_cur_x = -1;
    if (term_cursor_visible(t)) {
        fb_cell(t, t->cx, t->cy, true);
        fb_cur_x = t->cx;
        fb_cur_y = t->cy;
    }
}

static void fbc_draw(struct term *t, int x, int y)
{
    if (!suspended)
        fb_cell(t, x, y, false);
}

static void fbc_refresh(struct term *t)
{
    if (suspended)
        return;
    for (int y = 0; y < t->rows; y++)
        for (int x = 0; x < t->cols; x++)
            fb_cell(t, x, y, false);
    fb_cur_x = -1;
}

static const struct term_ops fb_ops = { fbc_draw, fbc_refresh, fbc_cursor };

/* ---- public API ---- */

void console_init(void)
{
    fbmode = fb_early_init();
    int cols = 80, rows = 24;
    if (fbmode) {
        cols = MIN(fb_width() / 8, MAX_COLS);
        rows = MIN(fb_height() / 16 - 1, MAX_ROWS);
        fb_fill_front(0, 0, fb_width(), fb_height(), term_palette[0]);
    } else {
        /* Turn off the blink attribute so all 16 background colors are usable. */
        (void)inb(0x3DA);
        outb(0x3C0, 0x30);
        uint8_t mode = inb(0x3C1);
        outb(0x3C0, mode & (uint8_t)~0x08);
    }
    term_init(&con, cols, rows, cells, hist, HISTORY, fbmode ? &fb_ops : &vga_ops, NULL);
    console_set_status("", 0x1F);
    if (con.ops->refresh)
        con.ops->refresh(&con);
    con.ops->cursor(&con);
}

void console_putc(char c)
{
    term_write(&con, &c, 1);
}

void console_write(const char *s, size_t n)
{
    term_write(&con, s, n);
}

void console_set_status(const char *text, uint8_t attr)
{
    if (suspended)
        return;
    int cols = fbmode ? con.cols : 80;
    int i = 0;
    for (; i < cols && text[i]; i++) {
        if (fbmode)
            fb_glyph_front(i * 8, 0, (uint8_t)text[i], term_palette[attr & 15], term_palette[attr >> 4]);
        else
            vga[i] = (uint16_t)(uint8_t)text[i] | ((uint16_t)attr << 8);
    }
    for (; i < cols; i++) {
        if (fbmode)
            fb_glyph_front(i * 8, 0, ' ', term_palette[attr & 15], term_palette[attr >> 4]);
        else
            vga[i] = (uint16_t)' ' | ((uint16_t)attr << 8);
    }
}

void console_scroll_view(int lines)
{
    term_scroll_view(&con, lines);
}

bool console_scrolled_back(void)
{
    return con.view > 0;
}

int console_rows(void) { return con.rows; }
int console_cols(void) { return con.cols; }
struct term *console_term(void) { return &con; }

void console_suspend(void)
{
    suspended = true;
}
