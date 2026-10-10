/* VT100/ANSI terminal emulation shared by every screen: the VGA text
 * console, the framebuffer console and each GUI terminal window. */
#include "term.h"
#include <monis/utf8.h>
#include <monis/gfx.h>
#include "lib.h"

enum { S_NORMAL, S_ESC, S_CSI };

/* ANSI color order -> VGA palette index */
static const uint8_t ansi_to_vga[8] = { 0, 4, 2, 6, 1, 5, 3, 7 };

#define CELL(t, x, y) ((t)->cells[(y) * (t)->cols + (x)])

static inline uint16_t mkcell(char c, uint8_t a)
{
    return (uint16_t)(uint8_t)c | ((uint16_t)a << 8);
}

static int clampi(int v, int lo, int hi)
{
    return v < lo ? lo : v > hi ? hi : v;
}

static void update_attr(struct term *t)
{
    uint8_t f = t->fg, b = t->bg;
    if (t->bold && f < 8)
        f += 8;
    if (t->reverse) {
        uint8_t x = f;
        f = b;
        b = x;
    }
    t->attr = (uint8_t)((b << 4) | (f & 0x0F));
}

void term_init(struct term *t, int cols, int rows, uint16_t *cells, uint16_t *hist, int hist_max,
               const struct term_ops *ops, void *ctx)
{
    memset(t, 0, sizeof *t);
    t->cols = cols;
    t->rows = rows;
    t->cells = cells;
    t->hist = hist;
    t->hist_max = hist ? hist_max : 0;
    t->ops = ops;
    t->ctx = ctx;
    t->fg = 7;
    t->cursor_on = true;
    update_attr(t);
    for (int i = 0; i < cols * rows; i++)
        cells[i] = mkcell(' ', 0x07);
}

static void draw(struct term *t, int x, int y)
{
    if (t->view == 0 && t->ops && t->ops->draw)
        t->ops->draw(t, x, y);
}

static void refresh(struct term *t)
{
    if (t->ops && t->ops->refresh)
        t->ops->refresh(t);
}

static void put_at(struct term *t, int x, int y, uint16_t v)
{
    CELL(t, x, y) = v;
    draw(t, x, y);
}

static void scroll_up(struct term *t)
{
    if (t->hist_max) {
        memcpy(&t->hist[t->hist_head * t->cols], &t->cells[0], (size_t)t->cols * 2);
        t->hist_head = (t->hist_head + 1) % t->hist_max;
        if (t->hist_count < t->hist_max)
            t->hist_count++;
    }
    memmove(&t->cells[0], &t->cells[t->cols], (size_t)t->cols * (size_t)(t->rows - 1) * 2);
    for (int x = 0; x < t->cols; x++)
        CELL(t, x, t->rows - 1) = mkcell(' ', t->attr);
    refresh(t);
}

static void newline(struct term *t)
{
    t->cx = 0;
    t->wrap_pending = false;
    if (++t->cy >= t->rows) {
        t->cy = t->rows - 1;
        scroll_up(t);
    }
}

static void put_char(struct term *t, char c)
{
    if (t->wrap_pending)
        newline(t);
    put_at(t, t->cx, t->cy, mkcell(c, t->attr));
    if (t->cx == t->cols - 1)
        t->wrap_pending = true;
    else
        t->cx++;
}

static void erase(struct term *t, int y, int x0, int x1)
{
    for (int x = x0; x < x1; x++)
        put_at(t, x, y, mkcell(' ', t->attr));
}

static int param(struct term *t, int i, int def)
{
    return (i < t->nparams && t->params[i] > 0) ? t->params[i] : def;
}

static void sgr(struct term *t)
{
    if (t->nparams == 0) {
        t->fg = 7; t->bg = 0; t->bold = false; t->reverse = false;
    }
    for (int i = 0; i < t->nparams; i++) {
        int p = t->params[i];
        if (p == 0) { t->fg = 7; t->bg = 0; t->bold = false; t->reverse = false; }
        else if (p == 1) t->bold = true;
        else if (p == 2 || p == 22) t->bold = false;
        else if (p == 7) t->reverse = true;
        else if (p == 27) t->reverse = false;
        else if (p >= 30 && p <= 37) t->fg = ansi_to_vga[p - 30];
        else if (p == 39) t->fg = 7;
        else if (p >= 40 && p <= 47) t->bg = ansi_to_vga[p - 40];
        else if (p == 49) t->bg = 0;
        else if (p >= 90 && p <= 97) t->fg = ansi_to_vga[p - 90] + 8;
        else if (p >= 100 && p <= 107) t->bg = ansi_to_vga[p - 100] + 8;
    }
    update_attr(t);
}

static void csi(struct term *t, char final)
{
    int mode = t->nparams ? t->params[0] : 0;
    switch (final) {
    case 'm':
        sgr(t);
        return;
    case 'H':
    case 'f':
        t->cy = clampi(param(t, 0, 1) - 1, 0, t->rows - 1);
        t->cx = clampi(param(t, 1, 1) - 1, 0, t->cols - 1);
        break;
    case 'A': t->cy = clampi(t->cy - param(t, 0, 1), 0, t->rows - 1); break;
    case 'B': t->cy = clampi(t->cy + param(t, 0, 1), 0, t->rows - 1); break;
    case 'C': t->cx = clampi(t->cx + param(t, 0, 1), 0, t->cols - 1); break;
    case 'D': t->cx = clampi(t->cx - param(t, 0, 1), 0, t->cols - 1); break;
    case 'G': t->cx = clampi(param(t, 0, 1) - 1, 0, t->cols - 1); break;
    case 'd': t->cy = clampi(param(t, 0, 1) - 1, 0, t->rows - 1); break;
    case 'J':
        if (mode == 0) {
            erase(t, t->cy, t->cx, t->cols);
            for (int y = t->cy + 1; y < t->rows; y++)
                erase(t, y, 0, t->cols);
        } else if (mode == 1) {
            for (int y = 0; y < t->cy; y++)
                erase(t, y, 0, t->cols);
            erase(t, t->cy, 0, t->cx + 1);
        } else {
            for (int y = 0; y < t->rows; y++)
                erase(t, y, 0, t->cols);
        }
        break;
    case 'K':
        if (mode == 0) erase(t, t->cy, t->cx, t->cols);
        else if (mode == 1) erase(t, t->cy, 0, t->cx + 1);
        else erase(t, t->cy, 0, t->cols);
        break;
    case 's':
        t->saved_x = t->cx;
        t->saved_y = t->cy;
        break;
    case 'u':
        t->cx = clampi(t->saved_x, 0, t->cols - 1);
        t->cy = clampi(t->saved_y, 0, t->rows - 1);
        break;
    case 'h':
    case 'l':
        if (t->priv && param(t, 0, 0) == 25)
            t->cursor_on = final == 'h';
        break;
    default:
        return;
    }
    t->wrap_pending = false;
}

/* Map a code point to the one-byte cell value of the grid (WP-290): ASCII, CP437 look-alikes,
 * the reserved Turkish slots 1..14, else an approximation or the replacement glyph. */
static char cell_for_cp(uint32_t cp)
{
    if (cp < 0x80)
        return (char)cp;
    uint8_t slot = term_slot_for_cp(cp);
    if (slot)
        return (char)slot;
    switch (cp) {
    case 0xA0: return ' ';
    case 0x2018: case 0x2019: return '\'';
    case 0x201C: case 0x201D: return '"';
    case 0x2013: case 0x2014: return '-';
    case 0x2026: return '.';
    case 0x2022: return (char)0xF9;
    }
    int b = cp437_from_cp(cp);
    if (b)
        return (char)b;
    return (char)14;                          /* U+FFFD slot */
}

static void put_utf8(struct term *t, uint8_t b)
{
    if (t->u8need) {
        if ((b & 0xC0) == 0x80) {
            t->u8cp = (t->u8cp << 6) | (b & 0x3F);
            if (--t->u8need == 0) {
                static const uint32_t minv[5] = { 0, 0, 0x80, 0x800, 0x10000 };
                uint32_t cp = t->u8cp;
                if (cp < minv[t->u8len] || cp > 0x10FFFF || (cp >= 0xD800 && cp <= 0xDFFF))
                    cp = 0xFFFD;
                put_char(t, cell_for_cp(cp));
            }
            return;
        }
        t->u8need = 0;                        /* truncated sequence */
        put_char(t, (char)14);
    }
    if ((b & 0xE0) == 0xC0) {
        t->u8need = 1; t->u8len = 2; t->u8cp = b & 0x1F;
    } else if ((b & 0xF0) == 0xE0) {
        t->u8need = 2; t->u8len = 3; t->u8cp = b & 0x0F;
    } else if ((b & 0xF8) == 0xF0) {
        t->u8need = 3; t->u8len = 4; t->u8cp = b & 0x07;
    } else {
        put_char(t, (char)14);                /* stray continuation or invalid lead byte */
    }
}

static void putc_raw(struct term *t, char c)
{
    switch (t->state) {
    case S_NORMAL:
        switch (c) {
        case 0x1B: t->state = S_ESC; break;
        case '\n': newline(t); break;
        case '\r': t->cx = 0; t->wrap_pending = false; break;
        case '\b':
            if (t->cx > 0 && !t->wrap_pending)
                t->cx--;
            t->wrap_pending = false;
            break;
        case '\t':
            if (t->wrap_pending)
                newline(t);
            t->cx = MIN(t->cols - 1, (t->cx + 8) & ~7);
            break;
        case '\a':
        case 0:
            break;
        default:
            if ((uint8_t)c >= 0x80) {
                put_utf8(t, (uint8_t)c);
                break;
            }
            if (t->u8need) {                  /* ASCII inside a sequence: the sequence was truncated */
                t->u8need = 0;
                put_char(t, (char)14);
            }
            if ((uint8_t)c >= 0x20)
                put_char(t, c);
            break;
        }
        break;
    case S_ESC:
        if (c == '[') {
            t->state = S_CSI;
            t->nparams = 0;
            t->priv = false;
            memset(t->params, 0, sizeof t->params);
            break;
        }
        if (c == '7') {
            t->saved_x = t->cx;
            t->saved_y = t->cy;
        } else if (c == '8') {
            t->cx = clampi(t->saved_x, 0, t->cols - 1);
            t->cy = clampi(t->saved_y, 0, t->rows - 1);
            t->wrap_pending = false;
        } else if (c == 'c') {
            t->fg = 7; t->bg = 0; t->bold = t->reverse = false;
            update_attr(t);
            for (int y = 0; y < t->rows; y++)
                erase(t, y, 0, t->cols);
            t->cx = t->cy = 0;
            t->wrap_pending = false;
        }
        t->state = S_NORMAL;
        break;
    case S_CSI:
        if (c >= '0' && c <= '9') {
            if (t->nparams == 0)
                t->nparams = 1;
            t->params[t->nparams - 1] = t->params[t->nparams - 1] * 10 + (c - '0');
        } else if (c == ';') {
            if (t->nparams == 0)
                t->nparams = 1;
            if (t->nparams < (int)ARRAY_SIZE(t->params))
                t->params[t->nparams++] = 0;
        } else if (c == '?') {
            t->priv = true;
        } else if (c == 0x1B) {
            t->state = S_ESC;               /* a new escape sequence cancels this one */
        } else if (c >= 0x40 && c <= 0x7E) {
            csi(t, c);
            t->state = S_NORMAL;
        }
        break;
    }
}

void term_write(struct term *t, const char *s, size_t n)
{
    if (t->view) {
        t->view = 0;
        refresh(t);
    }
    for (size_t i = 0; i < n; i++)
        putc_raw(t, s[i]);
    if (t->ops && t->ops->cursor)
        t->ops->cursor(t);
}

void term_scroll_view(struct term *t, int lines)
{
    int v = clampi(t->view + lines, 0, t->hist_count);
    if (v != t->view) {
        t->view = v;
        refresh(t);
        if (t->ops && t->ops->cursor)
            t->ops->cursor(t);
    }
}

uint16_t term_view_cell(const struct term *t, int x, int y)
{
    int idx = t->hist_count - t->view + y;
    if (idx < t->hist_count)
        return t->hist[((t->hist_head - t->hist_count + idx + t->hist_max) % t->hist_max) * t->cols + x];
    return CELL(t, x, idx - t->hist_count);
}

/* Moves the terminal to new buffers of a new size, keeping the lines around the cursor. */
void term_resize(struct term *t, int cols, int rows, uint16_t *cells, uint16_t *hist, int hist_max)
{
    int first = t->cy < rows ? 0 : t->cy - rows + 1;
    int keep = MIN(rows, t->rows - first);
    for (int i = 0; i < cols * rows; i++)
        cells[i] = mkcell(' ', 0x07);
    for (int r = 0; r < keep; r++)
        for (int c = 0; c < MIN(cols, t->cols); c++)
            cells[r * cols + c] = t->cells[(first + r) * t->cols + c];
    t->cy = clampi(t->cy - first, 0, rows - 1);
    t->cx = clampi(t->cx, 0, cols - 1);
    t->cells = cells;
    t->cols = cols;
    t->rows = rows;
    t->hist = hist;
    t->hist_max = hist ? hist_max : 0;
    t->hist_head = t->hist_count = 0;
    t->view = 0;
    t->wrap_pending = false;
    refresh(t);
}

bool term_cursor_visible(const struct term *t)
{
    return t->view == 0 && t->cursor_on;
}
