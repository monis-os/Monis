/* user/bin/calculator.c - graphical calculator built on libgui.
 * Fixed-point arithmetic (x1000000) so no float/double is used anywhere. */
#include <gui.h>
#include <monis/i18n.h>
#include <string.h>
#include <stdlib.h>
#include <stdio.h>
#include <monis.h>

#define SCALE 1000000LL
#define ENTRY_MAX 15

static char entry[ENTRY_MAX + 1] = "0";  /* text currently typed */
static int64_t acc = 0;                  /* pending left operand, fixed point */
static char pend_op = 0;                 /* pending operator, 0 = none */
static int err = 0;                      /* true after a divide-by-zero */

/* Parse the entry buffer into fixed-point (value * SCALE). */
static int64_t parse_entry(void)
{
    const char *p = entry;
    int neg = 0;
    if (*p == '-') { neg = 1; p++; }
    int64_t whole = 0, frac = 0, scale = SCALE;
    while (*p >= '0' && *p <= '9')
        whole = whole * 10 + (*p++ - '0');
    if (*p == '.') {
        p++;
        while (*p >= '0' && *p <= '9' && scale > 1) {
            scale /= 10;
            frac += (*p++ - '0') * scale;
        }
    }
    int64_t v = whole * SCALE + frac;
    return neg ? -v : v;
}
/* Format a fixed-point value into buf, trimming trailing zeros. */
static void format_value(int64_t v, char *buf, int cap)
{
    if (v < 0) { *buf++ = '-'; cap--; v = -v; }
    int64_t whole = v / SCALE;
    int64_t frac = v % SCALE;
    if (frac == 0) {
        snprintf(buf, (size_t)cap, "%lld", (long long)whole);
        return;
    }
    char fb[8];
    snprintf(fb, sizeof(fb), "%06lld", (long long)frac);
    int len = 5;
    while (len > 0 && fb[len] == '0')
        len--;
    fb[len + 1] = 0;
    snprintf(buf, (size_t)cap, "%lld.%s", (long long)whole, fb);
}

static void reset_all(void)
{
    strcpy(entry, "0");
    acc = 0;
    pend_op = 0;
    err = 0;
}

/* Apply the pending operator between acc and the current entry. */
static void apply_pending(void)
{
    if (!pend_op || err)
        return;
    int64_t rhs = parse_entry();
    int64_t res = 0;
    switch (pend_op) {
    case '+': res = acc + rhs; break;
    case '-': res = acc - rhs; break;
    case '*': res = acc / SCALE * rhs + (acc % SCALE) * rhs / SCALE; break;
    case '/':
        if (rhs == 0) { err = 1; return; }
        res = acc * SCALE / rhs;
        break;
    }
    acc = res;
    format_value(acc, entry, sizeof(entry));
    pend_op = 0;
}
/* Start a new pending operation with the given operator key. */
static void set_op(char op)
{
    if (err) return;
    if (pend_op)
        apply_pending();
    else
        acc = parse_entry();
    if (err) return;
    pend_op = op;
    strcpy(entry, "0");
}
static void do_equals(void)
{
    if (err) return;
    apply_pending();
}
static void backspace(void)
{
    if (err) { reset_all(); return; }
    int len = (int)strlen(entry);
    if (len <= 1) {
        strcpy(entry, "0");
    } else {
        entry[len - 1] = 0;
    }
}
static void plus_minus(void)
{
    if (err) return;
    if (entry[0] == '-')
        memmove(entry, entry + 1, strlen(entry));
    else if (strcmp(entry, "0") != 0) {
        memmove(entry + 1, entry, strlen(entry) + 1);
        entry[0] = '-';
    }
}

static void percent(void)
{
    if (err) return;
    int64_t v = parse_entry() / 100;
    format_value(v, entry, sizeof(entry));
}

static void add_char(char c)
{
    if (err) { reset_all(); if (c < '0' || c > '9') return; }
    int len = (int)strlen(entry);
    if (len >= ENTRY_MAX)
        return;
    if (c == '.' && strchr(entry, '.'))
        return;
    if (strcmp(entry, "0") == 0 && c != '.')
        entry[0] = c, entry[1] = 0;
    else {
        entry[len] = c;
        entry[len + 1] = 0;
    }
}

/* Handle one key press from the ui event. */
static void handle_key(int key)
{
    if (key >= '0' && key <= '9') { add_char((char)key); return; }
    switch (key) {
    case '.': case ',': add_char('.'); break;
    case '+': case '-': case '*': case '/': set_op((char)key); break;
    case '=': case '\n': case '\r': do_equals(); break;
    case '\b': case 127: backspace(); break;
    case 27: reset_all(); break;
    }
}

/* WP-291: the entry is kept with a '.', Turkish shows (and types) a decimal comma */
static const char *localize(const char *in, char *out, size_t cap)
{
    size_t i = 0;
    for (; in[i] && i + 1 < cap; i++)
        out[i] = (in[i] == '.' && i18n_current() == LANG_TR) ? ',' : in[i];
    out[i] = 0;
    return out;
}

/* Draw the display panel: pending "a op" and the current entry. */
static void draw_display(struct surface *s, struct rect r)
{
    gfx_rrect(s, r.x, r.y, r.w, r.h, 10, UI_PANEL, 255);
    gfx_rrect_outline(s, r.x, r.y, r.w, r.h, 10, UI_BORDER, 255);
    char pend[32] = "";
    if (pend_op) {
        char ab[24];
        format_value(acc, ab, sizeof(ab));
        char lb[24];
        snprintf(pend, sizeof(pend), "%s %c", localize(ab, lb, sizeof lb), pend_op);
    }
    text_draw(s, r.x + 14, r.y + 12, &font_ui, pend, UI_DIM);
    char eb[ENTRY_MAX + 2];
    const char *shown = err ? T("Error") : localize(entry, eb, sizeof eb);
    int tw = text_width(&font_large, shown);
    int tx = r.x + r.w - 14 - tw;
    int ty = r.y + r.h - 12 - font_large.line_h;
    text_draw(s, tx, ty, &font_large, shown, UI_TEXT);
}

int main(void)
{
    struct window w;
    if (win_open(&w, T("Calculator"), 300, 400, ICON_CALC, 0) < 0)
        return 0;
    struct ui ui = {0};
    ui.win = &w;
    const char *labels[5][4] = {
        {"C", "+/-", "%", "/"},
        {"7", "8", "9", "*"},
        {"4", "5", "6", "-"},
        {"1", "2", "3", "+"},
        {"0", "0", ".", "="},
    };

    gfx_fill(&w.s, 0, 0, w.s.w, w.s.h, UI_BG);
    struct rect disp0 = { 12, 12, w.s.w - 24, 100 };
    draw_display(&w.s, disp0);
    win_present(&w);

    for (;;) {
        struct win_event ev;
        int r = win_wait(&w, &ev, -1);
        if (r <= 0)
            return 0;
        ui_feed(&ui, &ev);
        if (ev.type == WEV_CLOSE)
            return 0;
        if (ev.type == WEV_KEY)
            handle_key(ui.key);

        gfx_fill(&w.s, 0, 0, w.s.w, w.s.h, UI_BG);
        struct rect disp = { 12, 12, w.s.w - 24, 100 };
        draw_display(&w.s, disp);

        int gx = 12, gy = disp.y + disp.h + 12;
        int gw = w.s.w - 24, gh = w.s.h - gy - 12, gap = 8;
        int cols = 4, rows = 5;
        int cw = (gw - gap * (cols - 1)) / cols;
        int ch = (gh - gap * (rows - 1)) / rows;
        int id = 1;
        for (int row = 0; row < rows; row++) {
            for (int col = 0; col < cols; col++) {
                if (row == 4 && col == 1)
                    continue; /* "0" spans two columns */
                struct rect br;
                br.y = gy + row * (ch + gap);
                br.h = ch;
                if (row == 4 && col == 0) {
                    br.x = gx;
                    br.w = cw * 2 + gap;
                } else {
                    br.x = gx + col * (cw + gap);
                    br.w = cw;
                }
                const char *label = labels[row][col];
                if (row == 4 && col == 2 && i18n_current() == LANG_TR)
                    label = ",";                        /* decimal comma */
                bool primary = (row == 4 && col == 3); /* "=" */
                if (ui_button(&ui, id, br, label, primary)) {
                    if (row == 0 && col == 0) reset_all();
                    else if (row == 0 && col == 1) plus_minus();
                    else if (row == 0 && col == 2) percent();
                    else if (row == 4 && col == 0) add_char('0');
                    else if (row == 4 && col == 2) add_char('.');
                    else if (row == 4 && col == 3) do_equals();
                    else if (col == 3) set_op(*labels[row][col]);
                    else add_char(*labels[row][col]);
                }
                id++;
            }
        }
        ui_end(&ui);
        win_present(&w);
    }
}
