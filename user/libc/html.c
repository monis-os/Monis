/* HTML parser for the Monis graphical browser: no JavaScript, no CSS.
 * Forgiving, iterative, robust against arbitrary byte sequences. */
#include <html.h>
#include <stdlib.h>
#include <string.h>
#include <stddef.h>
#include <stdint.h>
#include <stdbool.h>

/* ---------------------------------------------------------------- ctype ---
 * ctype.h is not in the allowed include list; small local helpers. */
static int to_lower(int c) { return (c >= 'A' && c <= 'Z') ? c + 32 : c; }
static bool is_alpha(int c) { return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z'); }
static bool is_digit(int c) { return c >= '0' && c <= '9'; }
static bool is_alnum(int c) { return is_alpha(c) || is_digit(c); }
static bool is_hex(int c) { return is_digit(c) || (c >= 'a' && c <= 'f') || (c >= 'A' && c <= 'F'); }
static int hexval(int c) { return is_digit(c) ? c - '0' : to_lower(c) - 'a' + 10; }
static bool is_space(int c) { return c == ' ' || c == '\t' || c == '\n' || c == '\r' || c == '\f'; }
static bool is_name_char(int c) { return is_alnum(c) || c == '-' || c == ':' || c == '_'; }

/* -------------------------------------------------------------- parser ---*/
struct parser {
    const char *s;
    size_t len, pos;
    bool oom;
    struct html_node *opens[256];  /* stack of open (non-void) elements */
    int depth;                     /* number of entries used in opens[] */
};

/* --------------------------------------------------------- allocation ---*/
static void *xmalloc(struct parser *p, size_t n) {
    if (p->oom) return NULL;
    void *r = malloc(n ? n : 1);
    if (!r) p->oom = true;
    return r;
}
static void *xrealloc(struct parser *p, void *ptr, size_t n) {
    if (p->oom) return NULL;
    void *r = realloc(ptr, n ? n : 1);
    if (!r) p->oom = true;
    return r;
}

static void zero_node(struct html_node *n) {
    n->type = 0;
    n->tag[0] = 0;
    n->attrs = NULL;
    n->nattrs = 0;
    n->text = NULL;
    n->parent = n->first = n->last = n->next = NULL;
}

static struct html_node *new_node(struct parser *p, int type) {
    struct html_node *n = xmalloc(p, sizeof *n);
    if (!n) return NULL;
    zero_node(n);
    n->type = type;
    return n;
}

static void append_child(struct html_node *parent, struct html_node *child) {
    child->parent = parent;
    child->next = NULL;
    if (parent->last) parent->last->next = child;
    else parent->first = child;
    parent->last = child;
}

static void copy_tag(struct html_node *n, const char *tag) {
    size_t l = strlen(tag);
    if (l > 15) l = 15;
    memcpy(n->tag, tag, l);
    n->tag[l] = 0;
}

static void free_attrs_array(struct html_attr *attrs, int nattrs) {
    for (int i = 0; i < nattrs; i++) {
        free(attrs[i].name);
        free(attrs[i].value);
    }
    free(attrs);
}

/* ------------------------------------------------------- growable buf ---*/
typedef struct { char *data; size_t len, cap; } buf_t;

static int buf_reserve(struct parser *p, buf_t *b, size_t extra) {
    if (b->len + extra + 1 <= b->cap) return 0;
    size_t ncap = b->cap ? b->cap : 16;
    while (ncap < b->len + extra + 1) ncap *= 2;
    char *nd = xrealloc(p, b->data, ncap);
    if (!nd) return -1;
    b->data = nd;
    b->cap = ncap;
    return 0;
}
static int buf_putc(struct parser *p, buf_t *b, char c) {
    if (buf_reserve(p, b, 1)) return -1;
    b->data[b->len++] = c;
    return 0;
}
static int buf_put_utf8(struct parser *p, buf_t *b, uint32_t cp) {
    char tmp[4];
    int n;
    if (cp < 0x80) { tmp[0] = (char)cp; n = 1; }
    else if (cp < 0x800) {
        tmp[0] = (char)(0xC0 | (cp >> 6));
        tmp[1] = (char)(0x80 | (cp & 0x3F));
        n = 2;
    } else if (cp < 0x10000) {
        tmp[0] = (char)(0xE0 | (cp >> 12));
        tmp[1] = (char)(0x80 | ((cp >> 6) & 0x3F));
        tmp[2] = (char)(0x80 | (cp & 0x3F));
        n = 3;
    } else {
        tmp[0] = (char)(0xF0 | (cp >> 18));
        tmp[1] = (char)(0x80 | ((cp >> 12) & 0x3F));
        tmp[2] = (char)(0x80 | ((cp >> 6) & 0x3F));
        tmp[3] = (char)(0x80 | (cp & 0x3F));
        n = 4;
    }
    if (buf_reserve(p, b, (size_t)n)) return -1;
    for (int i = 0; i < n; i++) b->data[b->len++] = tmp[i];
    return 0;
}
/* Finishes the buffer into a NUL-terminated malloc'd string, transferring
 * ownership; resets *b to empty. */
static char *buf_finish(struct parser *p, buf_t *b) {
    if (!b->data) {
        char *d = xmalloc(p, 1);
        if (!d) return NULL;
        d[0] = 0;
        return d;
    }
    b->data[b->len] = 0;
    char *r = b->data;
    b->data = NULL; b->len = 0; b->cap = 0;
    return r;
}
static void buf_free(buf_t *b) {
    free(b->data);
    b->data = NULL; b->len = 0; b->cap = 0;
}

/* ------------------------------------------------------------ encoding ---*/
static bool valid_utf8(const char *s, size_t len) {
    size_t i = 0;
    while (i < len) {
        unsigned char c = (unsigned char)s[i];
        if (c < 0x80) { i++; continue; }
        int need; uint32_t cp, min;
        if ((c & 0xE0) == 0xC0) { need = 1; cp = c & 0x1F; min = 0x80; }
        else if ((c & 0xF0) == 0xE0) { need = 2; cp = c & 0x0F; min = 0x800; }
        else if ((c & 0xF8) == 0xF0) { need = 3; cp = c & 0x07; min = 0x10000; }
        else return false;
        if (i + (size_t)need >= len) return false;
        for (int k = 1; k <= need; k++) {
            unsigned char cc = (unsigned char)s[i + (size_t)k];
            if ((cc & 0xC0) != 0x80) return false;
            cp = (cp << 6) | (uint32_t)(cc & 0x3F);
        }
        if (cp < min || cp > 0x10FFFF || (cp >= 0xD800 && cp <= 0xDFFF)) return false;
        i += (size_t)need + 1;
    }
    return true;
}

static const uint16_t CP1252_HIGH[32] = {
    0x20AC, 0x0081, 0x201A, 0x0192, 0x201E, 0x2026, 0x2020, 0x2021,
    0x02C6, 0x2030, 0x0160, 0x2039, 0x0152, 0x008D, 0x017D, 0x008F,
    0x0090, 0x2018, 0x2019, 0x201C, 0x201D, 0x2022, 0x2013, 0x2014,
    0x02DC, 0x2122, 0x0161, 0x203A, 0x0153, 0x009D, 0x017E, 0x0178
};

static char *convert_cp1252(const char *s, size_t len, size_t *outlen) {
    size_t cap = len * 3 + 1;
    char *out = malloc(cap);
    if (!out) return NULL;
    size_t o = 0;
    for (size_t i = 0; i < len; i++) {
        unsigned char b = (unsigned char)s[i];
        uint32_t cp = (b < 0x80) ? b : (b < 0xA0) ? CP1252_HIGH[b - 0x80] : b;
        if (cp < 0x80) out[o++] = (char)cp;
        else if (cp < 0x800) {
            out[o++] = (char)(0xC0 | (cp >> 6));
            out[o++] = (char)(0x80 | (cp & 0x3F));
        } else {
            out[o++] = (char)(0xE0 | (cp >> 12));
            out[o++] = (char)(0x80 | ((cp >> 6) & 0x3F));
            out[o++] = (char)(0x80 | (cp & 0x3F));
        }
    }
    *outlen = o;
    return out;
}

/* ------------------------------------------------------------- entities --*/
struct entity { const char *name; uint32_t cp; };
static const struct entity ENTITIES[] = {
    {"amp",38},{"lt",60},{"gt",62},{"quot",34},{"apos",39},{"nbsp",160},
    {"copy",169},{"reg",174},{"trade",8482},{"hellip",8230},{"mdash",8212},
    {"ndash",8211},{"lsquo",8216},{"rsquo",8217},{"sbquo",8218},{"ldquo",8220},
    {"rdquo",8221},{"bdquo",8222},{"laquo",171},{"raquo",187},{"lsaquo",8249},
    {"rsaquo",8250},{"bull",8226},{"middot",183},{"euro",8364},{"pound",163},
    {"yen",165},{"cent",162},{"sect",167},{"para",182},{"deg",176},
    {"plusmn",177},{"times",215},{"divide",247},{"frac12",189},{"frac14",188},
    {"frac34",190},{"sup1",185},{"sup2",178},{"sup3",179},{"micro",181},
    {"iexcl",161},{"iquest",191},{"shy",173},{"ordf",170},{"ordm",186},
    {"not",172},{"macr",175},{"acute",180},{"cedil",184},{"uml",168},
    {"larr",8592},{"rarr",8594},{"uarr",8593},{"darr",8595},{"harr",8596},
    {"hearts",9829},{"spades",9824},{"clubs",9827},{"diams",9830},{"check",10003},
    {"Agrave",192},{"Aacute",193},{"Acirc",194},{"Atilde",195},{"Auml",196},
    {"Aring",197},{"AElig",198},{"Ccedil",199},{"Egrave",200},{"Eacute",201},
    {"Ecirc",202},{"Euml",203},{"Igrave",204},{"Iacute",205},{"Icirc",206},
    {"Iuml",207},{"ETH",208},{"Ntilde",209},{"Ograve",210},{"Oacute",211},
    {"Ocirc",212},{"Otilde",213},{"Ouml",214},{"Oslash",216},{"Ugrave",217},
    {"Uacute",218},{"Ucirc",219},{"Uuml",220},{"Yacute",221},{"THORN",222},
    {"szlig",223},
    {"agrave",224},{"aacute",225},{"acirc",226},{"atilde",227},{"auml",228},
    {"aring",229},{"aelig",230},{"ccedil",231},{"egrave",232},{"eacute",233},
    {"ecirc",234},{"euml",235},{"igrave",236},{"iacute",237},{"icirc",238},
    {"iuml",239},{"eth",240},{"ntilde",241},{"ograve",242},{"oacute",243},
    {"ocirc",244},{"otilde",245},{"ouml",246},{"oslash",248},{"ugrave",249},
    {"uacute",250},{"ucirc",251},{"uuml",252},{"yacute",253},{"thorn",254},
    {"yuml",255},
    {"OElig",338},{"oelig",339},{"Scaron",352},{"scaron",353},{"Yuml",376},
    {"fnof",402},{"circ",710},{"tilde",732},{"ensp",8194},{"emsp",8195},
    {"thinsp",8201},{"zwnj",8204},{"zwj",8205},{"lrm",8206},{"rlm",8207},
    {"dagger",8224},{"Dagger",8225},{"permil",8240},{"prime",8242},
    {"Prime",8243},{"oline",8254},{"frasl",8260},
    {NULL,0}
};

static const struct entity *lookup_entity(const char *s, size_t len) {
    for (const struct entity *e = ENTITIES; e->name; e++) {
        if (strlen(e->name) == len && strncmp(e->name, s, len) == 0) return e;
    }
    return NULL;
}
static bool no_semi_ok(const char *name) {
    return strcmp(name, "amp") == 0 || strcmp(name, "lt") == 0 ||
           strcmp(name, "gt") == 0 || strcmp(name, "quot") == 0 ||
           strcmp(name, "nbsp") == 0;
}

/* Decodes one entity at p->pos (which must point at '&'), appending to out
 * and advancing p->pos past what was consumed (or just past '&' if the
 * sequence was not a valid/known entity). */
static void decode_entity(struct parser *p, buf_t *out) {
    size_t start = p->pos;
    size_t pos = p->pos + 1;
    if (pos < p->len && p->s[pos] == '#') {
        pos++;
        bool hex = false;
        if (pos < p->len && (p->s[pos] == 'x' || p->s[pos] == 'X')) { hex = true; pos++; }
        size_t dstart = pos;
        uint32_t cp = 0;
        bool overflow = false;
        while (pos < p->len && (hex ? is_hex((unsigned char)p->s[pos]) : is_digit((unsigned char)p->s[pos]))) {
            int v = hex ? hexval((unsigned char)p->s[pos]) : (p->s[pos] - '0');
            if (cp > 0x10FFFFu) overflow = true;
            else cp = cp * (uint32_t)(hex ? 16 : 10) + (uint32_t)v;
            pos++;
        }
        if (pos == dstart) {
            buf_putc(p, out, '&');
            p->pos = start + 1;
            return;
        }
        if (pos < p->len && p->s[pos] == ';') pos++;
        if (overflow || cp == 0 || cp > 0x10FFFFu || (cp >= 0xD800 && cp <= 0xDFFF)) cp = 0xFFFD;
        buf_put_utf8(p, out, cp);
        p->pos = pos;
        return;
    }
    size_t namestart = pos;
    while (pos < p->len && is_alnum((unsigned char)p->s[pos])) pos++;
    size_t namelen = pos - namestart;
    if (namelen == 0) {
        buf_putc(p, out, '&');
        p->pos = start + 1;
        return;
    }
    bool has_semi = (pos < p->len && p->s[pos] == ';');
    const struct entity *e = lookup_entity(p->s + namestart, namelen);
    if (e) {
        if (has_semi) {
            buf_put_utf8(p, out, e->cp);
            p->pos = pos + 1;
            return;
        }
        if (no_semi_ok(e->name)) {
            buf_put_utf8(p, out, e->cp);
            p->pos = pos;
            return;
        }
    }
    buf_putc(p, out, '&');
    p->pos = start + 1;
}

/* --------------------------------------------------------- tag name sets -*/
static bool in_set(const char *tag, const char *const *set) {
    for (; *set; set++) if (strcmp(tag, *set) == 0) return true;
    return false;
}
static bool is_void(const char *tag) {
    static const char *v[] = {"area","base","br","col","embed","hr","img",
        "input","link","meta","param","source","track","wbr",NULL};
    return in_set(tag, v);
}

static const char *P_CLOSE_SET[] = {
    "address","article","aside","blockquote","center","details","dialog",
    "dir","div","dl","fieldset","figcaption","figure","footer","form",
    "h1","h2","h3","h4","h5","h6","header","hgroup","hr","main","menu",
    "nav","ol","p","pre","section","table","ul","li","dd","dt",NULL
};

static void close_to_target(struct parser *p, const char *const *targets, const char *const *boundaries) {
    for (int i = p->depth - 1; i >= 0; i--) {
        if (in_set(p->opens[i]->tag, targets)) { p->depth = i; return; }
        if (in_set(p->opens[i]->tag, boundaries)) return;
    }
}

static void implicit_close(struct parser *p, const char *tag) {
    static const char *p_targets[] = {"p", NULL};
    static const char *p_bound[] = {"table","td","th","button","li",NULL};
    if (in_set(tag, P_CLOSE_SET)) close_to_target(p, p_targets, p_bound);

    if (strcmp(tag, "li") == 0) {
        static const char *t[] = {"li", NULL};
        static const char *b[] = {"ul", "ol", NULL};
        close_to_target(p, t, b);
    } else if (strcmp(tag, "dt") == 0 || strcmp(tag, "dd") == 0) {
        static const char *t[] = {"dt", "dd", NULL};
        static const char *b[] = {"dl", NULL};
        close_to_target(p, t, b);
    } else if (strcmp(tag, "tr") == 0) {
        static const char *t[] = {"tr", "td", "th", NULL};
        static const char *b[] = {"table", "thead", "tbody", "tfoot", NULL};
        close_to_target(p, t, b);
    } else if (strcmp(tag, "td") == 0 || strcmp(tag, "th") == 0) {
        static const char *t[] = {"td", "th", NULL};
        static const char *b[] = {"tr", NULL};
        close_to_target(p, t, b);
    } else if (strcmp(tag, "thead") == 0 || strcmp(tag, "tbody") == 0 || strcmp(tag, "tfoot") == 0) {
        static const char *t[] = {"thead", "tbody", "tfoot", "tr", "td", "th", NULL};
        static const char *b[] = {"table", NULL};
        close_to_target(p, t, b);
    } else if (strcmp(tag, "option") == 0) {
        if (p->depth > 0 && strcmp(p->opens[p->depth - 1]->tag, "option") == 0) p->depth--;
    } else if (strcmp(tag, "a") == 0) {
        static const char *t[] = {"a", NULL};
        static const char *b[] = {NULL};
        close_to_target(p, t, b);
    } else if (tag[0] == 'h' && tag[1] >= '1' && tag[1] <= '6' && tag[2] == 0) {
        if (p->depth > 0) {
            const char *top = p->opens[p->depth - 1]->tag;
            if (top[0] == 'h' && top[1] >= '1' && top[1] <= '6' && top[2] == 0) p->depth--;
        }
    }
}

static struct html_node *cur_parent(struct parser *p, struct html_node *root) {
    return p->depth > 0 ? p->opens[p->depth - 1] : root;
}

/* ------------------------------------------------------------ text flush -*/
static int flush_text(struct parser *p, struct html_node *parent, buf_t *b) {
    if (b->len == 0) { buf_free(b); return p->oom ? -1 : 0; }
    if (parent->last && parent->last->type == HN_TEXT) {
        size_t oldlen = strlen(parent->last->text);
        char *nt = xrealloc(p, parent->last->text, oldlen + b->len + 1);
        if (!nt) { buf_free(b); return -1; }
        memcpy(nt + oldlen, b->data, b->len);
        nt[oldlen + b->len] = 0;
        parent->last->text = nt;
        buf_free(b);
        return 0;
    }
    char *s = buf_finish(p, b);
    if (!s) return -1;
    struct html_node *tn = new_node(p, HN_TEXT);
    if (!tn) { free(s); return -1; }
    tn->text = s;
    append_child(parent, tn);
    return 0;
}

/* ------------------------------------------------ raw text (script etc) --*/
/* Finds the position of the start of the matching end tag "</name" for the
 * given lower-case name (case-insensitive match), starting the search at
 * pos. Returns p->len if no such end tag is found. */
static size_t find_end_tag(const char *s, size_t len, size_t pos, const char *name) {
    size_t namelen = strlen(name);
    while (pos + 1 < len) {
        if (s[pos] == '<' && s[pos + 1] == '/') {
            size_t q = pos + 2, i = 0;
            while (i < namelen && q + i < len && to_lower((unsigned char)s[q + i]) == name[i]) i++;
            if (i == namelen) {
                size_t after = q + namelen;
                if (after >= len || s[after] == '>' || s[after] == '/' || is_space((unsigned char)s[after])) {
                    return pos;
                }
            }
        }
        pos++;
    }
    return len;
}
static void skip_end_tag(struct parser *p) {
    if (p->pos >= p->len) return;
    while (p->pos < p->len && p->s[p->pos] != '>') p->pos++;
    if (p->pos < p->len) p->pos++;
}

/* -------------------------------------------------------------- tokens ---*/
static void handle_bang(struct parser *p) {
    p->pos += 2; /* "<!" */
    if (p->pos + 1 < p->len && p->s[p->pos] == '-' && p->s[p->pos + 1] == '-') {
        p->pos += 2;
        while (p->pos + 2 < p->len && !(p->s[p->pos] == '-' && p->s[p->pos + 1] == '-' && p->s[p->pos + 2] == '>')) p->pos++;
        if (p->pos + 2 < p->len) p->pos += 3; else p->pos = p->len;
        return;
    }
    if (p->pos + 6 < p->len && strncmp(p->s + p->pos, "[CDATA[", 7) == 0) {
        p->pos += 7;
        while (p->pos + 2 < p->len && !(p->s[p->pos] == ']' && p->s[p->pos + 1] == ']' && p->s[p->pos + 2] == '>')) p->pos++;
        if (p->pos + 2 < p->len) p->pos += 3; else p->pos = p->len;
        return;
    }
    while (p->pos < p->len && p->s[p->pos] != '>') p->pos++;
    if (p->pos < p->len) p->pos++;
}
static void handle_pi(struct parser *p) {
    p->pos += 2; /* "<?" */
    while (p->pos < p->len && p->s[p->pos] != '>') p->pos++;
    if (p->pos < p->len) p->pos++;
}

static void handle_end_tag(struct parser *p, struct html_node *root) {
    p->pos += 2; /* "</" */
    char tag[16]; int tl = 0;
    while (p->pos < p->len && is_name_char((unsigned char)p->s[p->pos])) {
        if (tl < 15) tag[tl++] = (char)to_lower((unsigned char)p->s[p->pos]);
        p->pos++;
    }
    tag[tl] = 0;
    while (p->pos < p->len && p->s[p->pos] != '>') p->pos++;
    if (p->pos < p->len) p->pos++;

    if (tl == 0) return;

    if (strcmp(tag, "br") == 0) {
        struct html_node *n = new_node(p, HN_ELEMENT);
        if (!n) return;
        copy_tag(n, "br");
        append_child(cur_parent(p, root), n);
        return;
    }
    for (int i = p->depth - 1; i >= 0; i--) {
        if (strcmp(p->opens[i]->tag, tag) == 0) { p->depth = i; return; }
    }
}

static void handle_start_tag(struct parser *p, struct html_node *root) {
    p->pos++; /* '<' */
    char tag[16]; int tl = 0;
    while (p->pos < p->len && is_name_char((unsigned char)p->s[p->pos])) {
        if (tl < 15) tag[tl++] = (char)to_lower((unsigned char)p->s[p->pos]);
        p->pos++;
    }
    tag[tl] = 0;

    struct html_attr *attrs = NULL;
    int nattrs = 0;
    bool self_closing = false;

    for (;;) {
        if (p->oom) break;
        while (p->pos < p->len && is_space((unsigned char)p->s[p->pos])) p->pos++;
        if (p->pos >= p->len) break;
        char c = p->s[p->pos];
        if (c == '>') { p->pos++; break; }
        if (c == '/') {
            if (p->pos + 1 < p->len && p->s[p->pos + 1] == '>') { p->pos += 2; self_closing = true; break; }
            p->pos++;
            continue;
        }
        size_t namestart = p->pos;
        while (p->pos < p->len) {
            char cc = p->s[p->pos];
            if (is_space((unsigned char)cc) || cc == '=' || cc == '>' || cc == '/') break;
            p->pos++;
        }
        if (p->pos == namestart) { p->pos++; continue; }
        size_t namelen = p->pos - namestart;

        buf_t nb = {0};
        for (size_t i = 0; i < namelen; i++) buf_putc(p, &nb, (char)to_lower((unsigned char)p->s[namestart + i]));
        char *aname = buf_finish(p, &nb);

        while (p->pos < p->len && is_space((unsigned char)p->s[p->pos])) p->pos++;

        buf_t vb = {0};
        char *aval;
        if (p->pos < p->len && p->s[p->pos] == '=') {
            p->pos++;
            while (p->pos < p->len && is_space((unsigned char)p->s[p->pos])) p->pos++;
            if (p->pos < p->len && (p->s[p->pos] == '"' || p->s[p->pos] == '\'')) {
                char q = p->s[p->pos];
                p->pos++;
                while (p->pos < p->len && p->s[p->pos] != q) {
                    if (p->s[p->pos] == '&') decode_entity(p, &vb);
                    else { buf_putc(p, &vb, p->s[p->pos]); p->pos++; }
                }
                if (p->pos < p->len) p->pos++;
            } else {
                while (p->pos < p->len && !is_space((unsigned char)p->s[p->pos]) && p->s[p->pos] != '>') {
                    if (p->s[p->pos] == '&') decode_entity(p, &vb);
                    else { buf_putc(p, &vb, p->s[p->pos]); p->pos++; }
                }
            }
            aval = buf_finish(p, &vb);
        } else {
            aval = buf_finish(p, &vb);
        }

        if (p->oom) { free(aname); free(aval); continue; }
        struct html_attr *na = xrealloc(p, attrs, (size_t)(nattrs + 1) * sizeof *na);
        if (!na) { free(aname); free(aval); continue; }
        attrs = na;
        attrs[nattrs].name = aname;
        attrs[nattrs].value = aval;
        nattrs++;
    }

    implicit_close(p, tag);

    bool is_script = strcmp(tag, "script") == 0 || strcmp(tag, "style") == 0;
    bool is_rcdata = strcmp(tag, "title") == 0 || strcmp(tag, "textarea") == 0;

    if (is_script || is_rcdata) {
        struct html_node *n = new_node(p, HN_ELEMENT);
        if (n) {
            copy_tag(n, tag);
            n->attrs = attrs; n->nattrs = nattrs;
            append_child(cur_parent(p, root), n);
        } else {
            free_attrs_array(attrs, nattrs);
        }
        if (self_closing) return;

        size_t start = p->pos;
        size_t endpos = find_end_tag(p->s, p->len, p->pos, tag);
        if (is_rcdata && n) {
            buf_t rb = {0};
            p->pos = start;
            while (p->pos < endpos) {
                if (p->s[p->pos] == '&') decode_entity(p, &rb);
                else { buf_putc(p, &rb, p->s[p->pos]); p->pos++; }
            }
            bool has = rb.len > 0;
            char *s = buf_finish(p, &rb);
            if (has && s) {
                struct html_node *tn = new_node(p, HN_TEXT);
                if (tn) { tn->text = s; append_child(n, tn); }
                else free(s);
            } else {
                free(s);
            }
        }
        p->pos = endpos;
        skip_end_tag(p);
        return;
    }

    struct html_node *n = new_node(p, HN_ELEMENT);
    if (!n) { free_attrs_array(attrs, nattrs); return; }
    copy_tag(n, tag);
    n->attrs = attrs; n->nattrs = nattrs;
    append_child(cur_parent(p, root), n);

    if (!self_closing && !is_void(tag) && p->depth < 256) {
        p->opens[p->depth++] = n;
    }
}

/* ---------------------------------------------------------------- API ---*/
struct html_node *html_parse(const char *src, size_t len) {
    if (len >= 3 && (unsigned char)src[0] == 0xEF && (unsigned char)src[1] == 0xBB && (unsigned char)src[2] == 0xBF) {
        src += 3; len -= 3;
    }

    const char *buf; size_t buflen; bool owned;
    if (valid_utf8(src, len)) {
        buf = src; buflen = len; owned = false;
    } else {
        size_t outlen;
        char *conv = convert_cp1252(src, len, &outlen);
        if (!conv) return NULL;
        buf = conv; buflen = outlen; owned = true;
    }

    struct parser p;
    p.s = buf; p.len = buflen; p.pos = 0; p.oom = false; p.depth = 0;

    struct html_node *root = new_node(&p, HN_DOCUMENT);
    if (!root) { if (owned) free((void *)buf); return NULL; }

    buf_t text = {0};

    while (p.pos < p.len && !p.oom) {
        unsigned char c = (unsigned char)p.s[p.pos];
        if (c == '<') {
            unsigned char c2 = (p.pos + 1 < p.len) ? (unsigned char)p.s[p.pos + 1] : 0;
            bool construct = (p.pos + 1 < p.len) && (is_alpha(c2) || c2 == '/' || c2 == '!' || c2 == '?');
            if (!construct) {
                if (buf_putc(&p, &text, '<')) break;
                p.pos++;
                continue;
            }
            if (flush_text(&p, cur_parent(&p, root), &text)) break;
            if (c2 == '/') handle_end_tag(&p, root);
            else if (c2 == '!') handle_bang(&p);
            else if (c2 == '?') handle_pi(&p);
            else handle_start_tag(&p, root);
        } else if (c == '&') {
            decode_entity(&p, &text);
        } else {
            if (buf_putc(&p, &text, (char)c)) break;
            p.pos++;
        }
    }
    if (!p.oom) flush_text(&p, cur_parent(&p, root), &text);
    buf_free(&text);

    if (owned) free((void *)buf);

    if (p.oom) { html_free(root); return NULL; }
    return root;
}

static void free_node_contents(struct html_node *n) {
    free(n->text);
    if (n->attrs) {
        for (int i = 0; i < n->nattrs; i++) {
            free(n->attrs[i].name);
            free(n->attrs[i].value);
        }
        free(n->attrs);
    }
}

/* Iterative bottom-up free using only the tree's own parent/first/next
 * pointers; never recurses. */
void html_free(struct html_node *root) {
    struct html_node *node = root;
    while (node) {
        if (node->first) {
            node = node->first;
            continue;
        }
        struct html_node *parent = node->parent;
        struct html_node *next = node->next;
        free_node_contents(node);
        free(node);
        if (next) {
            node = next;
        } else if (parent) {
            parent->first = NULL;
            node = parent;
        } else {
            node = NULL;
        }
    }
}

const char *html_attr(const struct html_node *n, const char *name) {
    if (!n) return NULL;
    for (int i = 0; i < n->nattrs; i++) {
        if (strcmp(n->attrs[i].name, name) == 0) return n->attrs[i].value;
    }
    return NULL;
}

static struct html_node *find_title(const struct html_node *root) {
    struct html_node *node = root->first;
    while (node) {
        if (node->type == HN_ELEMENT && strcmp(node->tag, "title") == 0) return node;
        if (node->first) { node = node->first; continue; }
        while (node && !node->next) node = node->parent;
        if (node) node = node->next;
    }
    return NULL;
}

static int utf8_charlen(unsigned char c) {
    if (c < 0x80) return 1;
    if ((c & 0xE0) == 0xC0) return 2;
    if ((c & 0xF0) == 0xE0) return 3;
    if ((c & 0xF8) == 0xF0) return 4;
    return 1;
}

const char *html_title(const struct html_node *root, char *buf, size_t n) {
    if (!buf || n == 0) return buf;
    buf[0] = 0;
    if (!root) return buf;

    struct html_node *t = find_title(root);
    const char *src = "";
    if (t && t->first && t->first->type == HN_TEXT) src = t->first->text;

    size_t oi = 0, i = 0, srclen = strlen(src);
    bool in_space = false, started = false;
    while (i < srclen) {
        unsigned char c = (unsigned char)src[i];
        if (is_space(c)) {
            if (started) in_space = true;
            i++;
            continue;
        }
        int clen = utf8_charlen(c);
        if ((size_t)clen > srclen - i) clen = 1; /* defensive against truncated seq */
        size_t need = (in_space && started ? 1 : 0) + (size_t)clen;
        if (oi + need + 1 > n) break; /* stop at a codepoint boundary */
        if (in_space && started) buf[oi++] = ' ';
        in_space = false;
        started = true;
        for (int k = 0; k < clen; k++) buf[oi++] = src[i + (size_t)k];
        i += (size_t)clen;
    }
    buf[oi] = 0;
    return buf;
}
