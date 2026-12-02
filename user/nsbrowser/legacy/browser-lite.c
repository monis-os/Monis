/* Monis Browser: a text-first web browser. A child process fetches each page
 * over HTTP or HTTPS (TLS 1.3); the page is parsed into a tree and laid out
 * as headings, paragraphs, lists, tables, links and simple forms, then drawn
 * with the anti-aliased fonts. No JavaScript, CSS or images (yet). */
#include <gui.h>
#include <http.h>
#include <html.h>
#include <tls.h>
#include <image.h>
#include <monis.h>
#include <errno.h>
#include <fcntl.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <sys/wait.h>

#define TABSTRIP_H 38
#define TOOLBAR_H  46
#define STATUS_H   24
#define MAX_TABS   10
#define TAB_MAXW   220
#define TAB_MINW   90
#define TAB_PLUSW  34
#define CONTENT_W  920
#define MARGIN     24
#define SCROLLBAR  12
#define LEADING    4
#define CELL_PAD   6
#define MAXCOLS    24
#define MAX_BODY   (4 << 20)
#define HISTORY    48
#define HOME_URL   "about:home"
#define MAX_IMAGES 60
#define IMG_BYTES  (3 << 20)
#define IMG_PIXELS (2048 * 2048)
#define IMAGE_ACCEPT "image/png,image/jpeg,image/gif;q=0.9,*/*;q=0.1"
#define SEARCH_URL "https://lite.duckduckgo.com/lite/?q="

#define PAGE_BG    0xFFFFFF
#define PAGE_TEXT  0x1F2328
#define PAGE_LINK  0x0B57D0
#define PAGE_DIM   0x6B7280
#define PAGE_RULE  0xD8DEE4
#define CODE_BG    0xF3F4F6
#define BAR_BG     0x23262D

enum { IT_TEXT, IT_RECT, IT_BULLET, IT_FIELD, IT_IMAGE };
enum { IMG_NEW, IMG_LOADING, IMG_READY, IMG_FAILED };
enum { F_TEXT, F_BUTTON, F_CHECK, F_RADIO, F_SELECT };
enum { ID_ADDRESS = 1, ID_BACK = 10, ID_FORWARD, ID_RELOAD, ID_HOME, ID_FIELD = 2000 };

struct item {
    uint8_t kind;
    bool underline;                /* IT_BULLET: hollow */
    int x, y, w, h;
    const struct font *font;
    uint32_t color;
    int link, field, img;
    int text, len;                 /* IT_TEXT: arena offset and length */
    int line;                      /* line it belongs to; -1 = not part of a line */
};

struct field {
    const struct html_node *node, *form;
    int type;
    bool checked;
    int sel;                       /* F_SELECT: chosen option */
    char value[256];               /* text, or the label of buttons/selects */
};

struct img {
    char *url;
    int state;                     /* IMG_* */
    struct bitmap orig, shown;     /* as decoded / scaled to the layout size */
    int pid;                       /* child fetching it */
    char path[64];
};

struct page {
    char url[URL_MAX], base[URL_MAX];
    char title[160];
    char info[200];
    char *src;
    struct html_node *doc;
    struct item *items;
    int nitems, icap;
    char *arena;
    int alen, acap;
    char **links;
    int nlinks, lcap;
    struct field *fields;
    int nfields, fcap;
    struct img *imgs;
    int nimgs, imcap;
    bool relayout;                 /* an image arrived: lay out again soon */
    int width, height;
};

struct style {
    int size;                      /* 0 text, 1-3 h1-h3, 4 small headings */
    bool bold, italic, mono, pre, underline;
    uint32_t color;
    int link;
};

struct layout {
    int x0, right, x, y, top;
    int line, line_first;
    int asc, desc;
    bool empty, space, center;
    int margin;
    int list_kind, list_n, list_depth;
    int depth;
};

struct load_hdr {
    int err, status, secure, truncated;
    size_t len;
    char url[URL_MAX];
    char type[96];
    char security[48];
};

/* Each open tab keeps its own page, history and loader; `pg`, `scroll` and
 * the rest below are macros onto the fields of the *current* tab `T`, so the
 * bulk of the file (written before tabs existed) keeps working unchanged --
 * only the code that must reach into another tab (closing one, polling a
 * background loader) swaps `T` for a moment and swaps it back. */
/* field names carry a t_ prefix so they don't collide, after `->`, with the
 * macros below that alias them to the current tab `T` */
struct tab {
    struct page t_pg;
    int t_scroll, t_hover_link, t_focus_field;
    bool t_sb_drag;
    bool t_addr_fresh;            /* address just focused: typing replaces it */
    char t_address[URL_MAX];
    char t_history[HISTORY][URL_MAX];
    int t_hist_n, t_hist_pos;
    int t_loader;
    char t_load_path[64], t_loading_url[URL_MAX];
    int64_t t_load_t0;
    int64_t t_last_relayout;
    char t_home_query[160];       /* New Tab page search box */
};

static struct window w;
static struct ui ui;
static struct tab tabs[MAX_TABS];
static int ntabs, active_tab;
static struct tab *T;
static struct layout L;
static int load_seq;
static struct { int pid; char path[64]; } orphans[8];

#define pg            (T->t_pg)
#define scroll        (T->t_scroll)
#define hover_link    (T->t_hover_link)
#define focus_field   (T->t_focus_field)
#define sb_drag       (T->t_sb_drag)
#define addr_fresh    (T->t_addr_fresh)
#define address       (T->t_address)
#define history       (T->t_history)
#define hist_n        (T->t_hist_n)
#define hist_pos      (T->t_hist_pos)
#define loader        (T->t_loader)
#define load_path     (T->t_load_path)
#define loading_url   (T->t_loading_url)
#define load_t0       (T->t_load_t0)
#define last_relayout (T->t_last_relayout)
#define home_query    (T->t_home_query)

static void tab_init(struct tab *t)
{
    memset(t, 0, sizeof *t);
    t->t_hover_link = -1;
    t->t_focus_field = -1;
    t->t_hist_pos = -1;
    t->t_loader = -1;
}

static const char *const HIDDEN_TAGS[] = {
    "head", "script", "style", "template", "svg", "iframe", "object", "embed", "canvas", "video",
    "audio", "map", "title", "meta", "link", "base", "datalist", "noembed", "option", "math", NULL,
};
static const char *const BLOCK_TAGS[] = {
    "p", "div", "dl", "form", "header", "footer", "nav", "section", "article", "main", "aside",
    "figure", "figcaption", "address", "center", "details", "summary", "fieldset", "legend",
    "hgroup", "dialog", "caption", "body", "html", "noscript", "search", NULL,
};

/* ---- small helpers ---- */

static int lower(int c)
{
    return c >= 'A' && c <= 'Z' ? c + 32 : c;
}

static bool eq_ci(const char *a, const char *b)
{
    for (; *a && *b; a++, b++)
        if (lower((unsigned char)*a) != lower((unsigned char)*b))
            return false;
    return !*a && !*b;
}

static bool has_word_ci(const char *s, const char *word)
{
    size_t n = strlen(word);
    while (*s) {
        while (*s == ' ' || *s == '\t' || *s == '\n')
            s++;
        const char *e = s;
        while (*e && *e != ' ' && *e != '\t' && *e != '\n')
            e++;
        if ((size_t)(e - s) == n) {
            size_t i = 0;
            while (i < n && lower((unsigned char)s[i]) == word[i])
                i++;
            if (i == n)
                return true;
        }
        s = e;
    }
    return false;
}

static bool is_space(char c)
{
    return c == ' ' || c == '\t' || c == '\n' || c == '\r' || c == '\f';
}

static char *sdup(const char *s)
{
    size_t n = strlen(s) + 1;
    char *p = malloc(n);
    if (p)
        memcpy(p, s, n);
    return p;
}

static void copy(char *dst, const char *src, size_t n)
{
    size_t i = 0;
    for (; i + 1 < n && src[i]; i++)
        dst[i] = src[i];
    if (n)
        dst[i] = 0;
}

static bool tag_in(const char *t, const char *const *list)
{
    for (; *list; list++)
        if (!strcmp(t, *list))
            return true;
    return false;
}

static int hexv(int c)
{
    if (c >= '0' && c <= '9')
        return c - '0';
    c = lower(c);
    return c >= 'a' && c <= 'f' ? c - 'a' + 10 : -1;
}

static bool parse_color(const char *s, uint32_t *out)
{
    static const struct { const char *name; uint32_t rgb; } names[] = {
        { "white", 0xFFFFFF }, { "black", 0x000000 }, { "red", 0xFF0000 }, { "green", 0x008000 },
        { "blue", 0x0000FF }, { "gray", 0x808080 }, { "grey", 0x808080 }, { "silver", 0xC0C0C0 },
        { "orange", 0xFFA500 }, { "yellow", 0xFFFF00 }, { "navy", 0x000080 }, { "maroon", 0x800000 },
        { "purple", 0x800080 }, { "teal", 0x008080 }, { "olive", 0x808000 }, { "lime", 0x00FF00 },
        { "aqua", 0x00FFFF }, { "cyan", 0x00FFFF }, { "fuchsia", 0xFF00FF }, { "magenta", 0xFF00FF },
        { "lightgray", 0xD3D3D3 }, { "lightgrey", 0xD3D3D3 }, { "darkgray", 0xA9A9A9 },
    };
    while (*s == ' ')
        s++;
    for (size_t i = 0; i < sizeof names / sizeof names[0]; i++)
        if (eq_ci(s, names[i].name)) {
            *out = names[i].rgb;
            return true;
        }
    if (*s == '#')
        s++;
    int n = 0;
    uint32_t v = 0;
    while (s[n] && hexv((unsigned char)s[n]) >= 0 && n < 7)
        v = v << 4 | (uint32_t)hexv((unsigned char)s[n++]);
    if (n == 6) {
        *out = v;
        return true;
    }
    if (n == 3) {
        *out = ((v >> 8) & 0xF) * 0x110000 + ((v >> 4) & 0xF) * 0x1100 + (v & 0xF) * 0x11;
        return true;
    }
    return false;
}

/* appends src HTML-escaped */
static size_t escape(char *dst, size_t cap, const char *src)
{
    size_t n = strlen(dst);
    for (; *src && n + 8 < cap; src++) {
        const char *e = *src == '&' ? "&amp;" : *src == '<' ? "&lt;" : *src == '>' ? "&gt;" : *src == '"' ? "&quot;" : NULL;
        if (e) {
            strcpy(dst + n, e);
            n += strlen(e);
        } else {
            dst[n++] = *src;
        }
    }
    dst[n] = 0;
    return n;
}

static void urlencode(char *dst, size_t cap, const char *src)
{
    static const char hex[] = "0123456789ABCDEF";
    size_t n = strlen(dst);
    for (; *src && n + 4 < cap; src++) {
        unsigned char c = (unsigned char)*src;
        if ((c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') || c == '-' || c == '_' || c == '.' || c == '*') {
            dst[n++] = (char)c;
        } else if (c == ' ') {
            dst[n++] = '+';
        } else {
            dst[n++] = '%';
            dst[n++] = hex[c >> 4];
            dst[n++] = hex[c & 15];
        }
    }
    dst[n] = 0;
}

/* ---- page storage ---- */

static void orphan(int pid, const char *path)
{
    kill(pid, SIGKILL);
    for (int i = 0; i < 8; i++)
        if (orphans[i].pid <= 0) {
            orphans[i].pid = pid;
            copy(orphans[i].path, path, sizeof orphans[i].path);
            return;
        }
    int st;
    waitpid(pid, &st, 0);
    unlink(path);
}

static void page_free(void)
{
    for (int i = 0; i < pg.nimgs; i++) {
        struct img *im = &pg.imgs[i];
        if (im->state == IMG_LOADING)
            orphan(im->pid, im->path);
        bitmap_free(&im->orig);
        bitmap_free(&im->shown);
        free(im->url);
    }
    free(pg.imgs);
    for (int i = 0; i < pg.nlinks; i++)
        free(pg.links[i]);
    free(pg.links);
    free(pg.items);
    free(pg.arena);
    free(pg.fields);
    if (pg.doc)
        html_free(pg.doc);
    free(pg.src);
    memset(&pg, 0, sizeof pg);
}

static bool grow(void **p, int *cap, int need, size_t size)
{
    if (need <= *cap)
        return true;
    int c = *cap ? *cap : 64;
    while (c < need)
        c *= 2;
    void *q = realloc(*p, (size_t)c * size);
    if (!q)
        return false;
    *p = q;
    *cap = c;
    return true;
}

static int add_item(int kind)
{
    if (!grow((void **)&pg.items, &pg.icap, pg.nitems + 1, sizeof(struct item)))
        return -1;
    struct item *it = &pg.items[pg.nitems];
    memset(it, 0, sizeof *it);
    it->kind = (uint8_t)kind;
    it->link = it->field = it->img = -1;
    it->line = L.line;
    return pg.nitems++;
}

static int arena_add(const char *s, int n)
{
    if (!grow((void **)&pg.arena, &pg.acap, pg.alen + n + 1, 1))
        return -1;
    memcpy(pg.arena + pg.alen, s, (size_t)n);
    int off = pg.alen;
    pg.alen += n;
    return off;
}

static int add_link(const char *href)
{
    char url[URL_MAX];
    if (href[0] == '#')
        copy(url, href, sizeof url);           /* same-page anchor: not followed */
    else
        url_resolve(pg.base, href, url, sizeof url);
    if (!grow((void **)&pg.links, &pg.lcap, pg.nlinks + 1, sizeof(char *)))
        return -1;
    char *s = sdup(url);
    if (!s)
        return -1;
    pg.links[pg.nlinks] = s;
    return pg.nlinks++;
}

/* fields keep their values across relayouts, so they are found by node */
static int get_field(const struct html_node *n, bool *fresh)
{
    for (int i = 0; i < pg.nfields; i++)
        if (pg.fields[i].node == n) {
            *fresh = false;
            return i;
        }
    if (!grow((void **)&pg.fields, &pg.fcap, pg.nfields + 1, sizeof(struct field)))
        return -1;
    memset(&pg.fields[pg.nfields], 0, sizeof(struct field));
    pg.fields[pg.nfields].node = n;
    *fresh = true;
    return pg.nfields++;
}

/* ---- layout ---- */

static const struct font *font_of(const struct style *s)
{
    if (s->mono)
        return &font_text_mono;
    switch (s->size) {
    case 1: return &font_h1;
    case 2: return &font_h2;
    case 3: return &font_h3;
    case 4: return &font_text_bold;
    }
    if (s->bold)
        return &font_text_bold;
    return s->italic ? &font_text_italic : &font_text;
}

static void metrics(int asc, int desc)
{
    if (asc > L.asc)
        L.asc = asc;
    if (desc > L.desc)
        L.desc = desc;
}

static void finish_line(void)
{
    if (L.empty)
        return;
    int base = L.y + L.asc;
    int shift = L.center ? (L.right - L.x) / 2 : 0;
    for (int i = L.line_first; i < pg.nitems; i++) {
        struct item *it = &pg.items[i];
        if (it->line != L.line)
            continue;
        if (it->kind == IT_TEXT)
            it->y = base - it->font->ascent;
        else if (it->kind == IT_BULLET)
            it->y = base - it->font->ascent * 3 / 8 - it->h / 2 - 1;
        else if (it->kind == IT_FIELD)
            it->y = base - (it->h - 6);
        else if (it->kind == IT_IMAGE)
            it->y = base - it->h;
        if (shift > 0)
            it->x += shift;
    }
    L.y = base + L.desc + LEADING;
    if (L.y > pg.height)
        pg.height = L.y;
}

static void newline(void)
{
    finish_line();
    L.x = L.x0;
    L.empty = true;
    L.space = false;
    L.asc = L.desc = 0;
    L.line++;
    L.line_first = pg.nitems;
}

/* the pending vertical margin is added when the first content of a line arrives */
static void begin_content(void)
{
    if (!L.empty)
        return;
    if (L.margin && L.y > L.top)
        L.y += L.margin;
    L.margin = 0;
}

static void block(int margin)
{
    if (!L.empty)
        newline();
    if (margin > L.margin)
        L.margin = margin;
}

static void line_break(const struct font *f)
{
    if (L.empty) {
        begin_content();
        L.y += f->line_h + LEADING;
    } else {
        newline();
    }
}

static void place_text(const char *s, int n, int width, int sp, const struct font *f, const struct style *st)
{
    struct item *last = pg.nitems ? &pg.items[pg.nitems - 1] : NULL;
    if (last && last->kind == IT_TEXT && last->line == L.line && last->font == f &&
        last->color == st->color && last->link == st->link && last->underline == st->underline &&
        last->text + last->len == pg.alen && last->x + last->w == L.x) {
        if (sp && arena_add(" ", 1) >= 0)
            last->len++;
        if (arena_add(s, n) >= 0)
            last->len += n;
        last->w += sp + width;
    } else {
        int i = add_item(IT_TEXT);
        int off = arena_add(s, n);
        if (i >= 0 && off >= 0) {
            struct item *it = &pg.items[i];
            it->x = L.x + sp;
            it->y = L.y;
            it->w = width;
            it->h = f->line_h;
            it->font = f;
            it->color = st->color;
            it->link = st->link;
            it->underline = st->underline;
            it->text = off;
            it->len = n;
        }
    }
    L.x += sp + width;
    L.empty = false;
    metrics(f->ascent, f->line_h - f->ascent);
}

static void add_word(const char *s, int n, const struct style *st)
{
    const struct font *f = font_of(st);
    int ww = text_width_utf8(f, s, n);
    int sp = L.space && !L.empty ? text_width_utf8(f, " ", 1) : 0;
    L.space = false;
    if (!L.empty && L.x + sp + ww > L.right) {
        newline();
        sp = 0;
    }
    begin_content();
    while (ww > L.right - L.x && n > 1) {      /* longer than a line: break anywhere */
        int avail = L.right - L.x - sp, k = 0, kw = 0;
        for (int i = 0; i < n;) {
            uint32_t cp;
            int b = utf8_next(s + i, n - i, &cp);
            int cw = text_width_utf8(f, s + i, b);
            if (kw + cw > avail && k)
                break;
            kw += cw;
            i += b;
            k = i;
        }
        if (k >= n)
            break;
        place_text(s, k, kw, sp, f, st);
        s += k;
        n -= k;
        sp = 0;
        newline();
        begin_content();
        ww = text_width_utf8(f, s, n);
    }
    place_text(s, n, ww, sp, f, st);
}

static void put_pre(const char *s, const struct style *st)
{
    const struct font *f = font_of(st);
    while (*s) {
        char line[512];
        int n = 0, col = 0;
        while (*s && *s != '\n' && n < 500) {
            if (*s == '\t') {
                do
                    line[n++] = ' ';
                while (++col % 8 && n < 500);
            } else if (*s != '\r') {
                line[n++] = *s;
                if ((*s & 0xC0) != 0x80)
                    col++;
            }
            s++;
        }
        if (n)
            add_word(line, n, st);
        if (*s == '\n') {
            s++;
            line_break(f);
        }
    }
}

static void put_text(const char *s, const struct style *st)
{
    if (st->pre) {
        put_pre(s, st);
        return;
    }
    while (*s) {
        if (is_space(*s)) {
            if (!L.empty)
                L.space = true;
            s++;
            continue;
        }
        const char *e = s;
        while (*e && !is_space(*e))
            e++;
        add_word(s, (int)(e - s), st);
        s = e;
    }
}

static int run_width(const char *s, const struct font *f)
{
    int w = 0, sp = text_width_utf8(f, " ", 1);
    bool first = true;
    while (*s) {
        while (is_space(*s))
            s++;
        const char *e = s;
        while (*e && !is_space(*e))
            e++;
        if (e > s) {
            w += text_width_utf8(f, s, (int)(e - s)) + (first ? 0 : sp);
            first = false;
        }
        s = e;
    }
    return w;
}

static bool hidden(const struct html_node *e)
{
    if (tag_in(e->tag, HIDDEN_TAGS) || html_attr(e, "hidden"))
        return true;
    const char *type = html_attr(e, "type");
    if (!strcmp(e->tag, "input") && type && eq_ci(type, "hidden"))
        return true;
    const char *style = html_attr(e, "style");
    if (style) {
        char compact[128];
        int n = 0;
        for (const char *p = style; *p && n < 127; p++)
            if (!is_space(*p))
                compact[n++] = (char)lower((unsigned char)*p);
        compact[n] = 0;
        if (strstr(compact, "display:none") || strstr(compact, "visibility:hidden"))
            return true;
    }
    const char *cls = html_attr(e, "class");
    if (cls && (has_word_ci(cls, "sr-only") || has_word_ci(cls, "visually-hidden") ||
                has_word_ci(cls, "screen-reader-text") || has_word_ci(cls, "hidden") ||
                has_word_ci(cls, "d-none") || has_word_ci(cls, "is-hidden") || has_word_ci(cls, "noprint")))
        return true;
    return false;
}

static void text_content(const struct html_node *n, char *buf, size_t cap)
{
    for (const struct html_node *c = n->first; c; c = c->next) {
        if (c->type == HN_TEXT) {
            size_t len = strlen(buf);
            for (const char *p = c->text; *p && len + 1 < cap; p++) {
                if (is_space(*p)) {
                    if (len && buf[len - 1] != ' ')
                        buf[len++] = ' ';
                } else {
                    buf[len++] = *p;
                }
            }
            buf[len] = 0;
        } else if (c->type == HN_ELEMENT && !hidden(c)) {
            text_content(c, buf, cap);
        }
    }
}

static void element(const struct html_node *e, struct style st);

static void walk(const struct html_node *n, struct style st)
{
    for (const struct html_node *c = n->first; c; c = c->next) {
        if (c->type == HN_TEXT)
            put_text(c->text, &st);
        else if (c->type == HN_ELEMENT)
            element(c, st);
    }
}

static void block_children(const struct html_node *e, struct style st, int mtop, int mbottom, int indent, bool center)
{
    block(mtop);
    int x0 = L.x0;
    bool c = L.center;
    L.x0 += indent;
    L.x = L.x0;
    if (center)
        L.center = true;
    walk(e, st);
    block(mbottom);
    L.x0 = x0;
    L.x = L.x0;
    L.center = c;
}

static int add_rect(int x, int y, int w_, int h, uint32_t color)
{
    int i = add_item(IT_RECT);
    if (i >= 0) {
        struct item *it = &pg.items[i];
        it->x = x;
        it->y = y;
        it->w = w_;
        it->h = h;
        it->color = color;
        it->line = -1;
    }
    return i;
}

static const struct html_node *enclosing_form(const struct html_node *n)
{
    for (n = n->parent; n; n = n->parent)
        if (n->type == HN_ELEMENT && !strcmp(n->tag, "form"))
            return n;
    return NULL;
}

/* the option a select shows: the one marked selected, else the first */
static const struct html_node *option_at(const struct html_node *sel, int idx, int *count)
{
    const struct html_node *found = NULL;
    int n = 0;
    for (const struct html_node *c = sel->first; c; c = c->next) {
        const struct html_node *o = c;
        if (c->type == HN_ELEMENT && !strcmp(c->tag, "optgroup"))
            o = c->first;
        for (; o; o = (c == o ? NULL : o->next)) {
            if (o->type == HN_ELEMENT && !strcmp(o->tag, "option")) {
                if (n == idx)
                    found = o;
                n++;
            }
            if (c == o)
                break;
        }
    }
    if (count)
        *count = n;
    return found;
}

static void field_label(struct field *f)
{
    const struct html_node *o = option_at(f->node, f->sel, NULL);
    f->value[0] = 0;
    if (o)
        text_content(o, f->value, sizeof f->value);
}

static void form_field(const struct html_node *e, const struct style *st)
{
    const char *t = e->tag, *type = html_attr(e, "type");
    int ft;
    if (!strcmp(t, "input")) {
        if (!type || eq_ci(type, "text") || eq_ci(type, "search") || eq_ci(type, "email") || eq_ci(type, "url") ||
            eq_ci(type, "tel") || eq_ci(type, "number") || eq_ci(type, "password"))
            ft = F_TEXT;
        else if (eq_ci(type, "submit") || eq_ci(type, "button") || eq_ci(type, "reset") || eq_ci(type, "image"))
            ft = F_BUTTON;
        else if (eq_ci(type, "checkbox"))
            ft = F_CHECK;
        else if (eq_ci(type, "radio"))
            ft = F_RADIO;
        else
            return;
    } else if (!strcmp(t, "button")) {
        ft = F_BUTTON;
    } else if (!strcmp(t, "select")) {
        ft = F_SELECT;
    } else {
        ft = F_TEXT;                           /* textarea: one line is enough here */
    }
    bool fresh;
    int idx = get_field(e, &fresh);
    if (idx < 0)
        return;
    struct field *f = &pg.fields[idx];
    if (fresh) {
        f->type = ft;
        f->form = enclosing_form(e);
        const char *v = html_attr(e, "value");
        if (ft == F_TEXT && !strcmp(t, "textarea"))
            text_content(e, f->value, sizeof f->value);
        else if (ft == F_BUTTON && !strcmp(t, "button"))
            text_content(e, f->value, sizeof f->value);
        else if (v)
            copy(f->value, v, sizeof f->value);
        if (ft == F_BUTTON && !f->value[0])
            copy(f->value, type && eq_ci(type, "reset") ? "Reset" : "Submit", sizeof f->value);
        f->checked = html_attr(e, "checked") != NULL;
        if (ft == F_SELECT) {
            int n;
            option_at(e, 0, &n);
            for (int i = 0; i < n; i++)
                if (html_attr(option_at(e, i, NULL), "selected"))
                    f->sel = i;
            field_label(f);
        }
    }
    const struct font *fn = &font_text;
    int fw, fh = fn->line_h + 10;
    if (ft == F_TEXT) {
        const char *size = html_attr(e, "size");
        fw = size ? atoi(size) * 8 : 220;
        if (!strcmp(t, "textarea"))
            fw = 360;
        fw = fw < 120 ? 120 : fw > 420 ? 420 : fw;
    } else if (ft == F_BUTTON || ft == F_SELECT) {
        fw = text_width_utf8(fn, f->value, -1) + (ft == F_SELECT ? 40 : 28);
    } else {
        fw = fh = 16;
    }
    if (fw > L.right - L.x0)
        fw = L.right - L.x0;
    int sp = L.space && !L.empty ? 6 : 0;
    L.space = false;
    if (!L.empty && L.x + sp + fw > L.right) {
        newline();
        sp = 0;
    }
    begin_content();
    int i = add_item(IT_FIELD);
    if (i >= 0) {
        struct item *it = &pg.items[i];
        it->x = L.x + sp;
        it->y = L.y;
        it->w = fw;
        it->h = fh;
        it->font = fn;
        it->field = idx;
        (void)st;
    }
    L.x += sp + fw + 4;
    L.empty = false;
    metrics(fh - 6, 8);
}

static int attr_px(const struct html_node *e, const char *name)
{
    const char *v = html_attr(e, name);
    if (!v)
        return 0;
    while (*v == ' ')
        v++;
    int n = 0;
    for (; *v >= '0' && *v <= '9'; v++)
        if ((n = n * 10 + (*v - '0')) > 20000)
            return 0;
    while (*v == ' ')
        v++;
    return *v == '%' ? 0 : n;                  /* percentages are unknown here */
}

static int image_index(const char *src)
{
    char url[URL_MAX];
    const char *key = src;
    if (strncmp(src, "data:", 5)) {
        url_resolve(pg.base, src, url, sizeof url);
        key = url;
    }
    for (int i = 0; i < pg.nimgs; i++)
        if (!strcmp(pg.imgs[i].url, key))
            return i;
    if (pg.nimgs >= MAX_IMAGES || !grow((void **)&pg.imgs, &pg.imcap, pg.nimgs + 1, sizeof(struct img)))
        return -1;
    struct img *im = &pg.imgs[pg.nimgs];
    memset(im, 0, sizeof *im);
    if (!(im->url = sdup(key)))
        return -1;
    im->state = IMG_NEW;
    return pg.nimgs++;
}

static void image_item(const struct html_node *e, const struct style *st)
{
    const char *src = html_attr(e, "src"), *lazy = html_attr(e, "data-src");
    if (lazy && *lazy && (!src || !*src || !strncmp(src, "data:", 5)))
        src = lazy;
    int aw = attr_px(e, "width"), ah = attr_px(e, "height");
    if ((aw && aw <= 2) || (ah && ah <= 2))
        return;                                /* spacers and tracking pixels */
    int idx = src && *src ? image_index(src) : -1;
    struct img *im = idx >= 0 ? &pg.imgs[idx] : NULL;
    int iw = 0, ih = 0;
    if (im && im->state == IMG_READY && im->orig.w > 0 && im->orig.h > 0) {
        iw = im->orig.w;
        ih = im->orig.h;
        if (aw && ah) {
            iw = aw;
            ih = ah;
        } else if (aw) {
            ih = (int)((int64_t)ih * aw / iw);
            iw = aw;
        } else if (ah) {
            iw = (int)((int64_t)iw * ah / ih);
            ih = ah;
        }
    } else if (aw && ah && im && im->state != IMG_FAILED) {
        iw = aw;                               /* keep its space while it loads */
        ih = ah;
    }
    if (iw <= 0 || ih <= 0) {                  /* no picture (yet): the alt text */
        const char *alt = html_attr(e, "alt");
        if (alt && *alt) {
            char buf[160] = "[";
            copy(buf + 1, alt, sizeof buf - 3);
            strcat(buf, "]");
            struct style s = *st;
            s.italic = true;
            if (s.link < 0)
                s.color = PAGE_DIM;
            put_text(buf, &s);
        }
        return;
    }
    int maxw = L.right - L.x0;
    if (iw > maxw) {
        ih = (int)((int64_t)ih * maxw / iw);
        iw = maxw;
    }
    if (ih < 1)
        ih = 1;
    int sp = L.space && !L.empty ? text_width_utf8(font_of(st), " ", 1) : 0;
    L.space = false;
    if (!L.empty && L.x + sp + iw > L.right) {
        newline();
        sp = 0;
    }
    begin_content();
    int i = add_item(IT_IMAGE);
    if (i >= 0) {
        struct item *it = &pg.items[i];
        it->x = L.x + sp;
        it->y = L.y;
        it->w = iw;
        it->h = ih;
        it->img = idx;
        it->link = st->link;
    }
    L.x += sp + iw;
    L.empty = false;
    metrics(ih, 0);
}

static int measure(const struct html_node *n, struct style st)
{
    int wsum = 0;
    for (const struct html_node *c = n->first; c; c = c->next) {
        if (c->type == HN_TEXT) {
            wsum += run_width(c->text, font_of(&st));
        } else if (c->type == HN_ELEMENT && !hidden(c)) {
            struct style s = st;
            const char *t = c->tag;
            if (!strcmp(t, "b") || !strcmp(t, "strong") || !strcmp(t, "th"))
                s.bold = true;
            if (!strcmp(t, "input") || !strcmp(t, "select") || !strcmp(t, "textarea"))
                wsum += 160;
            else if (!strcmp(t, "img")) {
                const char *alt = html_attr(c, "alt");
                int aw = attr_px(c, "width");
                wsum += aw ? aw : alt ? run_width(alt, font_of(&s)) + 16 : 0;
            } else
                wsum += measure(c, s) + 4;
        }
    }
    return wsum;
}

static void table(const struct html_node *t, struct style st)
{
    int nrows = 0;
    /* collect the rows (directly or inside thead/tbody/tfoot) */
    const struct html_node **rows = NULL;
    int cap = 0;
    for (const struct html_node *c = t->first; c; c = c->next) {
        if (c->type != HN_ELEMENT)
            continue;
        if (!strcmp(c->tag, "caption")) {
            block_children(c, st, 6, 4, 0, true);
            continue;
        }
        const struct html_node *r = c, *end = c->next;
        if (!strcmp(c->tag, "thead") || !strcmp(c->tag, "tbody") || !strcmp(c->tag, "tfoot")) {
            r = c->first;
            end = NULL;
        }
        for (; r && r != end; r = r->next) {
            if (r->type != HN_ELEMENT || strcmp(r->tag, "tr") || hidden(r))
                continue;
            if (!grow((void **)&rows, &cap, nrows + 1, sizeof *rows))
                break;
            rows[nrows++] = r;
            if (r == c)
                break;
        }
    }
    if (!nrows) {
        free(rows);
        return;
    }

    /* column widths from the cells' natural (one line) widths */
    int nat[MAXCOLS] = { 0 }, wid[MAXCOLS] = { 0 }, ncols = 0;
    for (int i = 0; i < nrows; i++) {
        int col = 0;
        for (const struct html_node *c = rows[i]->first; c && col < MAXCOLS; c = c->next) {
            if (c->type != HN_ELEMENT || (strcmp(c->tag, "td") && strcmp(c->tag, "th")))
                continue;
            const char *cs = html_attr(c, "colspan");
            int span = cs ? atoi(cs) : 1;
            span = span < 1 ? 1 : span > MAXCOLS - col ? MAXCOLS - col : span;
            if (span == 1) {
                struct style s = st;
                if (!strcmp(c->tag, "th"))
                    s.bold = true;
                int m = measure(c, s) + 2 * CELL_PAD;
                if (m > nat[col])
                    nat[col] = m;
            }
            col += span;
        }
        if (col > ncols)
            ncols = col;
    }
    if (!ncols) {
        free(rows);
        return;
    }
    int avail = L.right - L.x0, total = 0;
    for (int c = 0; c < ncols; c++) {
        if (nat[c] < 2 * CELL_PAD + 8)
            nat[c] = 2 * CELL_PAD + 8;
        total += nat[c];
    }
    if (total <= avail) {
        memcpy(wid, nat, sizeof wid);
        const char *tw = html_attr(t, "width");
        if (tw && strchr(tw, '%')) {           /* stretch percentage-wide tables */
            int target = avail * (atoi(tw) > 100 ? 100 : atoi(tw)) / 100;
            if (target > total)
                for (int c = 0; c < ncols; c++)
                    wid[c] += (int)((int64_t)(target - total) * nat[c] / total);
        }
    } else {
        int share = avail / ncols, rest = avail, big = 0;
        for (int c = 0; c < ncols; c++) {
            if (nat[c] <= share) {
                wid[c] = nat[c];
                rest -= nat[c];
            } else {
                big += nat[c];
            }
        }
        for (int c = 0; c < ncols; c++)
            if (!wid[c])
                wid[c] = big ? (int)((int64_t)nat[c] * rest / big) : share;
    }
    int sumw = 0;
    for (int c = 0; c < ncols; c++)
        sumw += wid[c];

    block(8);
    begin_content();
    int x0 = L.x0, right = L.right, top0 = L.top, ttop = L.y;
    bool center = L.center;
    uint32_t color;
    const char *bg = html_attr(t, "bgcolor");
    int tbg = bg && parse_color(bg, &color) ? add_rect(x0, ttop, sumw, 0, color) : -1;
    for (int i = 0; i < nrows; i++) {
        int top = L.y, bottom = top, x = x0, col = 0;
        const char *rb = html_attr(rows[i], "bgcolor");
        int rbg = rb && parse_color(rb, &color) ? add_rect(x0, top, sumw, 0, color) : -1;
        int cells[MAXCOLS], ncell = 0;
        for (const struct html_node *c = rows[i]->first; c && col < ncols; c = c->next) {
            if (c->type != HN_ELEMENT || (strcmp(c->tag, "td") && strcmp(c->tag, "th")))
                continue;
            const char *cs = html_attr(c, "colspan");
            int span = cs ? atoi(cs) : 1;
            span = span < 1 ? 1 : span > ncols - col ? ncols - col : span;
            int cw = 0;
            for (int k = col; k < col + span; k++)
                cw += wid[k];
            const char *cb = html_attr(c, "bgcolor");
            if (cb && parse_color(cb, &color))
                cells[ncell++] = add_rect(x, top, cw, 0, color);
            L.x0 = x + CELL_PAD;
            L.right = x + cw - CELL_PAD;
            if (L.right < L.x0 + 8)
                L.right = L.x0 + 8;
            L.x = L.x0;
            L.y = L.top = top + 3;
            L.empty = true;
            L.space = false;
            L.margin = 0;
            L.asc = L.desc = 0;
            L.line++;
            L.line_first = pg.nitems;
            const char *al = html_attr(c, "align");
            L.center = al ? eq_ci(al, "center") : !strcmp(c->tag, "th");
            struct style s = st;
            if (!strcmp(c->tag, "th"))
                s.bold = true;
            walk(c, s);
            newline();
            if (L.y + 3 > bottom)
                bottom = L.y + 3;
            x += cw;
            col += span;
        }
        if (rbg >= 0)
            pg.items[rbg].h = bottom - top;
        for (int k = 0; k < ncell; k++)
            if (cells[k] >= 0)
                pg.items[cells[k]].h = bottom - top;
        L.y = bottom;
    }
    L.x0 = x0;
    L.right = right;
    L.top = top0;
    L.center = center;
    L.x = L.x0;
    L.empty = true;
    L.asc = L.desc = 0;
    L.line++;
    L.line_first = pg.nitems;
    if (tbg >= 0)
        pg.items[tbg].h = L.y - ttop;
    if (L.y > pg.height)
        pg.height = L.y;
    block(8);
    free(rows);
}

static void element_body(const struct html_node *e, struct style st);

static void element(const struct html_node *e, struct style st)
{
    if (hidden(e))
        return;
    if (L.depth > 150) {                       /* absurdly deep: keep the text, drop the structure */
        for (const struct html_node *c = e->first; c; c = c->next)
            if (c->type == HN_TEXT)
                put_text(c->text, &st);
        return;
    }
    L.depth++;
    element_body(e, st);
    L.depth--;
}

static void element_body(const struct html_node *e, struct style st)
{
    const char *t = e->tag;
    const char *align = html_attr(e, "align");
    bool center = (align && eq_ci(align, "center")) || !strcmp(t, "center");

    if (!strcmp(t, "br")) {
        line_break(font_of(&st));
    } else if (!strcmp(t, "hr")) {
        block(12);
        begin_content();
        add_rect(L.x0, L.y, L.right - L.x0, 1, PAGE_RULE);
        L.y += 1;
        block(12);
    } else if (!strcmp(t, "img")) {
        image_item(e, &st);
    } else if (!strcmp(t, "input") || !strcmp(t, "button") || !strcmp(t, "select") || !strcmp(t, "textarea")) {
        form_field(e, &st);
    } else if (!strcmp(t, "table")) {
        table(e, st);
    } else if (t[0] == 'h' && t[1] >= '1' && t[1] <= '6' && !t[2]) {
        static const int margin[] = { 0, 22, 20, 16, 14, 12, 12 };
        int lvl = t[1] - '0';
        st.size = lvl <= 3 ? lvl : 4;
        block_children(e, st, margin[lvl], margin[lvl] * 2 / 3, 0, center);
    } else if (!strcmp(t, "ul") || !strcmp(t, "ol") || !strcmp(t, "menu") || !strcmp(t, "dir")) {
        int kind = L.list_kind, n = L.list_n;
        L.list_kind = t[0] == 'o';
        const char *start = html_attr(e, "start");
        L.list_n = start ? atoi(start) : 1;
        L.list_depth++;
        int m = L.list_depth == 1 ? 10 : 2;
        block_children(e, st, m, m, 28, false);
        L.list_depth--;
        L.list_kind = kind;
        L.list_n = n;
    } else if (!strcmp(t, "li")) {
        block(3);
        begin_content();
        const struct font *f = font_of(&st);
        if (L.list_kind) {
            char num[16];
            snprintf(num, sizeof num, "%d.", L.list_n++);
            int nw = text_width_utf8(f, num, -1);
            int i = add_item(IT_TEXT), off = arena_add(num, (int)strlen(num));
            if (i >= 0 && off >= 0) {
                struct item *it = &pg.items[i];
                it->x = L.x0 - nw - 8;
                it->y = L.y;
                it->w = nw;
                it->h = f->line_h;
                it->font = f;
                it->color = st.color;
                it->text = off;
                it->len = (int)strlen(num);
            }
        } else {
            int i = add_item(IT_BULLET);
            if (i >= 0) {
                struct item *it = &pg.items[i];
                it->x = L.x0 - 15;
                it->y = L.y + f->ascent / 2;
                it->w = it->h = 6;
                it->font = f;
                it->color = st.color;
                it->underline = L.list_depth > 1;
            }
        }
        metrics(f->ascent, f->line_h - f->ascent);
        walk(e, st);
        block(3);
    } else if (!strcmp(t, "dt")) {
        st.bold = true;
        block_children(e, st, 6, 2, 0, false);
    } else if (!strcmp(t, "dd")) {
        block_children(e, st, 2, 4, 28, false);
    } else if (!strcmp(t, "blockquote")) {
        block(12);
        begin_content();
        int bar = add_rect(L.x0 + 4, L.y, 3, 0, PAGE_RULE);
        int y0 = L.y;
        st.color = 0x4B5563;
        block_children(e, st, 0, 0, 24, false);
        if (bar >= 0)
            pg.items[bar].h = L.y - y0;
        block(12);
    } else if (!strcmp(t, "pre") || !strcmp(t, "listing") || !strcmp(t, "xmp") || !strcmp(t, "plaintext")) {
        block(12);
        begin_content();
        int bg = add_rect(L.x0 - 8, L.y - 6, L.right - L.x0 + 16, 0, CODE_BG);
        int y0 = L.y;
        st.pre = st.mono = true;
        L.x0 += 4;
        L.x = L.x0;
        walk(e, st);
        newline();
        L.x0 -= 4;
        L.x = L.x0;
        if (bg >= 0)
            pg.items[bg].h = L.y - y0 + 10;
        L.y += 6;
        block(12);
    } else if (!strcmp(t, "a")) {
        const char *href = html_attr(e, "href");
        if (href && *href && strncmp(href, "javascript:", 11)) {
            st.link = add_link(href);
            st.color = PAGE_LINK;
        }
        walk(e, st);
    } else if (tag_in(t, BLOCK_TAGS)) {
        int m = !strcmp(t, "p") ? 12 : !strcmp(t, "figure") || !strcmp(t, "fieldset") ? 12 :
                !strcmp(t, "details") || !strcmp(t, "address") ? 8 : !strcmp(t, "summary") || !strcmp(t, "legend") ||
                !strcmp(t, "figcaption") || !strcmp(t, "caption") ? 4 : !strcmp(t, "dl") ? 10 : 0;
        if (!strcmp(t, "summary") || !strcmp(t, "legend"))
            st.bold = true;
        if (!strcmp(t, "address"))
            st.italic = true;
        block_children(e, st, m, m, 0, center);
    } else {
        if (!strcmp(t, "b") || !strcmp(t, "strong"))
            st.bold = true;
        else if (!strcmp(t, "i") || !strcmp(t, "em") || !strcmp(t, "cite") || !strcmp(t, "var") || !strcmp(t, "dfn"))
            st.italic = true;
        else if (!strcmp(t, "code") || !strcmp(t, "tt") || !strcmp(t, "kbd") || !strcmp(t, "samp"))
            st.mono = true;
        else if (!strcmp(t, "u") || !strcmp(t, "ins"))
            st.underline = true;
        else if (!strcmp(t, "s") || !strcmp(t, "strike") || !strcmp(t, "del") || !strcmp(t, "small"))
            st.color = st.link >= 0 ? st.color : PAGE_DIM;
        else if (!strcmp(t, "font")) {
            const char *c = html_attr(e, "color");
            uint32_t col;
            if (c && st.link < 0 && parse_color(c, &col))
                st.color = col;
        }
        walk(e, st);
    }
}

static void layout(int width)
{
    for (int i = 0; i < pg.nlinks; i++)
        free(pg.links[i]);
    pg.nlinks = 0;
    pg.nitems = 0;
    pg.alen = 0;
    pg.height = 0;
    pg.width = width;
    memset(&L, 0, sizeof L);
    L.right = width;
    L.y = L.top = 18;
    L.empty = true;
    if (pg.doc) {
        struct style st = { 0, false, false, false, false, false, PAGE_TEXT, -1 };
        walk(pg.doc, st);
    }
    newline();
    if (L.y > pg.height)
        pg.height = L.y;
    pg.height += 24;
}

/* ---- page loading ---- */

/* a tile shown on the New Tab page (drawn natively; see draw_home()) */
struct home_tile {
    const char *name, *url;
    uint32_t color;
};

static const struct home_tile HOME_TILES[8] = {
    { "Wikipedia",   "https://en.m.wikipedia.org/",                        0x2E9E8F },
    { "Hacker News", "https://news.ycombinator.com/",                      0xFF6600 },
    { "NPR Text",    "https://text.npr.org/",                              0x2B5FA8 },
    { "CNN Lite",    "https://lite.cnn.com/",                              0xCC0000 },
    { "68k News",    "http://68k.news/",                                   0x8A6D4E },
    { "FrogFind",    "http://frogfind.com/",                               0x3FA34D },
    { "DuckDuckGo",  "https://lite.duckduckgo.com/lite/",                  0xDE5833 },
    { "CERN 1991",   "http://info.cern.ch/hypertext/WWW/TheProject.html",  0x6B5CC7 },
};

static void set_title(void)
{
    if (T != &tabs[active_tab])          /* a background tab: don't touch the window title */
        return;
    char t[200];
    snprintf(t, sizeof t, "%s%sMonis Browser", pg.title, pg.title[0] ? " - " : "");
    win_set_title(&w, t);
}

/* installs body (malloc'd, NUL-terminated) as the current page */
static void show(const char *url, char *body, size_t len, const char *type, int status)
{
    page_free();
    copy(pg.url, url, sizeof pg.url);
    copy(pg.base, url, sizeof pg.base);
    bool html = !type || !type[0] || strstr(type, "html") || strstr(type, "HTML");
    if (html) {
        pg.src = body;
        pg.doc = html_parse(body ? body : "", body ? len : 0);
    } else if (!strncmp(type, "text/", 5) || strstr(type, "json") || strstr(type, "xml") || strstr(type, "javascript")) {
        size_t cap = len * 6 + 32;             /* worst case: every byte escaped */
        char *doc = malloc(cap);
        if (doc) {
            strcpy(doc, "<pre>");
            escape(doc, cap, body ? body : "");
            strcat(doc, "</pre>");
            pg.doc = html_parse(doc, strlen(doc));
            pg.src = doc;
        }
        free(body);
    } else {
        char *doc = malloc(1024);
        if (doc) {
            snprintf(doc, 1024, "<h2>Monis can't show this kind of file yet</h2><p>Type: %s<br>Size: %lu bytes</p>",
                     type, (unsigned long)len);
            pg.doc = html_parse(doc, strlen(doc));
            pg.src = doc;
        }
        free(body);
    }
    if (pg.doc) {
        html_title(pg.doc, pg.title, sizeof pg.title);
        const struct html_node *n = pg.doc;
        while (n) {                            /* <base href> */
            if (n->type == HN_ELEMENT && !strcmp(n->tag, "base") && html_attr(n, "href")) {
                url_resolve(url, html_attr(n, "href"), pg.base, sizeof pg.base);
                break;
            }
            if (n->first) {
                n = n->first;
            } else {
                while (n && !n->next)
                    n = n->parent;
                if (n)
                    n = n->next;
            }
        }
    }
    (void)status;
    scroll = 0;
    hover_link = focus_field = -1;
    pg.width = -1;                             /* lay out at the next frame */
    if (ui.focus != ID_ADDRESS)
        copy(address, strncmp(url, "about:home", 10) ? url : "", sizeof address);
    set_title();
}

static void show_html(const char *url, const char *html)
{
    char *copyh = sdup(html);
    show(url, copyh, copyh ? strlen(copyh) : 0, "text/html", 200);
}

static void show_error(const char *url, int err)
{
    char html[URL_MAX * 3 + 1024] = "<html><head><title>Can't open this page</title></head><body><h1>Can't open this page</h1><p><b>";
    escape(html, sizeof html, url);
    strcat(html, "</b></p><p>");
    escape(html, sizeof html, http_strerror(err));
    strcat(html, ".</p><p><a href=\"");
    escape(html, sizeof html, url);
    strcat(html, "\">Try again</a> &nbsp; &middot; &nbsp; <a href=\"about:home\">Start page</a></p>");
    if (err == TLS_E_VERSION || err == TLS_E_UNSUPPORTED || (err <= TLS_E_ALERT && err > TLS_E_ALERT - 256))
        strcat(html, "<p>This site needs a TLS version or cipher Monis does not support yet. Many sites also work over plain http://.</p>");
    strcat(html, "</body></html>");
    show_html(url, html);
    copy(pg.info, "Error", sizeof pg.info);
}

static void reap(void)
{
    int st;
    for (int i = 0; i < 8; i++)
        if (orphans[i].pid > 0 && waitpid(orphans[i].pid, &st, WNOHANG) == orphans[i].pid) {
            unlink(orphans[i].path);
            orphans[i].pid = 0;
        }
}

static void cancel_load(void)
{
    if (loader < 0)
        return;
    kill(loader, SIGKILL);
    int slot = -1;
    for (int i = 0; i < 8 && slot < 0; i++)
        if (orphans[i].pid <= 0)
            slot = i;
    if (slot >= 0) {
        orphans[slot].pid = loader;
        copy(orphans[slot].path, load_path, sizeof orphans[slot].path);
    } else {                                   /* table full: wait for it now */
        int st;
        waitpid(loader, &st, 0);
        unlink(load_path);
    }
    loader = -1;
}

static void fetch_to(const char *url, const char *path, const char *accept, size_t max)
{
    struct load_hdr h;
    struct http_response r;
    memset(&h, 0, sizeof h);
    h.err = http_get_ex(url, &r, max, accept);
    copy(h.url, url, sizeof h.url);
    if (!h.err) {
        h.status = r.status;
        h.secure = r.secure;
        h.truncated = r.truncated;
        h.len = r.len;
        copy(h.url, r.url, sizeof h.url);
        copy(h.type, r.content_type, sizeof h.type);
        copy(h.security, r.security, sizeof h.security);
    }
    int fd = open(path, O_WRONLY | O_CREAT | O_TRUNC);
    if (fd < 0)
        return;
    write(fd, &h, sizeof h);
    for (size_t off = 0; !h.err && off < r.len;) {
        ssize_t n = write(fd, r.body + off, r.len - off);
        if (n <= 0)
            break;
        off += (size_t)n;
    }
    close(fd);
}

static void load(const char *url)
{
    cancel_load();
    struct url u;
    if (!url_parse(url, &u) && !strcmp(u.scheme, "about")) {
        if (!strcmp(u.path, "home") || !u.path[0]) {
            page_free();                   /* the New Tab page is drawn natively, not from HTML */
            copy(pg.url, HOME_URL, sizeof pg.url);
            copy(pg.base, HOME_URL, sizeof pg.base);
            copy(pg.title, "New Tab", sizeof pg.title);
            copy(pg.info, "New Tab", sizeof pg.info);
            scroll = 0;
            hover_link = focus_field = -1;
            pg.width = -1;
            if (ui.focus != ID_ADDRESS)
                address[0] = 0;
            set_title();
        } else if (!strcmp(u.path, "blank")) {
            show_html("about:blank", "");
        } else {
            show_error(url, HTTP_E_URL);
        }
        return;
    }
    copy(loading_url, url, sizeof loading_url);
    snprintf(load_path, sizeof load_path, "/tmp/.browser-%d-%d", getpid(), ++load_seq);
    int pid = fork();
    if (pid == 0) {
        fetch_to(url, load_path, NULL, MAX_BODY);
        _exit(0);
    }
    if (pid < 0) {
        show_error(url, -ENOMEM);
        return;
    }
    loader = pid;
    load_t0 = uptime_ms();
}

static struct rect page_view(void);

/* ---- images ---- */

static int images_pending(void)
{
    int n = 0;
    for (int i = 0; i < pg.nimgs; i++)
        n += pg.imgs[i].state == IMG_NEW || pg.imgs[i].state == IMG_LOADING;
    return n;
}

/* data:image/...;base64,.... */
static bool data_url(const char *s, uint8_t **out, size_t *len)
{
    const char *comma = strchr(s, ',');
    bool b64 = false;
    if (!comma)
        return false;
    for (const char *p = s; p + 7 <= comma; p++)
        if (!strncmp(p, ";base64", 7))
            b64 = true;
    if (!b64)
        return false;
    uint8_t *o = malloc(strlen(comma + 1) * 3 / 4 + 4);
    if (!o)
        return false;
    uint32_t acc = 0;
    int bits = 0;
    size_t k = 0;
    for (const char *p = comma + 1; *p && *p != '='; p++) {
        int c = *p, v = c >= 'A' && c <= 'Z' ? c - 'A' : c >= 'a' && c <= 'z' ? c - 'a' + 26 :
                        c >= '0' && c <= '9' ? c - '0' + 52 : c == '+' || c == '-' ? 62 : c == '/' || c == '_' ? 63 : -1;
        if (v < 0)
            continue;
        acc = (acc << 6 | (uint32_t)v) & 0xFFFFFF;
        bits += 6;
        if (bits >= 8) {
            bits -= 8;
            o[k++] = (uint8_t)(acc >> bits);
        }
    }
    *out = o;
    *len = k;
    return true;
}

static void fetch_to(const char *url, const char *path, const char *accept, size_t max);

/* starts fetching queued images, two at a time, once the page itself is in */
static void pump_images(void)
{
    if (loader >= 0)
        return;
    int busy = 0;
    for (int i = 0; i < pg.nimgs; i++)
        busy += pg.imgs[i].state == IMG_LOADING;
    for (int i = 0; i < pg.nimgs && busy < 2; i++) {
        struct img *im = &pg.imgs[i];
        if (im->state != IMG_NEW)
            continue;
        if (!strncmp(im->url, "data:", 5)) {
            uint8_t *bytes = NULL;
            size_t n = 0;
            bool good = data_url(im->url, &bytes, &n) && image_decode(bytes, n, &im->orig, IMG_PIXELS) == 0;
            free(bytes);
            im->state = good ? IMG_READY : IMG_FAILED;
            pg.relayout = true;
            continue;
        }
        if (strncmp(im->url, "http", 4)) {
            im->state = IMG_FAILED;
            continue;
        }
        snprintf(im->path, sizeof im->path, "/tmp/.img-%d-%d", getpid(), ++load_seq);
        int pid = fork();
        if (pid == 0) {
            fetch_to(im->url, im->path, IMAGE_ACCEPT, IMG_BYTES);
            _exit(0);
        }
        if (pid < 0) {
            im->state = IMG_FAILED;
            continue;
        }
        im->pid = pid;
        im->state = IMG_LOADING;
        busy++;
    }
}

static void poll_images(void)
{
    for (int i = 0; i < pg.nimgs; i++) {
        struct img *im = &pg.imgs[i];
        int st;
        if (im->state != IMG_LOADING || waitpid(im->pid, &st, WNOHANG) != im->pid)
            continue;
        im->state = IMG_FAILED;
        struct load_hdr h;
        int fd = open(im->path, O_RDONLY);
        if (fd >= 0 && read(fd, &h, sizeof h) == (ssize_t)sizeof h && !h.err && h.status < 400 && h.len) {
            uint8_t *data = malloc(h.len);
            size_t got = 0;
            while (data && got < h.len) {
                ssize_t n = read(fd, data + got, h.len - got);
                if (n <= 0)
                    break;
                got += (size_t)n;
            }
            if (data && got == h.len && image_decode(data, got, &im->orig, IMG_PIXELS) == 0)
                im->state = IMG_READY;
            free(data);
        }
        if (fd >= 0)
            close(fd);
        unlink(im->path);
        pg.relayout = true;
    }
}

static int content_width(void)
{
    int width = w.s.w - 2 * MARGIN - SCROLLBAR;
    return width > CONTENT_W ? CONTENT_W : width < 200 ? 200 : width;
}

/* shows a message in the status bar right away (before slow work) */
static void paint_status(const char *msg)
{
    struct surface *s = &w.s;
    struct rect r = { 0, s->h - STATUS_H, s->w, STATUS_H };
    gfx_fill(s, r.x, r.y, r.w, r.h, 0x1B1D22);
    text_draw_fit(s, 10, r.y + (STATUS_H - font_ui.line_h) / 2, r.w - 20, &font_ui, msg, UI_TEXT);
    win_present_rect(&w, r);
}

static void poll_loader(void)
{
    int st;
    reap();
    if (loader < 0 || waitpid(loader, &st, WNOHANG) != loader)
        return;
    loader = -1;
    struct load_hdr h;
    int fd = open(load_path, O_RDONLY);
    if (fd < 0 || read(fd, &h, sizeof h) != (ssize_t)sizeof h) {
        if (fd >= 0)
            close(fd);
        unlink(load_path);
        show_error(loading_url, -EIO);
        return;
    }
    char *body = NULL;
    if (!h.err && h.len) {
        body = malloc(h.len + 1);
        size_t got = 0;
        while (body && got < h.len) {
            ssize_t n = read(fd, body + got, h.len - got);
            if (n <= 0)
                break;
            got += (size_t)n;
        }
        if (body)
            body[got] = 0;
        h.len = got;
    }
    close(fd);
    unlink(load_path);
    if (h.err) {
        show_error(h.url[0] ? h.url : loading_url, h.err);
        return;
    }
    char msg[64];
    snprintf(msg, sizeof msg, "Rendering page (%lu KB) ...", (unsigned long)(h.len / 1024));
    if (T == &tabs[active_tab])
        paint_status(msg);
    int64_t t0 = uptime_ms();
    show(h.url, body, h.len, h.type, h.status);
    layout(content_width());
    int64_t t_parse = uptime_ms() - t0;
    if (hist_pos >= 0)
        copy(history[hist_pos], h.url, URL_MAX);
    char size[32];
    if (h.len >= 1024 * 1024)
        snprintf(size, sizeof size, "%lu.%lu MB", (unsigned long)(h.len >> 20), (unsigned long)((h.len & 0xFFFFF) * 10 >> 20));
    else
        snprintf(size, sizeof size, "%lu KB", (unsigned long)((h.len + 1023) / 1024));
    char state[24];
    if (h.status >= 400)
        snprintf(state, sizeof state, "Error %d", h.status);
    else
        snprintf(state, sizeof state, "Done");
    if (h.secure)
        snprintf(pg.info, sizeof pg.info, "%s  |  %s, certificate not verified  |  %s%s  |  shown in %ld ms", state,
                 h.security, size, h.truncated ? " (cut short)" : "", (long)t_parse);
    else
        snprintf(pg.info, sizeof pg.info, "%s  |  not encrypted (http)  |  %s%s  |  shown in %ld ms", state, size,
                 h.truncated ? " (cut short)" : "", (long)t_parse);
}

/* typed text: a URL, a host name, or else a web search */
static void navigate(const char *text, bool push)
{
    char url[URL_MAX];
    while (*text == ' ')
        text++;
    bool search = !*text || strchr(text, ' ') || (!strchr(text, '.') && !strchr(text, ':') && strcmp(text, "localhost"));
    if (search && *text) {
        copy(url, SEARCH_URL, sizeof url);
        urlencode(url, sizeof url, text);
    } else {
        struct url u;
        if (!*text)
            copy(url, HOME_URL, sizeof url);
        else if (url_parse(text, &u) == 0)
            url_format(&u, url, sizeof url);
        else
            copy(url, text, sizeof url);
    }
    if (push) {
        if (hist_pos + 1 >= HISTORY) {
            memmove(history[0], history[1], (size_t)(HISTORY - 1) * URL_MAX);
            hist_pos--;
        }
        hist_pos++;
        hist_n = hist_pos + 1;
        copy(history[hist_pos], url, URL_MAX);
    }
    if (ui.focus == ID_ADDRESS)
        ui.focus = 0;
    copy(address, strcmp(url, HOME_URL) ? url : "", sizeof address);
    load(url);
}

static void go_history(int delta)
{
    int p = hist_pos + delta;
    if (p < 0 || p >= hist_n)
        return;
    hist_pos = p;
    navigate(history[p], false);
}

/* ---- tabs ---- */

/* opens `url` in a brand-new tab and gives it keyboard focus */
static void tab_new(const char *url)
{
    if (ntabs >= MAX_TABS)
        return;
    int idx = ntabs++;
    tab_init(&tabs[idx]);
    active_tab = idx;
    T = &tabs[idx];
    navigate(url, true);
    ui.focus = ID_ADDRESS;
    addr_fresh = true;
    focus_field = -1;
}

static void tab_switch(int idx)
{
    if (idx < 0 || idx >= ntabs || idx == active_tab)
        return;
    active_tab = idx;
    T = &tabs[idx];
    set_title();
}

/* closes tab `idx`, killing its loaders; the last tab closing opens a fresh
 * New Tab rather than quitting the browser */
static void tab_close(int idx)
{
    if (idx < 0 || idx >= ntabs)
        return;
    struct tab *was = T;
    T = &tabs[idx];
    cancel_load();
    page_free();
    T = was;
    for (int i = idx; i < ntabs - 1; i++)
        tabs[i] = tabs[i + 1];
    ntabs--;
    if (ntabs == 0) {
        tab_init(&tabs[0]);
        ntabs = 1;
        active_tab = 0;
        T = &tabs[0];
        navigate(HOME_URL, true);
        return;
    }
    if (active_tab > idx)
        active_tab--;
    if (active_tab >= ntabs)
        active_tab = ntabs - 1;
    T = &tabs[active_tab];
    set_title();
}

static void submit(const struct html_node *form, int clicked)
{
    if (!form)
        return;
    const char *action = html_attr(form, "action");
    char url[URL_MAX];
    url_resolve(pg.base, action && *action ? action : pg.url, url, sizeof url);
    char *q = strchr(url, '?');
    if (q)
        *q = 0;
    if (strlen(url) + 2 >= sizeof url)
        return;
    strcat(url, "?");
    bool first = true;
    const struct html_node *n = form->first;
    while (n && n != form) {
        if (n->type == HN_ELEMENT && html_attr(n, "name") && !html_attr(n, "disabled")) {
            const char *t = n->tag, *type = html_attr(n, "type");
            int fi = -1;
            for (int i = 0; i < pg.nfields; i++)
                if (pg.fields[i].node == n)
                    fi = i;
            struct field *f = fi >= 0 ? &pg.fields[fi] : NULL;
            const char *value = NULL;
            if (!strcmp(t, "input") || !strcmp(t, "button") || !strcmp(t, "select") || !strcmp(t, "textarea")) {
                const char *v = html_attr(n, "value");
                bool is_button = !strcmp(t, "button") || (type && (eq_ci(type, "submit") || eq_ci(type, "button") ||
                                                                   eq_ci(type, "image") || eq_ci(type, "reset")));
                if (is_button)
                    value = fi == clicked ? (v ? v : "") : NULL;
                else if (type && (eq_ci(type, "checkbox") || eq_ci(type, "radio")))
                    value = (f ? f->checked : html_attr(n, "checked") != NULL) ? (v ? v : "on") : NULL;
                else if (!strcmp(t, "select")) {
                    const struct html_node *o = option_at(n, f ? f->sel : 0, NULL);
                    static char otext[256];
                    otext[0] = 0;
                    if (o && html_attr(o, "value"))
                        value = html_attr(o, "value");
                    else if (o) {
                        text_content(o, otext, sizeof otext);
                        value = otext;
                    }
                } else if (f)
                    value = f->value;
                else
                    value = v ? v : "";
            }
            if (value) {
                if (!first)
                    strcat(url, "&");
                urlencode(url, sizeof url, html_attr(n, "name"));
                strcat(url, "=");
                urlencode(url, sizeof url, value);
                first = false;
            }
        }
        if (n->first && !(n->type == HN_ELEMENT && !strcmp(n->tag, "select"))) {
            n = n->first;
        } else {
            while (n && n != form && !n->next)
                n = n->parent;
            if (n && n != form)
                n = n->next;
        }
    }
    size_t ul = strlen(url);
    if (first && ul && url[ul - 1] == '?')
        url[ul - 1] = 0;
    navigate(url, true);
}

/* ---- drawing ---- */

static struct rect page_view(void)
{
    return (struct rect){ 0, TABSTRIP_H + TOOLBAR_H, w.s.w, w.s.h - TABSTRIP_H - TOOLBAR_H - STATUS_H };
}

static int page_left(struct rect view)
{
    int left = (view.w - SCROLLBAR - pg.width) / 2;
    return view.x + (left > MARGIN ? left : MARGIN);
}

static int max_scroll(struct rect view)
{
    int m = pg.height - view.h;
    return m > 0 ? m : 0;
}

static void scroll_to(int y, struct rect view)
{
    int m = max_scroll(view);
    scroll = y < 0 ? 0 : y > m ? m : y;
}

static void draw_field(struct surface *s, const struct item *it, int x, int y)
{
    const struct field *f = &pg.fields[it->field];
    const struct font *fn = it->font;
    bool focused = it->field == focus_field;
    switch (f->type) {
    case F_TEXT: {
        gfx_rrect(s, x, y, it->w, it->h, 4, 0xFFFFFF, 255);
        gfx_rrect_outline(s, x, y, it->w, it->h, 4, focused ? PAGE_LINK : 0x9AA1AC, 255);
        struct surface c = *s;
        c.clip = rect_intersect(s->clip, (struct rect){ x + 2, y + 2, it->w - 4, it->h - 4 });
        const char *ph = html_attr(f->node, "placeholder");
        int ty = y + (it->h - fn->line_h) / 2;
        bool password = html_attr(f->node, "type") && eq_ci(html_attr(f->node, "type"), "password");
        char stars[256];
        const char *shown = f->value;
        if (password) {
            size_t n = strlen(f->value);
            memset(stars, '*', n);
            stars[n] = 0;
            shown = stars;
        }
        int tw = text_width_utf8(fn, shown, -1);
        int tx = x + 8;
        if (tw > it->w - 20)
            tx = x + it->w - 12 - tw;
        if (shown[0])
            text_draw_utf8(&c, tx, ty, fn, shown, -1, PAGE_TEXT);
        else if (ph && !focused)
            text_draw_utf8(&c, x + 8, ty, fn, ph, -1, 0x9AA1AC);
        if (focused)
            gfx_fill(&c, tx + tw + 1, ty + 2, 1, fn->line_h - 3, PAGE_TEXT);
        break;
    }
    case F_BUTTON:
    case F_SELECT:
        gfx_rrect(s, x, y, it->w, it->h, 5, 0xEEF0F3, 255);
        gfx_rrect_outline(s, x, y, it->w, it->h, 5, 0xA8AFBA, 255);
        if (f->type == F_BUTTON) {
            int tw = text_width_utf8(fn, f->value, -1);
            text_draw_utf8(s, x + (it->w - tw) / 2, y + (it->h - fn->line_h) / 2, fn, f->value, -1, PAGE_TEXT);
        } else {
            text_draw_utf8(s, x + 10, y + (it->h - fn->line_h) / 2, fn, f->value, -1, PAGE_TEXT);
            int ax = x + it->w - 18, ay = y + it->h / 2 - 2;
            gfx_line_aa(s, ax, ay, ax + 4, ay + 4, PAGE_TEXT, 255);
            gfx_line_aa(s, ax + 4, ay + 4, ax + 8, ay, PAGE_TEXT, 255);
        }
        break;
    case F_CHECK:
        gfx_rrect(s, x, y, 16, 16, 3, f->checked ? PAGE_LINK : 0xFFFFFF, 255);
        gfx_rrect_outline(s, x, y, 16, 16, 3, f->checked ? PAGE_LINK : 0x9AA1AC, 255);
        if (f->checked) {
            gfx_line_aa(s, x + 4, y + 8, x + 7, y + 11, 0xFFFFFF, 255);
            gfx_line_aa(s, x + 7, y + 11, x + 12, y + 5, 0xFFFFFF, 255);
        }
        break;
    case F_RADIO:
        gfx_circle_aa(s, x + 8, y + 8, 8, f->checked ? PAGE_LINK : 0x9AA1AC, 255);
        gfx_circle_aa(s, x + 8, y + 8, 7, 0xFFFFFF, 255);
        if (f->checked)
            gfx_circle_aa(s, x + 8, y + 8, 4, PAGE_LINK, 255);
        break;
    }
}

static void render_page(struct rect view)
{
    struct surface c = w.s;
    c.clip = rect_intersect(w.s.clip, view);
    gfx_fill(&c, view.x, view.y, view.w, view.h, PAGE_BG);
    int ox = page_left(view), oy = view.y - scroll;
    for (int i = 0; i < pg.nitems; i++) {
        const struct item *it = &pg.items[i];
        int x = ox + it->x, y = oy + it->y;
        if (y > view.y + view.h || y + it->h < view.y)
            continue;
        switch (it->kind) {
        case IT_RECT:
            gfx_fill(&c, x, y, it->w, it->h, it->color);
            break;
        case IT_BULLET:
            gfx_circle_aa(&c, x + 3, y + 3, 3, it->color, 255);
            if (it->underline)
                gfx_circle_aa(&c, x + 3, y + 3, 2, PAGE_BG, 255);
            break;
        case IT_TEXT:
            text_draw_utf8(&c, x, y, it->font, pg.arena + it->text, it->len, it->color);
            if (it->underline || (it->link >= 0 && it->link == hover_link))
                gfx_fill(&c, x, y + it->font->ascent + 2, it->w, 1, it->color);
            break;
        case IT_FIELD:
            draw_field(&c, it, x, y);
            break;
        case IT_IMAGE: {
            struct img *im = it->img >= 0 ? &pg.imgs[it->img] : NULL;
            if (im && im->state == IMG_READY) {
                if (im->shown.w != it->w || im->shown.h != it->h) {
                    bitmap_free(&im->shown);
                    if (bitmap_scale(&im->orig, &im->shown, it->w, it->h))
                        memset(&im->shown, 0, sizeof im->shown);
                }
                if (im->shown.px) {
                    struct image gi = { im->shown.w, im->shown.h, 0, 0, im->shown.px };
                    gfx_image(&c, x, y, &gi, 255);
                }
            } else {
                gfx_fill(&c, x, y, it->w, it->h, 0xF0F1F3);
            }
            if (it->link >= 0 && it->link == hover_link)
                gfx_rrect_outline(&c, x - 1, y - 1, it->w + 2, it->h + 2, 3, PAGE_LINK, 255);
            break;
        }
        }
    }
    int m = max_scroll(view);
    if (m > 0) {                               /* scroll bar */
        int th = view.h * view.h / pg.height;
        th = th < 30 ? 30 : th;
        int ty = view.y + (int)((int64_t)scroll * (view.h - th) / m);
        gfx_rrect(&c, view.x + view.w - SCROLLBAR + 3, ty + 2, SCROLLBAR - 6, th - 4, 3, 0x000000,
                  sb_drag ? 120 : 70);
    }
}

static int hit(int px, int py)
{
    for (int i = pg.nitems - 1; i >= 0; i--) {
        const struct item *it = &pg.items[i];
        if ((it->kind == IT_TEXT || it->kind == IT_FIELD || it->kind == IT_IMAGE) && px >= it->x && px < it->x + it->w &&
            py >= it->y - 1 && py < it->y + it->h + 1)
            return i;
    }
    return -1;
}

static void click_field(int idx)
{
    struct field *f = &pg.fields[idx];
    switch (f->type) {
    case F_TEXT:
        focus_field = idx;
        ui.focus = ID_FIELD + idx;
        break;
    case F_BUTTON:
        submit(f->form, idx);
        break;
    case F_CHECK:
        f->checked = !f->checked;
        break;
    case F_RADIO: {
        const char *name = html_attr(f->node, "name");
        for (int i = 0; i < pg.nfields; i++) {
            struct field *o = &pg.fields[i];
            if (o->type == F_RADIO && o->form == f->form && name && html_attr(o->node, "name") &&
                !strcmp(name, html_attr(o->node, "name")))
                o->checked = false;
        }
        f->checked = true;
        break;
    }
    case F_SELECT: {
        int n;
        option_at(f->node, 0, &n);
        if (n) {
            f->sel = (f->sel + 1) % n;
            field_label(f);
            pg.width = -1;                     /* its width may change */
        }
        break;
    }
    }
}

static void field_key(int k)
{
    struct field *f = &pg.fields[focus_field];
    size_t n = strlen(f->value);
    if (k == '\n' || k == '\r') {
        submit(f->form, -1);
    } else if (k == '\b' || k == 127) {
        while (n && (f->value[n - 1] & 0xC0) == 0x80)
            n--;
        if (n)
            n--;
        f->value[n] = 0;
    } else if (k == 27) {
        focus_field = -1;
        ui.focus = 0;
    } else if (k >= 32 && k < 127 && n + 1 < sizeof f->value) {
        f->value[n] = (char)k;
        f->value[n + 1] = 0;
    }
}

static void page_input(struct rect view)
{
    int ox = page_left(view), oy = view.y - scroll;
    bool inside = rect_contains(view, ui.mx, ui.my);
    struct rect sb = { view.x + view.w - SCROLLBAR, view.y, SCROLLBAR, view.h };
    int m = max_scroll(view);

    if (ui.pressed && m > 0 && rect_contains(sb, ui.mx, ui.my))
        sb_drag = true;
    if (!ui.down)
        sb_drag = false;
    if (sb_drag) {
        int th = view.h * view.h / pg.height;
        th = th < 30 ? 30 : th;
        scroll_to((int)((int64_t)(ui.my - view.y - th / 2) * m / (view.h - th > 1 ? view.h - th : 1)), view);
    }
    if (ui.wheel && inside)
        scroll_to(scroll - ui.wheel * 60, view);

    int hi = inside && !sb_drag ? hit(ui.mx - ox, ui.my - oy) : -1;
    hover_link = hi >= 0 ? pg.items[hi].link : -1;
    if (ui.pressed && inside && !sb_drag && !rect_contains(sb, ui.mx, ui.my)) {
        if (hi >= 0 && pg.items[hi].field >= 0) {
            click_field(pg.items[hi].field);
        } else {
            focus_field = -1;
            if (ui.focus >= ID_FIELD)
                ui.focus = 0;
            if (hi >= 0 && pg.items[hi].link >= 0 && pg.links[pg.items[hi].link][0] != '#')
                navigate(pg.links[pg.items[hi].link], true);
        }
    }
    if (!ui.key)
        return;
    if (focus_field >= 0 && ui.focus == ID_FIELD + focus_field) {
        field_key(ui.key);
        return;
    }
    if (ui.focus == ID_ADDRESS)
        return;
    int page = view.h - 40;
    switch (ui.key) {
    case WK_DOWN: scroll_to(scroll + 48, view); break;
    case WK_UP: scroll_to(scroll - 48, view); break;
    case WK_PGDN: case ' ': scroll_to(scroll + page, view); break;
    case WK_PGUP: scroll_to(scroll - page, view); break;
    case WK_HOME: scroll_to(0, view); break;
    case WK_END: scroll_to(m, view); break;
    case '\b': case 127: go_history(-1); break;
    }
}

static bool icon_button(int id, struct rect r, bool enabled)
{
    if (!enabled)
        return false;
    return ui_tool_button(&ui, id, r, NULL, NULL);
}

static void draw_toolbar(void)
{
    struct surface *s = &w.s;
    int W = s->w;
    gfx_fill(s, 0, TABSTRIP_H, W, TOOLBAR_H, BAR_BG);
    gfx_fill(s, 0, TABSTRIP_H + TOOLBAR_H - 1, W, 1, 0x15171B);
    int y = TABSTRIP_H + 7, cx, cy = y + 16;

    struct rect rb = { 8, y, 32, 32 };
    bool can_back = hist_pos > 0, can_fwd = hist_pos + 1 < hist_n;
    if (icon_button(ID_BACK, rb, can_back))
        go_history(-1);
    cx = rb.x + 16;
    uint32_t c = can_back ? UI_TEXT : 0x5A606B;
    gfx_line_aa(s, cx - 6, cy, cx + 6, cy, c, 255);
    gfx_line_aa(s, cx - 6, cy, cx - 1, cy - 5, c, 255);
    gfx_line_aa(s, cx - 6, cy, cx - 1, cy + 5, c, 255);

    rb.x += 36;
    if (icon_button(ID_FORWARD, rb, can_fwd))
        go_history(1);
    cx = rb.x + 16;
    c = can_fwd ? UI_TEXT : 0x5A606B;
    gfx_line_aa(s, cx - 6, cy, cx + 6, cy, c, 255);
    gfx_line_aa(s, cx + 6, cy, cx + 1, cy - 5, c, 255);
    gfx_line_aa(s, cx + 6, cy, cx + 1, cy + 5, c, 255);

    rb.x += 36;
    if (icon_button(ID_RELOAD, rb, true)) {
        if (loader >= 0) {
            cancel_load();
            copy(pg.info, "Stopped", sizeof pg.info);
        } else if (hist_pos >= 0) {
            navigate(history[hist_pos], false);
        }
    }
    cx = rb.x + 16;
    if (loader >= 0) {                         /* stop */
        gfx_line_aa(s, cx - 5, cy - 5, cx + 5, cy + 5, UI_TEXT, 255);
        gfx_line_aa(s, cx - 5, cy + 5, cx + 5, cy - 5, UI_TEXT, 255);
    } else {                                   /* reload: open ring + arrow head */
        gfx_circle_aa(s, cx, cy, 7, UI_TEXT, 255);
        gfx_circle_aa(s, cx, cy, 5, BAR_BG, 255);
        gfx_fill(s, cx + 1, cy - 8, 8, 7, BAR_BG);
        gfx_line_aa(s, cx + 1, cy - 6, cx + 5, cy - 9, UI_TEXT, 255);
        gfx_line_aa(s, cx + 1, cy - 6, cx + 5, cy - 3, UI_TEXT, 255);
    }

    rb.x += 36;
    if (icon_button(ID_HOME, rb, true))
        navigate(HOME_URL, true);
    cx = rb.x + 16;
    gfx_line_aa(s, cx - 7, cy, cx, cy - 7, UI_TEXT, 255);
    gfx_line_aa(s, cx, cy - 7, cx + 7, cy, UI_TEXT, 255);
    gfx_frame(s, cx - 5, cy - 1, 11, 8, UI_TEXT);

    /* security indicator + address bar */
    int ax = rb.x + 44;
    bool https = !strncmp(pg.url, "https://", 8);
    bool about = !strncmp(pg.url, "about:", 6);
    if (https) {
        gfx_rrect(s, ax, cy - 2, 12, 9, 2, 0x3FB950, 255);
        gfx_circle_aa(s, ax + 6, cy - 3, 4, 0x3FB950, 255);
        gfx_circle_aa(s, ax + 6, cy - 3, 2, BAR_BG, 255);
        gfx_fill(s, ax + 4, cy - 3, 5, 1, BAR_BG);
    } else if (!about && pg.url[0]) {
        gfx_circle_aa(s, ax + 6, cy, 7, 0x98A1B0, 255);
        gfx_circle_aa(s, ax + 6, cy, 6, BAR_BG, 255);
        gfx_fill(s, ax + 5, cy - 1, 2, 5, 0x98A1B0);
        gfx_fill(s, ax + 5, cy - 4, 2, 2, 0x98A1B0);
    }
    struct rect ra = { ax + 20, y, W - ax - 28, 32 };
    int was = ui.focus;
    if (addr_fresh && ui.focus == ID_ADDRESS && ui.key) {
        int k = ui.key;
        if (k >= 32 && k < 256 && k != 127) {
            address[0] = 0;
        } else if (k == '\b' || k == 127) {
            address[0] = 0;
            ui.key = 0;
        }
        addr_fresh = false;
    }
    bool enter = ui_textbox(&ui, ID_ADDRESS, ra, address, sizeof address, "Search or type a web address");
    if (ui.focus == ID_ADDRESS && was != ID_ADDRESS)
        addr_fresh = true;
    if (ui.focus != ID_ADDRESS)
        addr_fresh = false;
    if (addr_fresh && address[0]) {            /* show it selected */
        int tw = text_width(&font_ui, address);
        gfx_blend(s, ra.x + 8, ra.y + 7, tw + 4 < ra.w - 16 ? tw + 4 : ra.w - 16, ra.h - 14, UI_ACCENT, 110);
    }
    if (enter)
        navigate(address, true);
    if (ui.focus == ID_ADDRESS)
        focus_field = -1;

    if (loader >= 0) {                         /* indeterminate progress bar */
        int64_t t = uptime_ms() - load_t0;
        int seg = W / 4, pos = (int)(t / 3 % (W + seg)) - seg;
        gfx_fill(s, pos < 0 ? 0 : pos, TABSTRIP_H + TOOLBAR_H - 3, pos < 0 ? seg + pos : seg, 3, UI_ACCENT);
    }
}

/* draws str truncated to fit maxw, appending "..." if it had to be cut;
 * UTF-8 aware (tab and page titles may contain any script) */
static void text_draw_fit_utf8(struct surface *s, int x, int y, int maxw, const struct font *f, const char *str,
                                uint32_t c)
{
    int n = (int)strlen(str);
    if (text_width_utf8(f, str, n) <= maxw) {
        text_draw_utf8(s, x, y, f, str, n, c);
        return;
    }
    int budget = maxw - text_width_utf8(f, "...", 3);
    int len = 0, ww = 0;
    while (len < n) {
        uint32_t cp;
        int b = utf8_next(str + len, n - len, &cp);
        int cw = text_width_utf8(f, str + len, b);
        if (ww + cw > budget)
            break;
        ww += cw;
        len += b;
    }
    char buf[192];
    int cap = len < (int)sizeof buf - 4 ? len : (int)sizeof buf - 4;
    memcpy(buf, str, (size_t)cap);
    buf[cap] = 0;
    strcat(buf, "...");
    text_draw_utf8(s, x, y, f, buf, -1, c);
}

/* ---- tab strip ---- */

static void draw_tabstrip(void)
{
    struct surface *s = &w.s;
    int W = s->w;
    gfx_fill(s, 0, 0, W, TABSTRIP_H, 0x15171B);
    int avail = W - TAB_PLUSW;
    int tw = ntabs ? avail / ntabs : avail;
    tw = tw > TAB_MAXW ? TAB_MAXW : tw < TAB_MINW ? TAB_MINW : tw;
    int x = 0, clicked_close = -1, clicked_tab = -1;
    for (int i = 0; i < ntabs; i++) {
        struct rect tr = { x, 4, tw - 2, TABSTRIP_H - 4 };
        bool active = i == active_tab;
        bool hov = ui_hover(&ui, tr);
        uint32_t bg = active ? BAR_BG : hov ? 0x2A2D34 : 0x1B1D22;
        gfx_rrect_ex(s, tr.x, tr.y, tr.w, tr.h, 8, bg, bg, 255, CORNER_TL | CORNER_TR);
        struct tab *ti = &tabs[i];
        int ix = tr.x + 10;
        if (ti->t_loader >= 0) {               /* pulsing dot while loading */
            int phase = (int)((uptime_ms() / 120) % 6);
            int a = 90 + phase * 25;
            gfx_circle_aa(s, ix + 6, tr.y + tr.h / 2, 4, UI_ACCENT, a > 255 ? 255 : a);
        } else {
            gfx_image(s, ix, tr.y + (tr.h - 16) / 2, &icons[ICON_BROWSER][ICON_16], active ? 255 : 170);
        }
        bool show_close = active || hov;
        int text_x = ix + 22;
        int text_w = tr.w - (text_x - tr.x) - (show_close ? 22 : 6);
        if (text_w < 8)
            text_w = 8;
        const char *title = ti->t_pg.title[0] ? ti->t_pg.title : "New Tab";
        text_draw_fit_utf8(s, text_x, tr.y + (tr.h - font_ui.line_h) / 2, text_w, &font_ui, title,
                            active ? UI_TEXT : UI_DIM);
        if (show_close) {
            struct rect cr = { tr.x + tr.w - 22, tr.y + (tr.h - 16) / 2, 16, 16 };
            bool chov = ui_hover(&ui, cr);
            if (chov)
                gfx_rrect(s, cr.x, cr.y, cr.w, cr.h, 4, 0xFFFFFF, 30);
            gfx_line_aa(s, cr.x + 4, cr.y + 4, cr.x + 12, cr.y + 12, UI_DIM, 255);
            gfx_line_aa(s, cr.x + 12, cr.y + 4, cr.x + 4, cr.y + 12, UI_DIM, 255);
            if (ui.pressed && chov)
                clicked_close = i;
        }
        if (ui.pressed && hov && clicked_close != i)
            clicked_tab = i;
        x += tw;
    }
    struct rect pr = { x + 4, 6, 26, 26 };
    bool phov = ui_hover(&ui, pr);
    if (phov)
        gfx_rrect(s, pr.x, pr.y, pr.w, pr.h, 6, 0xFFFFFF, 24);
    gfx_line_aa(s, pr.x + 13, pr.y + 6, pr.x + 13, pr.y + 20, UI_DIM, 255);
    gfx_line_aa(s, pr.x + 6, pr.y + 13, pr.x + 20, pr.y + 13, UI_DIM, 255);
    bool plus_click = ui.pressed && phov;

    if (clicked_close >= 0)
        tab_close(clicked_close);
    else if (clicked_tab >= 0)
        tab_switch(clicked_tab);
    else if (plus_click)
        tab_new(HOME_URL);
}

/* ---- New Tab page (drawn natively) ---- */

#define ID_HOME_SEARCH 3000

/* a small hand-rolled text box styled as a rounded search pill */
static bool home_search_box(struct surface *c, struct rect r)
{
    if (ui.pressed)
        ui.focus = ui_hover(&ui, r) ? ID_HOME_SEARCH : (ui.focus == ID_HOME_SEARCH ? 0 : ui.focus);
    bool focused = ui.focus == ID_HOME_SEARCH;
    bool enter = false;
    if (focused && ui.key) {
        int len = (int)strlen(home_query);
        int k = ui.key;
        if (k == '\b' || k == 127) {
            if (len)
                home_query[len - 1] = 0;
            ui.key = 0;
        } else if (k == '\n' || k == '\r') {
            enter = true;
            ui.key = 0;
        } else if (k >= 32 && k < 256 && k != 127 && len + 1 < (int)sizeof home_query) {
            home_query[len] = (char)k;
            home_query[len + 1] = 0;
            ui.key = 0;
        }
    }
    gfx_rrect(c, r.x, r.y, r.w, r.h, r.h / 2, 0xFFFFFF, 255);
    gfx_rrect_outline(c, r.x, r.y, r.w, r.h, r.h / 2, focused ? PAGE_LINK : 0xE1E4EA, 255);
    int tx = r.x + 46, ty = r.y + (r.h - font_ui.line_h) / 2;
    struct surface clip = *c;
    clip.clip = rect_intersect(c->clip, rect_inset(r, 4));
    if (home_query[0]) {
        text_draw(&clip, tx, ty, &font_ui, home_query, 0x1F2328);
        if (focused) {
            int tw = text_width(&font_ui, home_query);
            gfx_fill(&clip, tx + tw + 1, ty + 1, 1, font_ui.line_h - 1, 0x1F2328);
        }
    } else {
        text_draw(&clip, tx, ty, &font_ui, "Search or type a web address", 0x9AA1AC);
        if (focused)
            gfx_fill(&clip, tx + 1, ty + 1, 1, font_ui.line_h - 1, 0x1F2328);
    }
    return enter;
}

static void draw_home(struct rect view)
{
    struct surface c = w.s;
    c.clip = rect_intersect(w.s.clip, view);
    int grad_h = view.h < 160 ? view.h : 160;
    gfx_vgradient(&c, view.x, view.y, view.w, grad_h, 0xF1F4FA, 0xFFFFFF);
    if (view.h > grad_h)
        gfx_fill(&c, view.x, view.y + grad_h, view.w, view.h - grad_h, 0xFFFFFF);

    int cx = view.x + view.w / 2;
    int ty = view.y + (view.h > 520 ? 70 : 28);
    const struct image *logo = &icons[ICON_LOGO][ICON_48];
    int wmw = text_width(&font_large, "Monis");
    int lx = cx - (logo->w + 14 + wmw) / 2;
    gfx_image(&c, lx, ty, logo, 255);
    text_draw(&c, lx + logo->w + 14, ty + (logo->h - font_large.line_h) / 2, &font_large, "Monis", 0x1F2328);

    int sw = view.w - 80;
    sw = sw > 560 ? 560 : sw < 260 ? 260 : sw;
    int sh = 46;
    struct rect sr = { cx - sw / 2, ty + logo->h + 30, sw, sh };
    gfx_shadow(&c, sr.x, sr.y, sr.w, sr.h, sr.h / 2, 14, 36);
    bool go_search = home_search_box(&c, sr);
    int mx = sr.x + 24, my = sr.y + sr.h / 2;
    gfx_circle_aa(&c, mx, my - 2, 6, 0x8A93A3, 255);
    gfx_circle_aa(&c, mx, my - 2, 4, 0xFFFFFF, 255);
    gfx_line_aa(&c, mx + 4, my + 2, mx + 8, my + 6, 0x8A93A3, 255);

    int cols = view.w >= 520 ? 4 : 2;
    int tw_ = 112, th_ = 100, gap = 16;
    int gw = cols * tw_ + (cols - 1) * gap;
    int gx = cx - gw / 2, gy = sr.y + sr.h + 40;
    int clicked_tile = -1;
    for (int i = 0; i < 8; i++) {
        int col = i % cols, row = i / cols;
        struct rect tr = { gx + col * (tw_ + gap), gy + row * (th_ + gap), tw_, th_ };
        if (tr.y + tr.h > view.y + view.h - 26)
            continue;                          /* window too short: skip overflow rows */
        bool hov = ui_hover(&ui, tr);
        if (hov)
            gfx_rrect(&c, tr.x, tr.y, tr.w, tr.h, 14, 0x1F2328, 10);
        int ccx = tr.x + tr.w / 2, ccy = tr.y + 28;
        gfx_circle_aa(&c, ccx, ccy, 24, HOME_TILES[i].color, 255);
        char first = HOME_TILES[i].name[0];
        if (first >= 'a' && first <= 'z')
            first -= 32;
        char letter[2] = { first, 0 };
        int lw = text_width(&font_h3, letter);
        text_draw(&c, ccx - lw / 2, ccy - font_h3.line_h / 2, &font_h3, letter, 0xFFFFFF);
        text_draw_fit(&c, tr.x + 3, tr.y + 60, tr.w - 6, &font_ui, HOME_TILES[i].name, 0x333A45);
        if (ui.pressed && hov)
            clicked_tile = i;
    }

    const char *foot = "Pages load as clean text + images. No JavaScript.";
    int fw = text_width(&font_ui, foot);
    text_draw(&c, cx - fw / 2, view.y + view.h - 26, &font_ui, foot, 0x9AA1AC);

    if (go_search) {
        char q[sizeof home_query];
        copy(q, home_query, sizeof q);
        home_query[0] = 0;
        navigate(q, true);
    } else if (clicked_tile >= 0) {
        navigate(HOME_TILES[clicked_tile].url, true);
    }
}

static void draw_status(void)
{
    struct surface *s = &w.s;
    int H = s->h, W = s->w;
    gfx_fill(s, 0, H - STATUS_H, W, STATUS_H, 0x1B1D22);
    char text[URL_MAX + 64];
    if (hover_link >= 0 && hover_link < pg.nlinks)
        copy(text, pg.links[hover_link], sizeof text);
    else if (loader >= 0) {
        struct url u;
        int64_t t = (uptime_ms() - load_t0) / 1000;
        snprintf(text, sizeof text, "Loading %s ...  %lds",
                 url_parse(loading_url, &u) ? loading_url : u.host, (long)t);
    } else if (images_pending())
        snprintf(text, sizeof text, "Loading images: %d left ...", images_pending());
    else
        copy(text, pg.info, sizeof text);
    text_draw_fit(s, 10, H - STATUS_H + (STATUS_H - font_ui.line_h) / 2, W - 20, &font_ui, text, UI_DIM);
}

static void frame(void)
{
    if (ui.key == 20) {                        /* Ctrl+T: new tab */
        ui.key = 0;
        tab_new(HOME_URL);
    } else if (ui.key == 23) {                 /* Ctrl+W: close tab */
        ui.key = 0;
        tab_close(active_tab);
    } else if (ui.key == '\t' && (ui.mods & MOD_CTRL)) {   /* Ctrl+Tab: next tab */
        ui.key = 0;
        tab_switch((active_tab + 1) % ntabs);
    }

    struct rect view = page_view();
    int width = content_width();
    if (pg.relayout && uptime_ms() - last_relayout > 300) {
        pg.relayout = false;
        last_relayout = uptime_ms();
        pg.width = -1;
    }
    if (pg.width != width) {
        int keep = scroll;
        layout(width);
        scroll_to(keep, view);
    }
    if (ui.key == 12) {                        /* Ctrl+L */
        ui.focus = ID_ADDRESS;
        focus_field = -1;
        addr_fresh = true;
        ui.key = 0;
    } else if (ui.key == 18) {                 /* Ctrl+R */
        ui.key = 0;
        if (hist_pos >= 0)
            navigate(history[hist_pos], false);
    }
    draw_tabstrip();
    draw_toolbar();
    view = page_view();
    bool home = !strcmp(pg.url, HOME_URL);
    if (home) {
        draw_home(view);
    } else {
        if (pg.width != width)
            layout(width);
        page_input(view);
        if (pg.width != width)
            layout(width);
        render_page(view);
    }
    draw_status();
    ui_end(&ui);
    win_present(&w);
}

int main(int argc, char **argv)
{
    if (win_open(&w, "Monis Browser", 980, 640, ICON_BROWSER, WIN_RESIZABLE) < 0)
        return 1;
    ui.win = &w;
    tab_init(&tabs[0]);
    ntabs = 1;
    active_tab = 0;
    T = &tabs[0];
    navigate(argc > 1 ? argv[1] : HOME_URL, true);
    for (;;) {
        frame();
        struct win_event ev;
        bool busy = false;
        for (int i = 0; i < ntabs; i++) {      /* background tabs keep loading too */
            T = &tabs[i];
            pump_images();
            if (loader >= 0 || images_pending())
                busy = true;
        }
        T = &tabs[active_tab];
        int r = win_wait(&w, &ev, busy ? 40 : 1000);
        if (r < 0 || (r > 0 && ev.type == WEV_CLOSE))
            break;
        if (r > 0)
            ui_feed(&ui, &ev);
        for (int i = 0; i < ntabs; i++) {
            T = &tabs[i];
            poll_loader();
            poll_images();
        }
        T = &tabs[active_tab];
    }
    for (int i = 0; i < ntabs; i++) {
        T = &tabs[i];
        cancel_load();
    }
    reap();
    win_close(&w);
    return 0;
}
