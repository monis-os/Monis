/* UTF-8 helpers, Turkish case folding and collation (WP-290). Shared by kernel and programs. */
#include <monis/utf8.h>

int utf8_encode(uint32_t cp, char *out)
{
    if (cp > 0x10FFFF || (cp >= 0xD800 && cp <= 0xDFFF))
        cp = UCP_REPLACEMENT;
    if (cp < 0x80) {
        out[0] = (char)cp;
        return 1;
    }
    if (cp < 0x800) {
        out[0] = (char)(0xC0 | (cp >> 6));
        out[1] = (char)(0x80 | (cp & 0x3F));
        return 2;
    }
    if (cp < 0x10000) {
        out[0] = (char)(0xE0 | (cp >> 12));
        out[1] = (char)(0x80 | ((cp >> 6) & 0x3F));
        out[2] = (char)(0x80 | (cp & 0x3F));
        return 3;
    }
    out[0] = (char)(0xF0 | (cp >> 18));
    out[1] = (char)(0x80 | ((cp >> 12) & 0x3F));
    out[2] = (char)(0x80 | ((cp >> 6) & 0x3F));
    out[3] = (char)(0x80 | (cp & 0x3F));
    return 4;
}

int utf8_prev(const char *s, int pos)
{
    if (pos <= 0)
        return 0;
    int i = pos - 1;
    int lim = pos - 4 < 0 ? 0 : pos - 4;
    while (i > lim && ((uint8_t)s[i] & 0xC0) == 0x80)
        i--;
    /* only treat the run as one character when it decodes to exactly pos - i bytes */
    uint32_t cp;
    if (utf8_next(s + i, pos - i, &cp) == pos - i)
        return i;
    return pos - 1;
}

static int slen(const char *s)
{
    int n = 0;
    while (s[n])
        n++;
    return n;
}

int utf8_count(const char *s, int n)
{
    int len = n < 0 ? slen(s) : n, i = 0, c = 0;
    while (i < len) {
        uint32_t cp;
        i += utf8_next(s + i, len - i, &cp);
        c++;
    }
    return c;
}

int utf8_trunc(const char *s, int maxbytes)
{
    int i = 0, len = slen(s);
    if (maxbytes >= len)
        return len;
    while (i < maxbytes) {
        uint32_t cp;
        int l = utf8_next(s + i, len - i, &cp);
        if (i + l > maxbytes)
            break;
        i += l;
    }
    return i;
}

bool utf8_valid(const char *s, int n)
{
    int len = n < 0 ? slen(s) : n, i = 0;
    while (i < len) {
        uint32_t cp;
        int l = utf8_next(s + i, len - i, &cp);
        if (cp == UCP_REPLACEMENT && l == 1)
            return false;
        i += l;
    }
    return true;
}

/* ---- case mapping ---- */

uint32_t tr_lower(uint32_t c)
{
    if (c == 'I') return 0x131;
    if (c == 0x130) return 'i';
    if (c < 0x80) return (c >= 'A' && c <= 'Z') ? c + 32 : c;
    if (c >= 0xC0 && c <= 0xDE && c != 0xD7) return c + 32;
    if (c >= 0x100 && c <= 0x137) return (c & 1) ? c : c + 1;
    if (c >= 0x139 && c <= 0x148) return (c & 1) ? c + 1 : c;
    if (c >= 0x14A && c <= 0x177) return (c & 1) ? c : c + 1;
    if (c == 0x178) return 0xFF;
    if (c >= 0x179 && c <= 0x17E) return (c & 1) ? c + 1 : c;
    return c;
}

uint32_t tr_upper(uint32_t c)
{
    if (c == 'i') return 0x130;
    if (c == 0x131) return 'I';
    if (c < 0x80) return (c >= 'a' && c <= 'z') ? c - 32 : c;
    if (c >= 0xE0 && c <= 0xFE && c != 0xF7) return c - 32;
    if (c == 0xFF) return 0x178;
    if (c >= 0x100 && c <= 0x137) return (c & 1) ? c - 1 : c;
    if (c >= 0x139 && c <= 0x148) return (c & 1) ? c : c - 1;
    if (c >= 0x14A && c <= 0x177) return (c & 1) ? c - 1 : c;
    if (c >= 0x179 && c <= 0x17E) return (c & 1) ? c : c - 1;
    return c;
}

/* base letters of U+00C0..U+00FF and U+0100..U+017F ('*': no base letter) */
static const char base_l1[] = "aaaaaaaceeeeiiiidnooooo*ouuuuytsaaaaaaaceeeeiiiidnooooo*ouuuuyty";
static const char base_ea[] =
    "aaaaaa" "cccccccc" "dddd" "eeeeeeeeee" "gggggggg" "hhhh" "iiiiiiiiii" "ii" "jj" "kkk"
    "llllllllll" "nnnnnnnnn" "oooooo" "oo" "rrrrrr" "ssssssss" "tttttt" "uuuuuuuuuuuu"
    "ww" "yyy" "zzzzzz" "s";

uint32_t fold_cp(uint32_t c)
{
    if (c < 0x80)
        return (c >= 'A' && c <= 'Z') ? c + 32 : c;
    if (c >= 0xC0 && c <= 0xFF) {
        char b = base_l1[c - 0xC0];
        return b == '*' ? c : (uint32_t)b;
    }
    if (c >= 0x100 && c <= 0x17F)
        return (uint32_t)base_ea[c - 0x100];
    return c;
}

bool utf8_contains_fold(const char *hay, const char *needle)
{
    if (!*needle)
        return true;
    int hl = slen(hay), nl = slen(needle);
    for (int i = 0; i < hl;) {
        int a = i, b = 0;
        for (;;) {
            if (b >= nl)
                return true;
            if (a >= hl)
                break;
            uint32_t ch, cn;
            int la = utf8_next(hay + a, hl - a, &ch);
            int lb = utf8_next(needle + b, nl - b, &cn);
            if (fold_cp(ch) != fold_cp(cn))
                break;
            a += la;
            b += lb;
        }
        uint32_t cp;
        i += utf8_next(hay + i, hl - i, &cp);
    }
    return false;
}

/* ---- Turkish collation ---- */

static const uint16_t tr_order[] = {
    'a', 'b', 'c', 0xE7, 'd', 'e', 'f', 'g', 0x11F, 'h', 0x131, 'i', 'j', 'k', 'l', 'm', 'n', 'o',
    0xF6, 'p', 'q', 'r', 's', 0x15F, 't', 'u', 0xFC, 'v', 'w', 'x', 'y', 'z',
};

static uint32_t weight(uint32_t cp)
{
    uint32_t l = tr_lower(cp);
    for (unsigned i = 0; i < sizeof tr_order / sizeof tr_order[0]; i++)
        if (tr_order[i] == l)
            return 0x1000 + (uint32_t)i * 2;
    uint32_t f = fold_cp(cp);           /* e-acute sorts as e, after the plain letter */
    if (f != l) {
        for (unsigned i = 0; i < sizeof tr_order / sizeof tr_order[0]; i++)
            if (tr_order[i] == f)
                return 0x1000 + (uint32_t)i * 2 + 1;
    }
    return l;                           /* digits, punctuation and other scripts: code point order */
}

int utf8_cmp_tr(const char *a, const char *b)
{
    int la = slen(a), lb = slen(b), i = 0, j = 0;
    int tie = 0;
    while (i < la && j < lb) {
        uint32_t ca, cb;
        i += utf8_next(a + i, la - i, &ca);
        j += utf8_next(b + j, lb - j, &cb);
        uint32_t wa = weight(ca), wb = weight(cb);
        if (wa != wb)
            return wa < wb ? -1 : 1;
        if (!tie && ca != cb)
            tie = tr_lower(ca) == ca ? -1 : 1;     /* lower case first */
    }
    if (i < la)
        return 1;
    if (j < lb)
        return -1;
    return tie;
}

/* ---- terminal cell slots (see include/monis/utf8.h and scripts/gen_font8x16_tr.py) ---- */

static const struct { uint8_t cell; uint16_t cp; } slots[] = {
    { 1, 0x11F }, { 2, 0x11E }, { 3, 0x15F }, { 4, 0x15E }, { 5, 0x131 }, { 6, 0x130 },
    { 7, 0xC2 }, { 8, 0xCE }, { 9, 0xDB }, { 11, 0x20AC }, { 12, 0x20BA }, { 14, 0xFFFD },
};

uint8_t term_slot_for_cp(uint32_t cp)
{
    for (unsigned i = 0; i < sizeof slots / sizeof slots[0]; i++)
        if (slots[i].cp == cp)
            return slots[i].cell;
    return 0;
}

uint32_t term_cp_for_slot(uint8_t cell)
{
    for (unsigned i = 0; i < sizeof slots / sizeof slots[0]; i++)
        if (slots[i].cell == cell)
            return slots[i].cp;
    return 0;
}
