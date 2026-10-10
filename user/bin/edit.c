/*
 * edit - A small nano-like full-screen text editor for Monis.
 */

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <fcntl.h>
#include <sys/stat.h>
#include <monis.h>
#include <ctype.h>
#include <monis/i18n.h>

enum EditorKey {
    KEY_NONE = 0,
    KEY_ARROW_LEFT = 1000,
    KEY_ARROW_RIGHT,
    KEY_ARROW_UP,
    KEY_ARROW_DOWN,
    KEY_HOME,
    KEY_END,
    KEY_PAGE_UP,
    KEY_PAGE_DOWN,
    KEY_DELETE
};

typedef struct {
    char *chars;
    int len;
    int cap;
} line_t;

typedef struct {
    int cx, cy;
    int rx;
    int row_off;
    int col_off;
    int screen_rows;
    int screen_cols;
    int num_lines;
    int lines_cap;
    line_t *lines;
    int modified;
    char *filename;
    char *clipboard;
    char status_msg[128];
    int quit_warn;
    int prompt_active;
    int prompt_cursor_col;
} editor_t;

static editor_t E;
static int orig_mode = -1;
static int cleaned_up = 0;

/* Terminal restore and cleanup */
static void editor_cleanup(void) {
    if (!cleaned_up) {
        cleaned_up = 1;
        write(1, "\x1b[2J\x1b[H\x1b[?25h", 14);
        if (orig_mode != -1) {
            tty_setmode(orig_mode);
        }
    }
}

static void editor_oom(void) {
    editor_cleanup();
    fprintf(stderr, "edit: out of memory\n");
    exit(1);
}

static void *xrealloc(void *ptr, size_t size) {
    void *new_ptr = realloc(ptr, size);
    if (!new_ptr && size != 0) {
        editor_oom();
    }
    return new_ptr;
}

static void *xmalloc(size_t size) {
    void *p = malloc(size);
    if (!p && size != 0) {
        editor_oom();
    }
    return p;
}

static char *xstrdup(const char *s) {
    if (!s) return NULL;
    char *p = strdup(s);
    if (!p) {
        editor_oom();
    }
    return p;
}

/* Append buffer for building single-write screen updates */
struct abuf {
    char *b;
    int len;
    int cap;
};

#define ABUF_INIT {NULL, 0, 0}

static void abuf_append(struct abuf *ab, const char *s, int len) {
    if (len <= 0) return;
    if (ab->len + len >= ab->cap) {
        int new_cap = (ab->cap == 0) ? 1024 : ab->cap * 2;
        while (ab->len + len >= new_cap) {
            new_cap *= 2;
        }
        ab->b = xrealloc(ab->b, new_cap);
        ab->cap = new_cap;
    }
    memcpy(&ab->b[ab->len], s, len);
    ab->len += len;
}

static void abuf_free(struct abuf *ab) {
    free(ab->b);
    ab->b = NULL;
    ab->len = 0;
    ab->cap = 0;
}

/* Line management */
static void line_set(line_t *l, const char *s, int len) {
    l->len = len;
    l->cap = len + 16;
    l->chars = xmalloc(l->cap);
    if (len > 0 && s) {
        memcpy(l->chars, s, len);
    }
    l->chars[len] = '\0';
}

static void line_insert_char(line_t *l, int at, char c) {
    if (at < 0) at = 0;
    if (at > l->len) at = l->len;
    if (l->len + 2 > l->cap) {
        l->cap = (l->cap < 16) ? 16 : l->cap * 2;
        l->chars = xrealloc(l->chars, l->cap);
    }
    memmove(&l->chars[at + 1], &l->chars[at], l->len - at);
    l->chars[at] = c;
    l->len++;
    l->chars[l->len] = '\0';
}

static void line_insert_str(line_t *l, int at, const char *s, int slen) {
    if (at < 0) at = 0;
    if (at > l->len) at = l->len;
    if (slen <= 0) return;
    if (l->len + slen + 1 > l->cap) {
        while (l->len + slen + 1 > l->cap) {
            l->cap = (l->cap < 16) ? 16 : l->cap * 2;
        }
        l->chars = xrealloc(l->chars, l->cap);
    }
    memmove(&l->chars[at + slen], &l->chars[at], l->len - at);
    memcpy(&l->chars[at], s, slen);
    l->len += slen;
    l->chars[l->len] = '\0';
}

static void line_delete_char(line_t *l, int at) {
    if (at < 0 || at >= l->len) return;
    memmove(&l->chars[at], &l->chars[at + 1], l->len - at);
    l->len--;
}

static void line_free(line_t *l) {
    free(l->chars);
    l->chars = NULL;
    l->len = 0;
    l->cap = 0;
}

/* Tabs in loaded files are shown as spaces (tab stops of 4) */
static char *line_render(const line_t *l, int *out_len) {
    int rlen = 0;
    for (int i = 0; i < l->len; i++) {
        if (l->chars[i] == '\t') {
            rlen += (4 - (rlen % 4));
        } else {
            rlen++;
        }
    }
    char *r = xmalloc(rlen + 1);
    int idx = 0;
    for (int i = 0; i < l->len; i++) {
        if (l->chars[i] == '\t') {
            int spaces = 4 - (idx % 4);
            while (spaces--) {
                r[idx++] = ' ';
            }
        } else {
            r[idx++] = l->chars[i];
        }
    }
    r[idx] = '\0';
    if (out_len) *out_len = idx;
    return r;
}

static int line_cx_to_rx(const line_t *l, int cx) {
    int rx = 0;
    for (int i = 0; i < cx && i < l->len; i++) {
        if (l->chars[i] == '\t') {
            rx += (4 - (rx % 4));
        } else {
            rx++;
        }
    }
    return rx;
}

/* Editor buffer operations */
static void editor_append_line(editor_t *ed, const char *s, int len) {
    if (ed->num_lines + 1 > ed->lines_cap) {
        ed->lines_cap = (ed->lines_cap < 8) ? 8 : ed->lines_cap * 2;
        ed->lines = xrealloc(ed->lines, sizeof(line_t) * ed->lines_cap);
    }
    line_set(&ed->lines[ed->num_lines], s, len);
    ed->num_lines++;
}

static void editor_insert_line(editor_t *ed, int at, const char *s, int len) {
    if (at < 0) at = 0;
    if (at > ed->num_lines) at = ed->num_lines;
    if (ed->num_lines + 1 > ed->lines_cap) {
        ed->lines_cap = (ed->lines_cap < 8) ? 8 : ed->lines_cap * 2;
        ed->lines = xrealloc(ed->lines, sizeof(line_t) * ed->lines_cap);
    }
    memmove(&ed->lines[at + 1], &ed->lines[at], sizeof(line_t) * (ed->num_lines - at));
    line_set(&ed->lines[at], s, len);
    ed->num_lines++;
    ed->modified = 1;
}

static void editor_delete_line(editor_t *ed, int at) {
    if (at < 0 || at >= ed->num_lines) return;
    line_free(&ed->lines[at]);
    memmove(&ed->lines[at], &ed->lines[at + 1], sizeof(line_t) * (ed->num_lines - at - 1));
    ed->num_lines--;
    ed->modified = 1;
}

static void editor_join_lines(editor_t *ed, int at) {
    if (at < 0 || at >= ed->num_lines - 1) return;
    line_t *cur = &ed->lines[at];
    line_t *next = &ed->lines[at + 1];
    line_insert_str(cur, cur->len, next->chars, next->len);
    editor_delete_line(ed, at + 1);
}

static void editor_split_line(editor_t *ed) {
    line_t *cur = &ed->lines[ed->cy];
    int split_at = ed->cx;
    if (split_at > cur->len) split_at = cur->len;

    const char *rest = &cur->chars[split_at];
    int rest_len = cur->len - split_at;

    editor_insert_line(ed, ed->cy + 1, rest, rest_len);

    cur = &ed->lines[ed->cy];
    cur->len = split_at;
    cur->chars[split_at] = '\0';

    ed->cy++;
    ed->cx = 0;
    ed->modified = 1;
}

static void editor_cut_line(editor_t *ed) {
    if (ed->num_lines == 0) return;
    line_t *cur = &ed->lines[ed->cy];

    free(ed->clipboard);
    ed->clipboard = xstrdup(cur->chars);

    if (ed->num_lines == 1) {
        cur->len = 0;
        cur->chars[0] = '\0';
        ed->cx = 0;
        ed->modified = 1;
    } else {
        editor_delete_line(ed, ed->cy);
        if (ed->cy >= ed->num_lines) {
            ed->cy = ed->num_lines - 1;
        }
        if (ed->cx > ed->lines[ed->cy].len) {
            ed->cx = ed->lines[ed->cy].len;
        }
    }
}

static void editor_paste_line(editor_t *ed) {
    if (!ed->clipboard) return;

    if (ed->num_lines == 1 && ed->lines[0].len == 0) {
        line_set(&ed->lines[0], ed->clipboard, strlen(ed->clipboard));
        ed->cx = 0;
        ed->modified = 1;
        return;
    }

    editor_insert_line(ed, ed->cy, ed->clipboard, strlen(ed->clipboard));
    ed->cx = 0;
}

static void editor_set_status_msg(editor_t *ed, const char *fmt, ...) {
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(ed->status_msg, sizeof(ed->status_msg), fmt, ap);
    va_end(ap);
}

/* Key input parser */
static char inbuf[32];
static int inbuf_len = 0;
static int inbuf_pos = 0;

static int read_byte(void) {
    if (inbuf_pos < inbuf_len) {
        return (unsigned char)inbuf[inbuf_pos++];
    }
    inbuf_pos = 0;
    int n = read(0, inbuf, sizeof(inbuf));
    if (n <= 0) return -1;
    inbuf_len = n;
    return (unsigned char)inbuf[inbuf_pos++];
}

static int read_key(void) {
    int c = read_byte();
    if (c == -1) return -1;

    if (c == 27) {
        if (inbuf_pos < inbuf_len) {
            int c2 = read_byte();
            if (c2 == '[') {
                if (inbuf_pos < inbuf_len) {
                    int c3 = read_byte();
                    if (c3 >= '0' && c3 <= '9') {
                        if (inbuf_pos < inbuf_len) {
                            int c4 = read_byte();
                            if (c4 == '~') {
                                switch (c3) {
                                    case '1': return KEY_HOME;
                                    case '3': return KEY_DELETE;
                                    case '4': return KEY_END;
                                    case '5': return KEY_PAGE_UP;
                                    case '6': return KEY_PAGE_DOWN;
                                    case '7': return KEY_HOME;
                                    case '8': return KEY_END;
                                }
                            }
                        }
                    } else {
                        switch (c3) {
                            case 'A': return KEY_ARROW_UP;
                            case 'B': return KEY_ARROW_DOWN;
                            case 'C': return KEY_ARROW_RIGHT;
                            case 'D': return KEY_ARROW_LEFT;
                            case 'H': return KEY_HOME;
                            case 'F': return KEY_END;
                        }
                    }
                }
            } else if (c2 == 'O') {
                if (inbuf_pos < inbuf_len) {
                    int c3 = read_byte();
                    if (c3 == 'H') return KEY_HOME;
                    if (c3 == 'F') return KEY_END;
                }
            }
        }
        return 27;
    }
    return c;
}

/* File loading & saving */
static void editor_open(editor_t *ed, const char *filename) {
    if (filename && filename[0] != '\0') {
        ed->filename = xstrdup(filename);
    } else {
        ed->filename = NULL;
    }

    if (!ed->filename) {
        editor_append_line(ed, "", 0);
        ed->modified = 0;
        return;
    }

    int fd = open(ed->filename, O_RDONLY);
    if (fd < 0) {
        editor_append_line(ed, "", 0);
        ed->modified = 0;
        return;
    }

    struct stat st;
    if (fstat(fd, &st) < 0) {
        close(fd);
        editor_append_line(ed, "", 0);
        ed->modified = 0;
        return;
    }

    size_t size = st.st_size;
    char *buf = xmalloc(size + 1);

    size_t total_read = 0;
    while (total_read < size) {
        ssize_t n = read(fd, buf + total_read, size - total_read);
        if (n <= 0) break;
        total_read += n;
    }
    close(fd);
    buf[total_read] = '\0';

    char *p = buf;
    char *end = buf + total_read;
    while (p < end) {
        char *line_start = p;
        while (p < end && *p != '\n') {
            p++;
        }
        int line_len = p - line_start;
        if (line_len > 0 && line_start[line_len - 1] == '\r') {
            line_len--;
        }
        editor_append_line(ed, line_start, line_len);
        if (p < end && *p == '\n') {
            p++;
        }
    }
    free(buf);

    if (ed->num_lines == 0) {
        editor_append_line(ed, "", 0);
    }
    ed->modified = 0;
}

static char *editor_prompt(editor_t *ed, const char *prompt);

static int editor_save(editor_t *ed) {
    if (!ed->filename) {
        char *new_name = editor_prompt(ed, T("Save as: "));
        if (!new_name || new_name[0] == '\0') {
            free(new_name);
            editor_set_status_msg(ed, "%s", T("Save canceled"));
            return -1;
        }
        ed->filename = new_name;
    }

    int fd = open(ed->filename, O_WRONLY | O_CREAT | O_TRUNC, 0644);
    if (fd < 0) {
        editor_set_status_msg(ed, "%s", T("Error: cannot open file for saving"));
        return -1;
    }

    for (int i = 0; i < ed->num_lines; i++) {
        line_t *l = &ed->lines[i];
        if (l->len > 0) {
            ssize_t w = write(fd, l->chars, l->len);
            if (w != l->len) {
                close(fd);
                editor_set_status_msg(ed, "%s", T("Error writing file"));
                return -1;
            }
        }
        if (write(fd, "\n", 1) != 1) {
            close(fd);
            editor_set_status_msg(ed, "%s", T("Error writing file"));
            return -1;
        }
    }
    close(fd);
    ed->modified = 0;
    editor_set_status_msg(ed, T("Wrote %d lines"), ed->num_lines);
    return 0;
}

/* Scrolling and Screen redraw */
static void editor_scroll(editor_t *ed) {
    ed->rx = 0;
    if (ed->cy < ed->num_lines) {
        ed->rx = line_cx_to_rx(&ed->lines[ed->cy], ed->cx);
    }

    int text_rows = ed->screen_rows - 2;
    if (text_rows < 1) text_rows = 1;

    if (ed->cy < ed->row_off) {
        ed->row_off = ed->cy;
    }
    if (ed->cy >= ed->row_off + text_rows) {
        ed->row_off = ed->cy - text_rows + 1;
    }
    if (ed->rx < ed->col_off) {
        ed->col_off = ed->rx;
    }
    if (ed->rx >= ed->col_off + ed->screen_cols) {
        ed->col_off = ed->rx - ed->screen_cols + 1;
    }
}

static void editor_refresh_screen(editor_t *ed) {
    int rows = ed->screen_rows, cols = ed->screen_cols;
    if (tty_winsize(&rows, &cols) == 0 && rows > 0 && cols > 0) {
        ed->screen_rows = rows;
        ed->screen_cols = cols;
    }

    editor_scroll(ed);

    struct abuf ab = ABUF_INIT;

    /* Hide cursor and position at home */
    abuf_append(&ab, "\x1b[?25l", 6);
    abuf_append(&ab, "\x1b[H", 3);

    int text_rows = ed->screen_rows - 2;
    if (text_rows < 1) text_rows = 1;

    /* Render text rows */
    for (int y = 0; y < text_rows; y++) {
        int file_row = ed->row_off + y;
        if (file_row < ed->num_lines) {
            int rlen = 0;
            char *r = line_render(&ed->lines[file_row], &rlen);
            if (r) {
                if (ed->col_off < rlen) {
                    int len = rlen - ed->col_off;
                    if (len > ed->screen_cols) len = ed->screen_cols;
                    abuf_append(&ab, &r[ed->col_off], len);
                }
                free(r);
            }
        }
        abuf_append(&ab, "\x1b[K\r\n", 5);
    }

    /* Reverse-video status line */
    abuf_append(&ab, "\x1b[7m", 4);
    if (ed->prompt_active) {
        int len = strlen(ed->status_msg);
        if (len > ed->screen_cols) len = ed->screen_cols;
        abuf_append(&ab, ed->status_msg, len);
        while (len < ed->screen_cols) {
            abuf_append(&ab, " ", 1);
            len++;
        }
    } else {
        const char *fname = ed->filename ? ed->filename : T("[New File]");
        const char *mod = ed->modified ? T(" [Modified]") : "";

        char rstatus[64];
        int rlen = snprintf(rstatus, sizeof(rstatus), T("Ln %d, Col %d  %d %s"),
                            ed->cy + 1, ed->rx + 1, ed->num_lines,
                            ed->num_lines == 1 ? T("line") : T("lines"));

        char lstatus[192];
        int llen;
        if (ed->status_msg[0] != '\0') {
            llen = snprintf(lstatus, sizeof(lstatus), "%s%s  --  %s", fname, mod, ed->status_msg);
        } else {
            llen = snprintf(lstatus, sizeof(lstatus), "%s%s", fname, mod);
        }
        if (llen > ed->screen_cols) llen = ed->screen_cols;
        abuf_append(&ab, lstatus, llen);

        while (llen < ed->screen_cols) {
            if (ed->screen_cols - llen == rlen) {
                abuf_append(&ab, rstatus, rlen);
                llen += rlen;
                break;
            } else {
                abuf_append(&ab, " ", 1);
                llen++;
            }
        }
    }
    abuf_append(&ab, "\x1b[0m\x1b[K\r\n", 9);

    /* Help line */
    const char *help = T("^S Save  ^Q Quit  ^K Cut  ^U Paste  ^F Find  ^G Goto");
    int hlen = strlen(help);
    if (hlen > ed->screen_cols) hlen = ed->screen_cols;
    abuf_append(&ab, help, hlen);
    abuf_append(&ab, "\x1b[K", 3);

    /* Place cursor */
    char cbuf[32];
    int cursor_row, cursor_col;
    if (ed->prompt_active) {
        cursor_row = ed->screen_rows - 1;
        cursor_col = ed->prompt_cursor_col;
        if (cursor_col < 1) cursor_col = 1;
        if (cursor_col > ed->screen_cols) cursor_col = ed->screen_cols;
    } else {
        cursor_row = (ed->cy - ed->row_off) + 1;
        cursor_col = (ed->rx - ed->col_off) + 1;
    }
    snprintf(cbuf, sizeof(cbuf), "\x1b[%d;%dH", cursor_row, cursor_col);
    abuf_append(&ab, cbuf, strlen(cbuf));

    /* Show cursor */
    abuf_append(&ab, "\x1b[?25h", 6);

    /* Single write call for frame update */
    write(1, ab.b, ab.len);
    abuf_free(&ab);
}

/* Prompt for status line input */
static char *editor_prompt(editor_t *ed, const char *prompt) {
    size_t bufsize = 128;
    char *buf = xmalloc(bufsize);
    size_t buflen = 0;
    buf[0] = '\0';

    while (1) {
        editor_set_status_msg(ed, "%s%s", prompt, buf);
        ed->prompt_active = 1;
        ed->prompt_cursor_col = strlen(prompt) + buflen + 1;
        editor_refresh_screen(ed);

        int c = read_key();
        if (c == KEY_DELETE || c == 127 || c == 8) {
            if (buflen > 0) {
                buf[--buflen] = '\0';
            }
        } else if (c == 27) {
            ed->prompt_active = 0;
            editor_set_status_msg(ed, "");
            free(buf);
            return NULL;
        } else if (c == '\r' || c == '\n') {
            ed->prompt_active = 0;
            editor_set_status_msg(ed, "");
            return buf;
        } else if (c >= 32 && c != 127 && c <= 255) {
            if (buflen + 2 >= bufsize) {
                bufsize *= 2;
                buf = xrealloc(buf, bufsize);
            }
            buf[buflen++] = c;
            buf[buflen] = '\0';
        }
    }
}

/* Ctrl+F Find */
static char last_find[128] = "";

static void editor_find(editor_t *ed) {
    char *query = editor_prompt(ed, T("Find: "));
    if (!query) return;

    if (query[0] == '\0') {
        if (last_find[0] != '\0') {
            free(query);
            query = xstrdup(last_find);
        } else {
            free(query);
            return;
        }
    } else {
        strncpy(last_find, query, sizeof(last_find) - 1);
        last_find[sizeof(last_find) - 1] = '\0';
    }

    int current_y = ed->cy;
    int current_x = ed->cx + 1;
    int found = 0;
    int match_y = -1;
    int match_x = -1;

    for (int i = 0; i < ed->num_lines; i++) {
        int y = (current_y + i) % ed->num_lines;
        line_t *row = &ed->lines[y];
        int start_x = (i == 0) ? current_x : 0;
        if (start_x < row->len) {
            char *p = strstr(&row->chars[start_x], query);
            if (p) {
                match_y = y;
                match_x = p - row->chars;
                found = 1;
                break;
            }
        }
    }

    if (!found && current_x > 0) {
        line_t *row = &ed->lines[current_y];
        char *p = strstr(row->chars, query);
        if (p && (p - row->chars) <= ed->cx) {
            match_y = current_y;
            match_x = p - row->chars;
            found = 1;
        }
    }

    if (found) {
        ed->cy = match_y;
        ed->cx = match_x;
        editor_set_status_msg(ed, "");
    } else {
        editor_set_status_msg(ed, T("Not found: %s"), query);
    }
    free(query);
}

/* Ctrl+G Goto line */
static void editor_goto(editor_t *ed) {
    char *input = editor_prompt(ed, T("Goto line: "));
    if (!input) return;
    if (input[0] != '\0') {
        int line = atoi(input);
        if (line < 1) line = 1;
        if (line > ed->num_lines) line = ed->num_lines;
        ed->cy = line - 1;
        ed->cx = 0;
        editor_set_status_msg(ed, "");
    }
    free(input);
}

/* Cursor movement */
static void editor_move_cursor(editor_t *ed, int key) {
    line_t *row = (ed->cy < ed->num_lines) ? &ed->lines[ed->cy] : NULL;

    switch (key) {
        case KEY_ARROW_LEFT:
            if (ed->cx > 0) {
                ed->cx--;
            } else if (ed->cy > 0) {
                ed->cy--;
                ed->cx = ed->lines[ed->cy].len;
            }
            break;
        case KEY_ARROW_RIGHT:
            if (row && ed->cx < row->len) {
                ed->cx++;
            } else if (row && ed->cx == row->len && ed->cy < ed->num_lines - 1) {
                ed->cy++;
                ed->cx = 0;
            }
            break;
        case KEY_ARROW_UP:
            if (ed->cy > 0) {
                ed->cy--;
            }
            break;
        case KEY_ARROW_DOWN:
            if (ed->cy < ed->num_lines - 1) {
                ed->cy++;
            }
            break;
    }

    row = (ed->cy < ed->num_lines) ? &ed->lines[ed->cy] : NULL;
    int rowlen = row ? row->len : 0;
    if (ed->cx > rowlen) {
        ed->cx = rowlen;
    }
}

/* Key event dispatcher */
static int editor_process_key(editor_t *ed) {
    int c = read_key();
    if (c == -1) return 0;

    if (c != 17) {
        ed->quit_warn = 0;
    }

    switch (c) {
        case 19: /* Ctrl+S */
            editor_save(ed);
            break;

        case 17: /* Ctrl+Q */
            if (ed->modified && ed->quit_warn == 0) {
                ed->quit_warn = 1;
                editor_set_status_msg(ed, "%s", T("Warning: unsaved changes! Press Ctrl+Q again to quit"));
                return 1;
            }
            return 0;

        case 11: /* Ctrl+K */
            editor_cut_line(ed);
            break;

        case 21: /* Ctrl+U */
            editor_paste_line(ed);
            break;

        case 6: /* Ctrl+F */
            editor_find(ed);
            break;

        case 7: /* Ctrl+G */
            editor_goto(ed);
            break;

        case '\r':
        case '\n':
            editor_split_line(ed);
            break;

        case '\t':
            line_insert_str(&ed->lines[ed->cy], ed->cx, "    ", 4);
            ed->cx += 4;
            ed->modified = 1;
            break;

        case 127:
        case 8: /* Backspace */
            if (ed->cx > 0) {
                line_delete_char(&ed->lines[ed->cy], ed->cx - 1);
                ed->cx--;
                ed->modified = 1;
            } else if (ed->cx == 0 && ed->cy > 0) {
                int prev_len = ed->lines[ed->cy - 1].len;
                editor_join_lines(ed, ed->cy - 1);
                ed->cy--;
                ed->cx = prev_len;
            }
            break;

        case KEY_DELETE:
            if (ed->cy < ed->num_lines) {
                if (ed->cx < ed->lines[ed->cy].len) {
                    line_delete_char(&ed->lines[ed->cy], ed->cx);
                    ed->modified = 1;
                } else if (ed->cx == ed->lines[ed->cy].len && ed->cy < ed->num_lines - 1) {
                    editor_join_lines(ed, ed->cy);
                }
            }
            break;

        case KEY_ARROW_UP:
        case KEY_ARROW_DOWN:
        case KEY_ARROW_LEFT:
        case KEY_ARROW_RIGHT:
            editor_move_cursor(ed, c);
            break;

        case KEY_HOME:
            ed->cx = 0;
            break;

        case KEY_END:
            if (ed->cy < ed->num_lines) {
                ed->cx = ed->lines[ed->cy].len;
            }
            break;

        case KEY_PAGE_UP: {
            int text_rows = ed->screen_rows - 2;
            if (text_rows < 1) text_rows = 1;
            ed->cy -= text_rows;
            if (ed->cy < 0) ed->cy = 0;
            if (ed->cx > ed->lines[ed->cy].len) {
                ed->cx = ed->lines[ed->cy].len;
            }
            break;
        }

        case KEY_PAGE_DOWN: {
            int text_rows = ed->screen_rows - 2;
            if (text_rows < 1) text_rows = 1;
            ed->cy += text_rows;
            if (ed->cy >= ed->num_lines) ed->cy = ed->num_lines - 1;
            if (ed->cx > ed->lines[ed->cy].len) {
                ed->cx = ed->lines[ed->cy].len;
            }
            break;
        }

        case 27:
            break;

        default:
            if (c >= 32 && c != 127 && c <= 255) {
                line_insert_char(&ed->lines[ed->cy], ed->cx, (char)c);
                ed->cx++;
                ed->modified = 1;
            }
            break;
    }

    if (c != 19 && c != 17 && c != 6 && c != 7) {
        ed->status_msg[0] = '\0';
    }

    return 1;
}

static void editor_init(editor_t *ed) {
    memset(ed, 0, sizeof(*ed));
    int rows = 24, cols = 80;
    if (tty_winsize(&rows, &cols) < 0 || rows <= 0 || cols <= 0) {
        rows = 24;
        cols = 80;
    }
    ed->screen_rows = rows;
    ed->screen_cols = cols;
}

int main(int argc, char **argv) {
    orig_mode = tty_getmode();
    tty_setmode(0);
    atexit(editor_cleanup);

    editor_init(&E);

    if (argc >= 2) {
        editor_open(&E, argv[1]);
    } else {
        editor_open(&E, NULL);
    }

    while (1) {
        editor_refresh_screen(&E);
        if (!editor_process_key(&E)) {
            break;
        }
    }

    editor_cleanup();
    return 0;
}
