/* Keyboard layout tables and lookups (WP-290). The data is generated, see scripts/gen_kbd_tables.c. */
#include <monis/keymap.h>

const struct kbd_key kbd_layouts[LAYOUT_COUNT][KBD_NKEYS] = {
#include "keymap_data.inc"
};

uint32_t kbd_translate(int layout, int sc, bool shift, bool altgr, bool caps, bool num)
{
    if (layout < 0 || layout >= LAYOUT_COUNT || sc <= 0 || sc >= KBD_NKEYS)
        return 0;
    const struct kbd_key *k = &kbd_layouts[layout][sc];
    if (sc >= 0x47 && sc <= 0x53 && sc != 0x4A && sc != 0x4E)      /* keypad digits */
        return num ? k->lvl[1] : 0;
    bool s = shift;
    if (caps && k->caps && !altgr)
        s = !s;
    return k->lvl[(altgr ? 2 : 0) + (s ? 1 : 0)];
}

int kbd_reverse(int layout, uint32_t cp, int *level)
{
    if (layout < 0 || layout >= LAYOUT_COUNT || !cp)
        return -1;
    for (int sc = 1; sc < KBD_NKEYS; sc++) {
        if (sc >= 0x47 && sc <= 0x53 && sc != 0x4A && sc != 0x4E)
            continue;                                              /* the main block wins over the keypad */
        for (int l = 0; l < 4; l++)
            if (kbd_layouts[layout][sc].lvl[l] == cp) {
                *level = l;
                return sc;
            }
    }
    return -1;
}

const char *kbd_layout_name(int layout)
{
    return layout == LAYOUT_TRQ ? "trq" : layout == LAYOUT_TRF ? "trf" : "us";
}

int kbd_layout_parse(const char *s)
{
    static const struct { const char *n; int l; } names[] = {
        { "us", LAYOUT_US }, { "tr", LAYOUT_TRQ }, { "trq", LAYOUT_TRQ }, { "trf", LAYOUT_TRF },
    };
    for (unsigned i = 0; i < sizeof names / sizeof names[0]; i++) {
        const char *a = s, *b = names[i].n;
        while (*a && *a == *b) { a++; b++; }
        if (!*a && !*b)
            return names[i].l;
    }
    return -1;
}
