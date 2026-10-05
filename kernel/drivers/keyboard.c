/* PS/2 keyboard (scancode set 1 via the 8042's translation), US and Turkish Q
 * layouts. Keys go to the focused terminal; a few shortcuts drive the desktop. */
#include "drivers.h"
#include "tty.h"
#include "gui.h"
#include "arch.h"
#include "lib.h"
#include "multiboot2.h"

static bool shift_l, shift_r, ctrl, alt, altgr, caps, num = true, e0;
static bool super_down, super_used;     /* Windows key held / used in a combo */
static int keymap = KEYMAP_US;

static const char us_normal[128] = {
    [0x01] = 27,
    [0x02] = '1', '2', '3', '4', '5', '6', '7', '8', '9', '0', '-', '=', '\b',
    [0x0F] = '\t', 'q', 'w', 'e', 'r', 't', 'y', 'u', 'i', 'o', 'p', '[', ']', '\n',
    [0x1E] = 'a', 's', 'd', 'f', 'g', 'h', 'j', 'k', 'l', ';', '\'', '`',
    [0x2B] = '\\', 'z', 'x', 'c', 'v', 'b', 'n', 'm', ',', '.', '/',
    [0x37] = '*', [0x39] = ' ',
    [0x47] = '7', '8', '9', '-', '4', '5', '6', '+', '1', '2', '3', '0', '.',
    [0x56] = '\\',
};

static const char us_shift[128] = {
    [0x01] = 27,
    [0x02] = '!', '@', '#', '$', '%', '^', '&', '*', '(', ')', '_', '+', '\b',
    [0x0F] = '\t', 'Q', 'W', 'E', 'R', 'T', 'Y', 'U', 'I', 'O', 'P', '{', '}', '\n',
    [0x1E] = 'A', 'S', 'D', 'F', 'G', 'H', 'J', 'K', 'L', ':', '"', '~',
    [0x2B] = '|', 'Z', 'X', 'C', 'V', 'B', 'N', 'M', '<', '>', '?',
    [0x37] = '*', [0x39] = ' ',
    [0x47] = '7', '8', '9', '-', '4', '5', '6', '+', '1', '2', '3', '0', '.',
    [0x56] = '|',
};

/* Turkish Q. Letters missing from code page 437 fall back to plain Latin ones:
 * g for g-breve, s for s-cedilla, i/I for the dotless/dotted pair. */
static const char tr_normal[128] = {
    [0x01] = 27,
    [0x02] = '1', '2', '3', '4', '5', '6', '7', '8', '9', '0', '*', '-', '\b',
    [0x0F] = '\t', 'q', 'w', 'e', 'r', 't', 'y', 'u', 'i', 'o', 'p', 'g', (char)0x81, '\n',
    [0x1E] = 'a', 's', 'd', 'f', 'g', 'h', 'j', 'k', 'l', 's', 'i', '"',
    [0x2B] = ',', 'z', 'x', 'c', 'v', 'b', 'n', 'm', (char)0x94, (char)0x87, '.',
    [0x37] = '*', [0x39] = ' ',
    [0x47] = '7', '8', '9', '-', '4', '5', '6', '+', '1', '2', '3', '0', ',',
    [0x56] = '<',
};

static const char tr_shift[128] = {
    [0x01] = 27,
    [0x02] = '!', '\'', '^', '+', '%', '&', '/', '(', ')', '=', '?', '_', '\b',
    [0x0F] = '\t', 'Q', 'W', 'E', 'R', 'T', 'Y', 'U', 'I', 'O', 'P', 'G', (char)0x9A, '\n',
    [0x1E] = 'A', 'S', 'D', 'F', 'G', 'H', 'J', 'K', 'L', 'S', 'I', (char)0x82,
    [0x2B] = ';', 'Z', 'X', 'C', 'V', 'B', 'N', 'M', (char)0x99, (char)0x80, ':',
    [0x37] = '*', [0x39] = ' ',
    [0x47] = '7', '8', '9', '-', '4', '5', '6', '+', '1', '2', '3', '0', ',',
    [0x56] = '>',
};

static const char tr_altgr[128] = {
    [0x02] = '>', (char)0x9C, '#', '$', (char)0xAB, 0, '{', '[', ']', '}', '\\', '|',
    [0x10] = '@',
    [0x1A] = 0, '~',
    [0x2B] = '`',
    [0x56] = '|',
};

static const char *const fkeys[12] = {
    "\x1bOP", "\x1bOQ", "\x1bOR", "\x1bOS", "\x1b[15~", "\x1b[17~",
    "\x1b[18~", "\x1b[19~", "\x1b[20~", "\x1b[21~", "\x1b[23~", "\x1b[24~",
};

int keyboard_mods(void)
{
    return ((shift_l || shift_r) ? MOD_SHIFT : 0) | (ctrl ? MOD_CTRL : 0) | ((alt || altgr) ? MOD_ALT : 0);
}

static void emit(char c)
{
    struct tty *t = tty_focus();
    if (t)
        tty_input(t, c);
    else if (gui_active())
        gui_app_key((uint8_t)c, (uint32_t)keyboard_mods());
}

static void emit_seq(const char *s)
{
    struct tty *t = tty_focus();
    if (t)
        tty_input_seq(t, s);
    else if (gui_active())
        gui_app_seq(s, (uint32_t)keyboard_mods());
}

static void scroll(int lines)
{
    tty_scroll(tty_focus(), lines);
}

static bool is_letter(uint8_t c)
{
    return (c >= 'a' && c <= 'z') || c == 0x81 || c == 0x87 || c == 0x94;
}

static void wait_input_clear(void)
{
    for (int i = 0; i < 100000 && (inb(0x64) & 2); i++)
        io_wait();
}

static bool wait_ack(void)
{
    for (int i = 0; i < 20000; i++) {
        if (inb(0x64) & 1)
            return inb(0x60) == 0xFA;
        io_wait();
    }
    return false;
}

static void set_leds(void)
{
    wait_input_clear();
    outb(0x60, 0xED);
    if (!wait_ack())
        return;
    wait_input_clear();
    outb(0x60, (uint8_t)((caps ? 4 : 0) | (num ? 2 : 0)));
    wait_ack();
}

/* Grey navigation keys (and the keypad with Num Lock off). */
static bool nav_key(uint8_t code)
{
    bool shift = shift_l || shift_r;
    if (gui_active() && ctrl && alt && (code == 0x4B || code == 0x4D)) {   /* Ctrl+Alt+Left/Right */
        gui_switch_workspace(code == 0x4D ? 1 : -1);
        return true;
    }
    if (gui_menu_open()) {
        if (code == 0x48) { gui_menu_key(MENU_KEY_UP); return true; }
        if (code == 0x50) { gui_menu_key(MENU_KEY_DOWN); return true; }
        if (code == 0x4B) { gui_menu_key(MENU_KEY_LEFT); return true; }
        if (code == 0x4D) { gui_menu_key(MENU_KEY_RIGHT); return true; }
    }
    switch (code) {
    case 0x48:
        if (shift) scroll(1); else emit_seq("\x1b[A");
        return true;
    case 0x50:
        if (shift) scroll(-1); else emit_seq("\x1b[B");
        return true;
    case 0x4D: emit_seq("\x1b[C"); return true;
    case 0x4B: emit_seq("\x1b[D"); return true;
    case 0x47: emit_seq("\x1b[H"); return true;
    case 0x4F: emit_seq("\x1b[F"); return true;
    case 0x49:
        if (shift) scroll(12); else emit_seq("\x1b[5~");
        return true;
    case 0x51:
        if (shift) scroll(-12); else emit_seq("\x1b[6~");
        return true;
    case 0x52: emit_seq("\x1b[2~"); return true;
    case 0x53:
        if (ctrl && alt)
            power_reboot();
        emit_seq("\x1b[3~");
        return true;
    }
    return false;
}

static void handle_scancode(uint8_t sc)
{
    if (sc == 0xE0) {
        e0 = true;
        return;
    }
    if (sc == 0xFA || sc == 0xFE || sc == 0x00 || sc == 0xFF || sc == 0xE1) {
        e0 = false;
        return;
    }
    bool release = sc & 0x80;
    uint8_t code = sc & 0x7F;

    if (e0) {
        e0 = false;
        switch (code) {
        case 0x2A: case 0x36: return;              /* fake shifts around grey keys */
        case 0x1D: ctrl = !release; return;        /* right Ctrl */
        case 0x38: altgr = !release; return;       /* right Alt = AltGr */
        case 0x30: case 0x2E: case 0x20:           /* Volume Up / Volume Down / Mute (WP-228) */
            if (!release)
                gui_volume_key(code == 0x30 ? 1 : code == 0x2E ? -1 : 0);
            return;
        case 0x5B: case 0x5C:                      /* Windows keys: tap = command bar, held = shortcuts */
            if (!release) {
                if (!super_down)
                    super_used = false;
                super_down = true;
            } else {
                if (super_down && !super_used && gui_active())
                    gui_toggle_menu();
                super_down = false;
            }
            return;
        }
        if (release)
            return;
        if (super_down && gui_active() && (code == 0x4B || code == 0x4D || code == 0x48 || code == 0x50)) {
            gui_snap(code == 0x4B ? 1 : code == 0x4D ? 2 : code == 0x48 ? 3 : 4);
            super_used = true;
            return;
        }
        if (nav_key(code))
            return;
        if (code == 0x1C) {                        /* keypad Enter */
            if (gui_menu_open())
                gui_menu_key(MENU_KEY_ENTER);
            else
                emit('\n');
        } else if (code == 0x35) {
            emit('/');
        } else {
            /* K52JC Fn+F-keys etc. may arrive as unknown E0 codes: log each once so they can be mapped */
            static uint32_t seen[4];
            if (!(seen[code >> 5] & (1u << (code & 31)))) {
                seen[code >> 5] |= 1u << (code & 31);
                kprintf("kbd: unhandled extended scancode E0 %02x\n", code);
            }
        }
        return;
    }

    switch (code) {
    case 0x2A: shift_l = !release; return;
    case 0x36: shift_r = !release; return;
    case 0x1D: ctrl = !release; return;
    case 0x38:
        alt = !release;
        if (release && gui_active())
            gui_alt_released();
        return;
    case 0x3A:
        if (!release) {
            caps = !caps;
            set_leds();
            tty_status_tick();
        }
        return;
    case 0x45:
        if (!release) {
            num = !num;
            set_leds();
        }
        return;
    }
    if (release)
        return;

    if (gui_active()) {
        if (super_down) {                                           /* Super+D / Super+E */
            if (code == 0x20) { gui_show_desktop(); super_used = true; return; }
            if (code == 0x12) { gui_launch(APP_FILES); super_used = true; return; }
            super_used = true;
        }
        if (alt && code == 0x0F) { gui_alttab((shift_l || shift_r) ? -1 : 1); return; }   /* Alt+Tab */
        if (alt && code == 0x3E) { gui_close_focused(); return; }   /* Alt+F4   */
        if (ctrl && code == 0x01) { gui_toggle_menu(); return; }    /* Ctrl+Esc */
        if (ctrl && code == 0x39) { gui_toggle_menu(); return; }    /* Ctrl+Space */
        if (gui_menu_open()) {
            if (code == 0x1C) { gui_menu_key(MENU_KEY_ENTER); return; }
            if (code == 0x01) { gui_menu_key(MENU_KEY_ESC); return; }
            if (!num && code >= 0x47 && code <= 0x53) { nav_key(code); return; }
        }
    }

    if (code >= 0x3B && code <= 0x44) {
        emit_seq(fkeys[code - 0x3B]);
        return;
    }
    if (code == 0x57 || code == 0x58) {
        emit_seq(fkeys[code - 0x57 + 10]);
        return;
    }
    if (code >= 0x47 && code <= 0x53 && code != 0x4A && code != 0x4E && !num) {
        nav_key(code);
        return;
    }

    bool shift = shift_l || shift_r;
    const char *normal = keymap == KEYMAP_TR ? tr_normal : us_normal;
    const char *shifted = keymap == KEYMAP_TR ? tr_shift : us_shift;
    uint8_t base = (uint8_t)normal[code];
    char c;
    if (altgr && keymap == KEYMAP_TR && tr_altgr[code]) {
        c = tr_altgr[code];
    } else {
        bool use_shift = shift;
        if (caps && is_letter(base))
            use_shift = !use_shift;
        c = use_shift ? shifted[code] : normal[code];
    }
    if (!c)
        return;
    if (ctrl && base >= 'a' && base <= 'z')
        c = (char)(base - 'a' + 1);
    if (gui_active() && gui_menu_open()) {
        gui_menu_char(c);
        return;
    }
    emit(c);
}

void keyboard_byte(uint8_t sc)
{
    handle_scancode(sc);
}

static void kbd_irq(struct regs *r)
{
    uint8_t status = inb(0x64);
    if (!(status & 1))
        return;
    uint8_t sc = inb(0x60);
    if (status & 0x20) {
        mouse_byte(sc);                            /* a byte from the mouse port */
        return;
    }
    handle_scancode(sc);
}

void keyboard_init(int map)
{
    keymap = map;
    /* The BIOS Data Area at 0x417 is only meaningful when booted via legacy
     * BIOS; under UEFI (multiboot2 EFI system-table tag seen) firmware is
     * not obligated to maintain it, so skip it and start with LEDs off. */
    if (!bootinfo.boot_efi) {
        uint8_t bda = *(volatile uint8_t *)P2V(0x417);  /* BIOS keyboard flags */
        num = bda & 0x20;
        caps = bda & 0x40;
    } else {
        num = 0;
        caps = 0;
    }
    for (int i = 0; i < 64 && (inb(0x64) & 1); i++)
        (void)inb(0x60);
    irq_register(1, kbd_irq);
    pic_unmask(1);
    set_leds();
}

void keyboard_set_keymap(int map)
{
    keymap = map;
}

int keyboard_get_keymap(void)
{
    return keymap;
}

bool keyboard_caps_lock(void)
{
    return caps;
}
