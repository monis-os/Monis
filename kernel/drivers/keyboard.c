/* PS/2 keyboard (scancode set 1 via the 8042's translation). Layouts (US, Turkish Q, Turkish F)
 * come from the shared tables in shared/keymap.c and produce Unicode code points; keys go to the
 * focused terminal as UTF-8; a few shortcuts drive the desktop. */
#include "drivers.h"
#include "tty.h"
#include "gui.h"
#include "arch.h"
#include "lib.h"
#include "multiboot2.h"
#include <monis/keymap.h>
#include <monis/utf8.h>
#include <monis/i18n.h>

static bool shift_l, shift_r, ctrl, alt, altgr, caps, num = true, e0;
static int e1_skip;                             /* Pause/Break E1 sequence byte counter */
static bool super_down, super_used;     /* Windows key held / used in a combo */
static int keymap = KEYMAP_TR;                  /* default: Turkish Q */
static bool keymap_forced;                       /* the keymap= boot option was given */
static bool alt_shift_armed;                     /* Alt+Shift pressed together, no other key yet */

static const char *const fkeys[12] = {
    "\x1bOP", "\x1bOQ", "\x1bOR", "\x1bOS", "\x1b[15~", "\x1b[17~",
    "\x1b[18~", "\x1b[19~", "\x1b[20~", "\x1b[21~", "\x1b[23~", "\x1b[24~",
};

int keyboard_mods(void)
{
    return ((shift_l || shift_r) ? MOD_SHIFT : 0) | (ctrl ? MOD_CTRL : 0) | ((alt || altgr) ? MOD_ALT : 0);
}

/* modifiers of a key event: AltGr is reported as MOD_ALTGR, not as Alt */
static uint32_t event_mods(void)
{
    return ((shift_l || shift_r) ? MOD_SHIFT : 0) | (ctrl ? MOD_CTRL : 0) | (alt ? MOD_ALT : 0) |
           (altgr ? MOD_ALTGR : 0);
}

static void emit(char c)
{
    struct tty *t = tty_focus();
    if (t)
        tty_input(t, c);
    else if (gui_active())
        gui_app_char((uint32_t)(uint8_t)c, event_mods());
}

static void emit_cp(uint32_t cp)
{
    struct tty *t = tty_focus();
    if (t) {
        char b[4];
        int n = utf8_encode(cp, b);
        for (int i = 0; i < n; i++)
            tty_input(t, b[i]);
    } else if (gui_active()) {
        gui_app_char(cp, event_mods());
    }
}

static void emit_seq(const char *s)
{
    struct tty *t = tty_focus();
    if (t)
        tty_input_seq(t, s);
    else if (gui_active())
        gui_app_seq(s, event_mods());
}

static void scroll(int lines)
{
    tty_scroll(tty_focus(), lines);
}

/* Alt+Shift / Super+Space: next layout (US -> Turkish Q -> Turkish F -> US) */
static void cycle_layout(void)
{
    static const char *const names[LAYOUT_COUNT] = { "English (US)", "Turkish Q", "Turkish F" };
    keymap = (keymap + 1) % LAYOUT_COUNT;
    tty_status_tick();
    if (gui_active())
        gui_notify(T("Keyboard layout"), T(names[keymap]), 0x60A5FA);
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

static int evdev_from_sc(uint8_t code, bool is_e0)
{
    if (!is_e0)
        return (code >= 1 && code <= 0x58) ? (int)code : 0;
    switch (code) {
    case 0x1C: return 96;  /* KPENTER */
    case 0x1D: return 97;  /* RIGHTCTRL */
    case 0x35: return 98;  /* KPSLASH */
    case 0x38: return 100; /* RIGHTALT */
    case 0x47: return 102; /* HOME */
    case 0x48: return 103; /* UP */
    case 0x49: return 104; /* PAGEUP */
    case 0x4B: return 105; /* LEFT */
    case 0x4D: return 106; /* RIGHT */
    case 0x4F: return 107; /* END */
    case 0x50: return 108; /* DOWN */
    case 0x51: return 109; /* PAGEDOWN */
    case 0x52: return 110; /* INSERT */
    case 0x53: return 111; /* DELETE */
    case 0x5B: return 125; /* LEFTMETA */
    case 0x5C: return 126; /* RIGHTMETA */
    case 0x5D: return 127; /* COMPOSE */
    default:   return 0;
    }
}

static void handle_scancode(uint8_t sc)
{
    if (e1_skip > 0) {
        e1_skip--;
        return;
    }
    if (sc == 0xE1) {
        e0 = false;
        e1_skip = 2;                               /* swallow 1D 45 / 9D C5 of Pause/Break */
        return;
    }
    if (sc == 0xE0) {
        e0 = true;
        return;
    }
    if (sc == 0xFA || sc == 0xFE || sc == 0x00 || sc == 0xFF) {
        e0 = false;
        return;
    }
    bool release = sc & 0x80;
    uint8_t code = sc & 0x7F;

    if (e0) {
        e0 = false;
        switch (code) {
        case 0x2A: case 0x36: return;              /* fake shifts around grey keys */
        case 0x1D: ctrl = !release; if (gui_active()) gui_app_raw_key(97, !release, event_mods()); return;  /* right Ctrl */
        case 0x38: altgr = !release; if (gui_active()) gui_app_raw_key(100, !release, event_mods()); return; /* right Alt = AltGr */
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
        int ev_e0 = evdev_from_sc(code, true);
        if (release) {
            if (ev_e0 && gui_active())
                gui_app_raw_key(ev_e0, false, event_mods());
            return;
        }
        if (super_down && gui_active() && (code == 0x4B || code == 0x4D || code == 0x48 || code == 0x50)) {
            gui_snap(code == 0x4B ? 1 : code == 0x4D ? 2 : code == 0x48 ? 3 : 4);
            super_used = true;
            return;
        }
        if (ev_e0 && gui_active() && !gui_menu_open() && gui_app_raw_key(ev_e0, true, event_mods()))
            return;
        if (nav_key(code))
            return;
        if (code == 0x1C) {                        /* keypad Enter */
            if (gui_menu_open())
                gui_menu_key(MENU_KEY_ENTER);
            else
                emit('\n');
        } else if (code == 0x35) {
            emit('/');
        } else if (code == 0x5D) {                 /* Context Menu / Application key */
            if (gui_active())
                gui_toggle_menu();
        } else if (code == 0x21) {                 /* Fn+Calc / Calculator key */
            if (gui_active())
                gui_launch(APP_CALC);
        } else if (code == 0x32 || code == 0x65) { /* Fn+Browser / Search */
            if (gui_active())
                gui_launch(APP_FIREFOX);
        } else if (code == 0x6B) {                 /* Fn+My Computer / Files */
            if (gui_active())
                gui_launch(APP_FILES);
        } else if (code == 0x76 || code == 0x77 || code == 0x78) { /* Laptop Fn+Touchpad toggle */
            mouse_touchpad_toggle();
        } else if (code == 0x37) {                 /* PrintScreen -> built-in screenshot capture */
            if (gui_active())
                gui_take_screenshot();
        } else if (code == 0x05 || code == 0x4C) { /* Laptop Fn Brightness Down */
            if (gui_active())
                gui_brightness_key(-1);
        } else if (code == 0x06 || code == 0x54) { /* Laptop Fn Brightness Up */
            if (gui_active())
                gui_brightness_key(+1);
        } else if (code == 0x46 ||                 /* Ctrl+Break */
                   code == 0x10 || code == 0x19 || code == 0x22 || code == 0x24 || code == 0x6D || /* Media keys */
                   code == 0x5E || code == 0x5F || code == 0x63 || /* ACPI Power/Sleep/Wake */
                   (code >= 0x66 && code <= 0x6C)) { /* Browser/Mail hotkeys */
            /* Recognized laptop extended hotkeys: handled silently without dmesg spam */
        } else {
            /* K52JC / Tulpar Fn+F-keys etc. may arrive as unknown E0 codes: log each once so they can be mapped */
            static uint32_t seen[4];
            if (!(seen[code >> 5] & (1u << (code & 31)))) {
                seen[code >> 5] |= 1u << (code & 31);
                kprintf("kbd: unhandled extended scancode E0 %02x\n", code);
            }
        }
        return;
    }

    switch (code) {
    case 0x2A: case 0x36: case 0x38:
        if (code == 0x2A) shift_l = !release;
        else if (code == 0x36) shift_r = !release;
        else alt = !release;
        if (!release) {
            if (alt && (shift_l || shift_r))
                alt_shift_armed = true;
        } else if (alt_shift_armed) {
            alt_shift_armed = false;
            cycle_layout();
        }
        if (code == 0x38 && release && gui_active())
            gui_alt_released();
        if (gui_active())
            gui_app_raw_key(code, !release, event_mods());
        return;
    case 0x1D:
        ctrl = !release;
        if (gui_active())
            gui_app_raw_key(0x1D, !release, event_mods());
        return;
    case 0x3A:
        if (!release) {
            caps = !caps;
            set_leds();
            tty_status_tick();
        }
        if (gui_active())
            gui_app_raw_key(0x3A, !release, event_mods());
        return;
    case 0x45:
        if (!release) {
            num = !num;
            set_leds();
        }
        if (gui_active())
            gui_app_raw_key(0x45, !release, event_mods());
        return;
    }
    int ev_base = evdev_from_sc(code, false);
    if (release) {
        if (ev_base && gui_active())
            gui_app_raw_key(ev_base, false, event_mods());
        return;
    }


    alt_shift_armed = false;                                        /* another key: not a layout switch */
    if (super_down && code == 0x39) {                               /* Super+Space: next layout */
        cycle_layout();
        super_used = true;
        return;
    }
    if (gui_active()) {
        if (super_down) {                                           /* Super+D / Super+E / Super+F9 */
            if (code == 0x20) { gui_show_desktop(); super_used = true; return; }
            if (code == 0x12) { gui_launch(APP_FILES); super_used = true; return; }
            if (code == 0x43) { mouse_touchpad_toggle(); super_used = true; return; }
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
        if (!gui_menu_open() && ev_base && gui_app_raw_key(ev_base, true, event_mods()))
            return;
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
    uint32_t cp = kbd_translate(keymap, code, shift, altgr, caps, num);
    if (!cp && altgr && keymap == LAYOUT_US)                        /* US has no AltGr level */
        cp = kbd_translate(keymap, code, shift, false, caps, num);
    if (!cp)
        return;
    if (ctrl && !altgr) {
        uint32_t base = kbd_translate(keymap, code, false, false, false, num);
        if (base >= 'a' && base <= 'z')
            cp = base - 'a' + 1;
    }
    if (cp == '\r')
        cp = '\n';
    if (gui_active() && gui_menu_open()) {
        gui_menu_char(cp);
        return;
    }
    emit_cp(cp);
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

void keyboard_init(int map, bool forced)
{
    keymap = map;
    keymap_forced = forced;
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
    if (map >= 0 && map < LAYOUT_COUNT)
        keymap = map;
}

/* the saved setting applied at boot does not override an explicit boot option */
bool keyboard_keymap_forced(void)
{
    return keymap_forced;
}

int keyboard_get_keymap(void)
{
    return keymap;
}

bool keyboard_caps_lock(void)
{
    return caps;
}
