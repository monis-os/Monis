#pragma once
#include "types.h"

/* A VT100/ANSI terminal emulator core: a grid of cells (char | attr << 8)
 * plus scrollback. The backend (VGA text, framebuffer console or a GUI
 * window) is told what changed through term_ops and does the drawing. */
struct term;

struct term_ops {
    void (*draw)(struct term *t, int x, int y);   /* a live cell changed (never while scrolled back) */
    void (*refresh)(struct term *t);              /* the whole view changed */
    void (*cursor)(struct term *t);               /* after every write: the cursor may have moved */
};

struct term {
    int cols, rows;
    uint16_t *cells;
    uint16_t *hist;
    int hist_max, hist_head, hist_count, view;
    int cx, cy;
    bool wrap_pending;
    uint8_t fg, bg, attr;
    bool bold, reverse, cursor_on;
    int saved_x, saved_y;
    int state, nparams;
    int params[8];
    bool priv;
    uint32_t u8cp;                 /* UTF-8 sequence being assembled (WP-290) */
    int u8need, u8len;
    const struct term_ops *ops;
    void *ctx;
};

void term_init(struct term *t, int cols, int rows, uint16_t *cells, uint16_t *hist, int hist_max,
               const struct term_ops *ops, void *ctx);
void term_write(struct term *t, const char *s, size_t n);
void term_scroll_view(struct term *t, int lines);
uint16_t term_view_cell(const struct term *t, int x, int y);
bool term_cursor_visible(const struct term *t);
void term_resize(struct term *t, int cols, int rows, uint16_t *cells, uint16_t *hist, int hist_max);
