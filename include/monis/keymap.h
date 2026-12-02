/* Keyboard layouts (WP-290): US, Turkish Q and Turkish F as scancode-set-1 -> Unicode tables derived
 * from xkeyboard-config (see scripts/gen_kbd_tables.c). Shared by the kernel keyboard driver,
 * monis-wayland and the self test. */
#ifndef MONIS_KEYMAP_H
#define MONIS_KEYMAP_H

#include <stdint.h>
#include <stdbool.h>

enum { LAYOUT_US = 0, LAYOUT_TRQ = 1, LAYOUT_TRF = 2, LAYOUT_COUNT };
#define KBD_NKEYS 0x59

struct kbd_key {
    uint16_t lvl[4];     /* normal, Shift, AltGr, AltGr+Shift (0 = none / dead key) */
    uint8_t caps;        /* Caps Lock acts like Shift on this key */
};

extern const struct kbd_key kbd_layouts[LAYOUT_COUNT][KBD_NKEYS];

/* code point for set-1 scancode `sc` (0 if none). On the keypad, `num` selects digits (level 2). */
uint32_t kbd_translate(int layout, int sc, bool shift, bool altgr, bool caps, bool num);
/* reverse lookup for the Wayland bridge: scancode and level (0..3) that produce `cp`, or -1 */
int kbd_reverse(int layout, uint32_t cp, int *level);
const char *kbd_layout_name(int layout);             /* "us", "trq", "trf" */
int kbd_layout_parse(const char *s);                 /* us | tr | trq | trf, -1 if unknown */

#endif
