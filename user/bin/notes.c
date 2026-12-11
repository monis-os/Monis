/*
 * notes - a small graphical text editor for Monis.
 *
 * The document is one growable byte buffer (no per-line array); lines are
 * found on demand by scanning for '\n'. Simple, and plenty fast for the
 * small files this editor is meant for.
 */

#include <gui.h>
#include <monis/i18n.h>
#include <monis/utf8.h>
#include <monis.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <fcntl.h>
#include <sys/stat.h>

#define ID_NEW       1
#define ID_SAVE      2
#define ID_PATH      3
#define ID_OPEN      4
#define ID_BAR_SAVE  5
#define ID_BAR_NOSAVE 6
#define ID_BAR_CANCEL 7

#define TOOLBAR_H  40
#define STATUS_H   24
#define CLOSEBAR_H 36
#define PATHCAP    256
#define INITIAL_CAP 4096

struct doc {
    char *buf;
    int len, cap;
};

static struct doc D;
static char path[PATHCAP];
static char path_edit[PATHCAP];
static int modified;
static int cur;              /* caret byte offset into D.buf */
static int want_col = -1;    /* desired column for vertical moves */
static int row_off, col_off; /* scroll position: line / char column */
static int blink = 1;
static int want_close;       /* a "save changes?" dialog is showing */
static struct ui_dialog dlg;
static int dlg_mode;         /* 0 = save changes?, 1 = error */
static int closing_done;     /* time to exit the event loop */
static int caret_moved;      /* set by editing/movement this frame */
static char status_err[128];
static char last_title[300];

/* ---- growable buffer ---- */

static void doc_reserve(struct doc *d, int extra)
{
    if (d->len + extra + 1 <= d->cap)
        return;
    int cap = d->cap ? d->cap * 2 : INITIAL_CAP;
    while (cap < d->len + extra + 1)
        cap *= 2;
    d->buf = realloc(d->buf, cap);
    d->cap = cap;
}

static void doc_insert(struct doc *d, int at, const char *s, int n)
{
    if (n <= 0)
        return;
    doc_reserve(d, n);
    memmove(d->buf + at + n, d->buf + at, d->len - at);
    memcpy(d->buf + at, s, n);
    d->len += n;
    d->buf[d->len] = 0;
}

static void doc_delete(struct doc *d, int at, int n)
{
    if (n <= 0)
        return;
    if (at + n > d->len)
        n = d->len - at;
    memmove(d->buf + at, d->buf + at + n, d->len - at - n);
    d->len -= n;
    d->buf[d->len] = 0;
}

static void doc_reset(struct doc *d)
{
    if (!d->buf) {
        d->cap = INITIAL_CAP;
        d->buf = malloc(d->cap);
    }
    d->len = 0;
    d->buf[0] = 0;
}

/* ---- line helpers (byte offsets, 0-based lines) ---- */

static int line_start(int off)
{
    while (off > 0 && D.buf[off - 1] != '\n')
        off--;
    return off;
}

static int line_end(int off)
{
    while (off < D.len && D.buf[off] != '\n')
        off++;
    return off;
}

static int line_number_of(int off)
{
    int n = 0;
    for (int i = 0; i < off; i++)
        if (D.buf[i] == '\n')
            n++;
    return n;
}

static int offset_of_line(int line)
{
    int i = 0, n = 0;
    while (n < line && i < D.len) {
        if (D.buf[i] == '\n')
            n++;
        i++;
    }
    return i;
}

static int total_lines(void)
{
    int n = 1;
    for (int i = 0; i < D.len; i++)
        if (D.buf[i] == '\n')
            n++;
    return n;
}

/* ---- caret movement and edits ---- */

/* WP-290: the text is UTF-8; the caret, columns and deletions work on whole characters */
static int col_of(int ls, int off) { return utf8_count(D.buf + ls, off - ls); }
static int off_of_col(int ls, int le, int col)
{
    int o = ls;
    while (col > 0 && o < le) {
        uint32_t cp;
        o += utf8_next(D.buf + o, le - o, &cp);
        col--;
    }
    return o;
}
static int char_len_at(int off)
{
    uint32_t cp;
    return utf8_next(D.buf + off, D.len - off, &cp);
}

static void move_left(void)  { if (cur > 0) cur = utf8_prev(D.buf, cur); want_col = -1; caret_moved = 1; }
static void move_right(void) { if (cur < D.len) cur += char_len_at(cur); want_col = -1; caret_moved = 1; }
static void move_home(void)  { cur = line_start(cur); want_col = -1; caret_moved = 1; }
static void move_end(void)   { cur = line_end(cur); want_col = -1; caret_moved = 1; }

static void move_vert(int dlines)
{
    int col = col_of(line_start(cur), cur);
    if (want_col < 0)
        want_col = col;
    int line = line_number_of(cur) + dlines;
    if (line < 0)
        line = 0;
    int nls = offset_of_line(line);
    int nle = line_end(nls);
    cur = off_of_col(nls, nle, want_col);
    caret_moved = 1;
}

/* WP-292: notes save themselves 1.5 s after the last keystroke, on losing focus, on Ctrl+S and on close. */
static int64_t last_edit_ms;
static int64_t saving_until;     /* show "Saving..." until this uptime */
static void note_edit(void)
{
    modified = 1;
    last_edit_ms = uptime_ms();
}

/* ---- selection + the Monis clipboard (the text file /tmp/xdg/clipboard, shared with the Wayland bridge) ---- */
#define CLIP_FILE "/tmp/xdg/clipboard"
static int sel = -1;                   /* selection anchor (the caret is the other end); -1 = none */

static int sel_range(int *a, int *b)
{
    if (sel < 0 || sel == cur || sel > D.len)
        return 0;
    *a = sel < cur ? sel : cur;
    *b = sel < cur ? cur : sel;
    return 1;
}

static void clip_put(const char *t, int n)
{
    if (n <= 0)
        return;
    unlink(CLIP_FILE);                 /* a fresh file each time, so the bridge notices even an identical size */
    int fd = open(CLIP_FILE, O_WRONLY | O_CREAT | O_TRUNC, 0666);
    if (fd < 0)
        return;
    int off = 0;
    while (off < n) {
        int w = write(fd, t + off, n - off);
        if (w <= 0)
            break;
        off += w;
    }
    close(fd);
}

static void insert_text(const char *s, int n);

static int delete_selection(void)
{
    int a, b;
    if (!sel_range(&a, &b)) {
        sel = -1;
        return 0;
    }
    doc_delete(&D, a, b - a);
    cur = a;
    sel = -1;
    note_edit();
    want_col = -1;
    caret_moved = 1;
    return 1;
}

static void do_copy(int cut)
{
    int a, b;
    if (!sel_range(&a, &b))
        return;
    clip_put(D.buf + a, b - a);
    if (cut)
        delete_selection();
}

static void do_paste(void)
{
    int fd = open(CLIP_FILE, O_RDONLY);
    if (fd < 0)
        return;
    struct stat st;
    if (fstat(fd, &st) != 0 || st.st_size <= 0 || st.st_size > 256 * 1024) {
        close(fd);
        return;
    }
    char *buf = malloc((size_t)st.st_size + 1);
    int n = buf ? (int)read(fd, buf, (size_t)st.st_size) : -1;
    close(fd);
    if (n > 0) {
        delete_selection();
        insert_text(buf, n);
    }
    free(buf);
}

static void insert_text(const char *s, int n)
{
    doc_insert(&D, cur, s, n);
    cur += n;
    note_edit();
    want_col = -1;
    caret_moved = 1;
}

static void do_backspace(void)
{
    if (delete_selection())
        return;
    if (cur > 0) {
        int p = utf8_prev(D.buf, cur);
        doc_delete(&D, p, cur - p);
        cur = p;
        note_edit();
        want_col = -1;
        caret_moved = 1;
    }
}

static void do_delete_fwd(void)
{
    if (delete_selection())
        return;
    if (cur < D.len) {
        doc_delete(&D, cur, char_len_at(cur));
        note_edit();
        want_col = -1;
        caret_moved = 1;
    }
}

static void click_at(int mx, int my, struct rect ta, int gutter_w, int cw, int lh)
{
    int nl = total_lines();
    int line = row_off + (my - ta.y) / lh;
    if (line < 0)
        line = 0;
    if (line >= nl)
        line = nl - 1;
    int ls = offset_of_line(line);
    int le = line_end(ls);
    int col = col_off + (mx - ta.x - gutter_w) / cw;
    if (col < 0)
        col = 0;
    cur = off_of_col(ls, le, col);
    want_col = -1;
    caret_moved = 1;
}

/* ---- file I/O ---- */

static void load_file(const char *p)
{
    doc_reset(&D);
    int fd = open(p, O_RDONLY);
    if (fd >= 0) {
        struct stat st;
        if (fstat(fd, &st) == 0 && st.st_size > 0) {
            doc_reserve(&D, (int)st.st_size);
            int total = 0;
            while (total < (int)st.st_size) {
                int n = read(fd, D.buf + total, (int)st.st_size - total);
                if (n <= 0)
                    break;
                total += n;
            }
            D.len = total;
            D.buf[D.len] = 0;
        }
        close(fd);
    }
    /* WP-274: notes start empty. The old seeded welcome text is treated as no text. */
    if (D.len > 33 && memcmp(D.buf, "Welcome to the Monis text editor!", 33) == 0) {
        D.len = 0;
        D.buf[0] = 0;
    }
    cur = 0;
    row_off = col_off = 0;
    want_col = -1;
    modified = 0;
}

static int save_file(const char *p)
{
    int fd = open(p, O_WRONLY | O_CREAT | O_TRUNC, 0644);
    if (fd < 0)
        return -1;
    int off = 0;
    while (off < D.len) {
        int n = write(fd, D.buf + off, D.len - off);
        if (n <= 0) {
            close(fd);
            return -1;
        }
        off += n;
    }
    close(fd);
    modified = 0;
    return 0;
}

static int autosave_now(int force)
{
    if (!modified && !force)
        return 0;
    saving_until = uptime_ms() + 700;
    if (save_file(path) < 0) {
        snprintf(status_err, sizeof(status_err), T("Error saving file"));
        return -1;
    }
    status_err[0] = 0;
    return 0;
}

static const char *basename_of(const char *p)
{
    const char *b = strrchr(p, '/');
    return b ? b + 1 : p;
}

static void update_title(struct window *w)
{
    char t[300];
    snprintf(t, sizeof(t), T("%s%s - Notes"), "", basename_of(path));
    if (strcmp(t, last_title) != 0) {
        win_set_title(w, t);
        strncpy(last_title, t, sizeof(last_title) - 1);
        last_title[sizeof(last_title) - 1] = 0;
    }
}

static void do_new(void)
{
    autosave_now(0);
    doc_reset(&D);
    strcpy(path, "/home/notes.txt");
    strcpy(path_edit, path);
    cur = 0;
    row_off = col_off = 0;
    want_col = -1;
    modified = 0;
    status_err[0] = 0;
}

static void do_open(const char *p)
{
    if (!p || !p[0])
        return;
    autosave_now(0);
    strncpy(path, p, sizeof(path) - 1);
    path[sizeof(path) - 1] = 0;
    strncpy(path_edit, path, sizeof(path_edit) - 1);
    path_edit[sizeof(path_edit) - 1] = 0;
    load_file(path);
    status_err[0] = 0;
}

/* ---- drawing ---- */

static void draw(struct ui *ui)
{
    struct window *w = ui->win;
    struct surface *s = &w->s;
    int ww = s->w, wh = s->h;
    gfx_fill(s, 0, 0, ww, wh, UI_BG);

    /* toolbar */
    gfx_fill(s, 0, 0, ww, TOOLBAR_H, UI_PANEL);
    gfx_fill(s, 0, TOOLBAR_H - 1, ww, 1, UI_BORDER);

    int bx = 10;
    struct rect bnew = { bx, 6, 60, 28 };
    bx += 68;
    if (ui_button(ui, ID_NEW, bnew, T("New"), false))
        do_new();

    struct rect bopen = { ww - 76, 6, 66, 28 };
    struct rect fpath = { bx, 6, bopen.x - bx - 10, 28 };
    if (fpath.w < 20)
        fpath.w = 20;
    bool path_enter = ui_textbox(ui, ID_PATH, fpath, path_edit, sizeof(path_edit), T("path"));
    bool open_click = ui_button(ui, ID_OPEN, bopen, T("Open"), false);
    if (path_enter || open_click)
        do_open(path_edit);

    /* text area geometry */
    int text_h = wh - TOOLBAR_H - STATUS_H;
    if (text_h < 0)
        text_h = 0;
    struct rect ta = { 0, TOOLBAR_H, ww, text_h };
    gfx_fill(s, ta.x, ta.y, ta.w, ta.h, UI_FIELD);

    int nl = total_lines();
    int digits = 1;
    for (int t = nl; t >= 10; t /= 10)
        digits++;
    if (digits < 3)
        digits = 3;
    int cw = font_mono.glyphs[(unsigned char)'0'].adv;
    int lh = font_mono.line_h;
    int gutter_w = digits * cw + 16;

    int visible_rows = ta.h / lh;
    if (visible_rows < 1)
        visible_rows = 1;
    int visible_cols = (ta.w - gutter_w - 8) / cw;
    if (visible_cols < 1)
        visible_cols = 1;

    /* mouse wheel: 3 lines per notch, does not force the caret into view */
    if (ui->wheel) {
        row_off -= ui->wheel * 3;
        if (row_off < 0)
            row_off = 0;
    }

    caret_moved = 0;

    /* editing input only reaches the text area when the path box isn't focused */
    int k = ui->modal ? 0 : ui->key;
    if (k == 19) {                             /* Ctrl+S */
        autosave_now(1);
    } else if (k == 14) {                      /* Ctrl+N */
        do_new();
    } else if (k == 15) {                      /* Ctrl+O */
        ui->focus = ID_PATH;
    } else if (ui->focus == 0 && (k == 1 || k == 3 || k == 24 || k == 22)) {   /* Ctrl+A / C / X / V */
        if (k == 1) {
            sel = 0;
            cur = D.len;
            caret_moved = 1;
        } else if (k == 22) {
            do_paste();
        } else {
            do_copy(k == 24);
        }
    } else if (ui->focus == 0) {
        int old_cur = cur;
        int is_nav = (k == WK_LEFT || k == WK_RIGHT || k == WK_UP || k == WK_DOWN || k == WK_HOME || k == WK_END ||
                      k == WK_PGUP || k == WK_PGDN);
        if (k == '\n' || k == '\r' || k == '\t' || ui_char(ui))
            delete_selection();                /* typing replaces the selection */
        if (k == '\b' || k == 127)
            do_backspace();
        else if (k == '\n' || k == '\r')
            insert_text("\n", 1);
        else if (k == '\t')
            insert_text("    ", 4);
        else if (k == WK_LEFT)
            move_left();
        else if (k == WK_RIGHT)
            move_right();
        else if (k == WK_UP)
            move_vert(-1);
        else if (k == WK_DOWN)
            move_vert(1);
        else if (k == WK_HOME)
            move_home();
        else if (k == WK_END)
            move_end();
        else if (k == WK_PGUP)
            move_vert(-visible_rows);
        else if (k == WK_PGDN)
            move_vert(visible_rows);
        else if (k == WK_DELETE)
            do_delete_fwd();
        else if (ui_char(ui)) {
            char ch[4];
            int n = utf8_encode(ui_char(ui), ch);
            insert_text(ch, n);
        }
        if (is_nav) {
            if (ui->mods & MOD_SHIFT) {
                if (sel < 0)
                    sel = old_cur;
            } else {
                sel = -1;
            }
        }
        if (ui_hover(ui, ta) && ui->pressed) {
            click_at(ui->mx, ui->my, ta, gutter_w, cw, lh);
            sel = -1;
        }
    }

    if (ui_hover(ui, ta))
        ui_cursor(ui, CURSOR_TEXT);
    nl = total_lines();
    int caret_line = line_number_of(cur);
    int caret_ls = line_start(cur);
    int caret_col = col_of(caret_ls, cur);

    if (caret_moved) {
        if (caret_col < col_off)
            col_off = caret_col;
        if (caret_col >= col_off + visible_cols)
            col_off = caret_col - visible_cols + 1;
        if (caret_line < row_off)
            row_off = caret_line;
        if (caret_line >= row_off + visible_rows)
            row_off = caret_line - visible_rows + 1;
    }
    if (row_off > nl - 1)
        row_off = nl - 1;
    if (row_off < 0)
        row_off = 0;
    if (col_off < 0)
        col_off = 0;

    struct surface clip = *s;
    clip.clip = rect_intersect(s->clip, ta);

    int off = offset_of_line(row_off);
    for (int row = 0; row < visible_rows; row++) {
        int line = row_off + row;
        if (line >= nl)
            break;
        int ls = off;
        int le = line_end(ls);
        int y = ta.y + row * lh;
        if (line == caret_line)
            gfx_fill(&clip, ta.x + gutter_w, y, ta.w - gutter_w, lh, UI_HOVER);
        {
            int sa, sb;
            if (sel_range(&sa, &sb) && sb > ls && sa <= le) {
                int s0 = sa > ls ? sa : ls, e0 = sb < le ? sb : le;
                int c0 = col_of(ls, s0), c1 = col_of(ls, e0) + (sb > le ? 1 : 0);   /* a selected line break shows as one cell */
                if (c1 > c0)
                    gfx_blend(&clip, ta.x + gutter_w + (c0 - col_off) * cw, y, (c1 - c0) * cw, lh, THEME_ACCENT, 90);
            }
        }
        char numbuf[16];
        snprintf(numbuf, sizeof(numbuf), "%d", line + 1);
        int nw = text_width(&font_mono, numbuf);
        text_draw(&clip, ta.x + gutter_w - 8 - nw, y, &font_mono, numbuf, UI_DIM);
        int from = off_of_col(ls, le, col_off);
        if (from < le) {
            int n = le - from;
            if (n > 512)
                n = utf8_trunc(D.buf + from, 512);       /* never cut a character in half */
            char tmp[513];
            memcpy(tmp, D.buf + from, n);
            tmp[n] = 0;
            text_draw(&clip, ta.x + gutter_w, y, &font_mono, tmp, UI_TEXT);
        }
        off = (le < D.len) ? le + 1 : D.len + 1;
    }

    if (blink) {
        int cy = ta.y + (caret_line - row_off) * lh;
        int cx = ta.x + gutter_w + (caret_col - col_off) * cw;
        if (cy >= ta.y && cy + lh <= ta.y + ta.h)
        {
            /* WP-274: thin 2 px amber caret with a soft glow (like the terminal, but thinner) */
            static const int glow[4] = { 100, 60, 32, 14 };
            for (int g = 0; g < 4; g++) {
                gfx_blend(&clip, cx - 1 - g, cy, 1, lh, THEME_ACCENT, glow[g]);
                gfx_blend(&clip, cx + 2 + g, cy, 1, lh, THEME_ACCENT, glow[g]);
            }
            gfx_fill(&clip, cx, cy, 2, lh, THEME_ACCENT);
        }
    }

    /* status bar */
    int sy = wh - STATUS_H;
    gfx_fill(s, 0, sy, ww, STATUS_H, UI_PANEL);
    gfx_fill(s, 0, sy, ww, 1, UI_BORDER);
    int ty = sy + (STATUS_H - font_ui.line_h) / 2;
    char lc[64];
    snprintf(lc, sizeof(lc), T("Ln %d, Col %d"), caret_line + 1, caret_col + 1);
    text_draw(s, 10, ty, &font_ui, lc, UI_DIM);
    char cc[32];
    snprintf(cc, sizeof(cc), T("%d chars"), utf8_count(D.buf, D.len));
    text_draw(s, 160, ty, &font_ui, cc, UI_DIM);
    const char *msg = status_err[0] ? status_err : (uptime_ms() < saving_until ? T("Saving...") : T("Saved"));
    uint32_t mc = status_err[0] ? UI_DANGER : UI_DIM;
    text_draw(s, ww - 10 - text_width(&font_ui, msg), ty, &font_ui, msg, mc);

    /* closing: the note is saved first; only a real failure shows a dialog */
    if (want_close == 1 && !dlg.open) {
        want_close = 0;
        if (autosave_now(0) == 0) {
            closing_done = 1;
        } else {
            dlg_mode = 1;
            ui_dialog_show(ui, &dlg, T("Couldn't save"), T("The file couldn't be saved. Check that the location exists and has room."), T("OK"), NULL, NULL);
        }
    }
    if (ui_dialog_run(ui, &dlg))
        dlg_mode = 0;

    update_title(w);
}

int main(int argc, char **argv)
{
    const char *initial = argc >= 2 ? argv[1] : "/home/notes.txt";
    strncpy(path, initial, sizeof(path) - 1);
    strncpy(path_edit, initial, sizeof(path_edit) - 1);
    load_file(path);

    struct window w;
    struct ui ui;
    memset(&ui, 0, sizeof(ui));

    char title[300];
    snprintf(title, sizeof(title), T("%s - Notes"), basename_of(path));
    if (win_open(&w, title, 700, 480, ICON_EDITOR, WIN_RESIZABLE) < 0)
        return 1;
    sys_win_ctl(w.id, WINCTL_SET_MIN, (unsigned long)((420 << 16) | 260));
    strncpy(last_title, title, sizeof(last_title) - 1);

    ui.win = &w;
    draw(&ui);
    ui_end(&ui);
    win_present(&w);

    for (;;) {
        struct win_event ev;
        int r = win_wait(&w, &ev, (modified || uptime_ms() < saving_until) ? 100 : ui_timeout(&ui, 530));
        if (r < 0)
            break;
        if (r > 0 && ev.type == WEV_CLOSE) {
            if (!modified)
                break;
            want_close = 1;
        }
        if (r > 0 && ev.type == WEV_FOCUS && !ev.x)
            autosave_now(0);
        if (modified && uptime_ms() - last_edit_ms >= 1500)
            autosave_now(0);
        if (r > 0) {
            if (ev.type == WEV_KEY)
                blink = 1;           /* caret stays solid while typing, like Notepad */
            ui_feed(&ui, &ev);
        } else if (!ui.modal)
            blink = !blink;
        draw(&ui);
        ui_end(&ui);
        win_present(&w);
        if (closing_done)
            break;
    }

    win_close(&w);
    return 0;
}
