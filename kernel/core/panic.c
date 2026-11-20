/* The LumOS kernel panic screen: a calm stop-code page (sad face, stop code, press R / D), with the
 * full register dump, backtrace and fault details one key away (D). Works on the framebuffer
 * (rich and early-boot fallback) and in VGA text mode; nothing here allocates or takes a lock. */
#include "lib.h"
#include "arch.h"
#include "drivers.h"
#include "sched.h"
#include "gfx.h"
#include "usb.h"
#include "smp.h"
#include <monis/i18n.h>

extern char _text_start[], _text_end[];
extern char kernel_stack_bottom[], kernel_stack_top[];

bool in_panic;                      /* read by the NMI stub in isr.asm (WP-244) */
static bool egg_force;                /* hidden debug key: always show the ":)" variant */
static bool to_serial, to_screen;
static int line;
static int ox, oy;

#define PANIC_BG   0x5A1520u          /* deep LumOS maroon */
#define PANIC_FG   0xFFFFFFu
#define PANIC_DIM  0xE8C8CDu
#define PANIC_HEAD 0xFFD9A0u

/* The 8x16 cell font and VGA text mode have no Turkish letters: fold UTF-8 text to plain ASCII
 * for those paths (Turkish stays readable: "Sorun olustu"). The rich framebuffer path draws the
 * real letters. */
static const char *fold(const char *s, char *buf, size_t n)
{
    static const struct { uint8_t b0, b1; char c; } map[] = {
        { 0xC3, 0x87, 'C' }, { 0xC3, 0xA7, 'c' }, { 0xC4, 0x9E, 'G' }, { 0xC4, 0x9F, 'g' },
        { 0xC4, 0xB0, 'I' }, { 0xC4, 0xB1, 'i' }, { 0xC3, 0x96, 'O' }, { 0xC3, 0xB6, 'o' },
        { 0xC5, 0x9E, 'S' }, { 0xC5, 0x9F, 's' }, { 0xC3, 0x9C, 'U' }, { 0xC3, 0xBC, 'u' },
        { 0xC3, 0xA2, 'a' }, { 0xC3, 0xAE, 'i' }, { 0xC3, 0xBB, 'u' },
    };
    size_t o = 0;
    while (*s && o + 1 < n) {
        uint8_t c = (uint8_t)*s;
        if (c < 0x80) {
            buf[o++] = (char)c;
            s++;
        } else if (c >= 0xC0 && s[1]) {
            char r = '?';
            for (size_t i = 0; i < sizeof map / sizeof map[0]; i++)
                if (map[i].b0 == c && map[i].b1 == (uint8_t)s[1])
                    r = map[i].c;
            buf[o++] = r;
            s += 2;
        } else {
            buf[o++] = '?';
            s++;
        }
    }
    buf[o] = 0;
    return buf;
}

/* ---- details view: 80x25 character cells, framebuffer or VGA text ---- */

static void screen_text(int row, int col, const char *s, uint8_t a)
{
    if (!to_screen)
        return;
    char fb[128];
    s = fold(s, fb, sizeof fb);
    if (fb_present()) {
        uint32_t fg = (a & 15) == 0 ? PANIC_BG : (a & 15) == 0xE ? PANIC_HEAD : PANIC_FG;
        uint32_t bg = (a >> 4) == 7 ? PANIC_FG : PANIC_BG;
        for (; *s && col < 80; s++, col++)
            fb_glyph_front(ox + col * 8, oy + row * 16, (uint8_t)*s, fg, bg);
        return;
    }
    volatile uint16_t *vga = (volatile uint16_t *)(HHDM_BASE + 0xB8000);
    for (; *s && col < 80; s++, col++)
        vga[row * 80 + col] = (uint16_t)(uint8_t)*s | ((uint16_t)a << 8);
}

static void details_clear(void)
{
    if (fb_present()) {
        ox = (fb_width() - 640) / 2;
        oy = (fb_height() - 400) / 2;
        if (ox < 0)
            ox = 0;
        if (oy < 0)
            oy = 0;
        fb_fill_front(0, 0, fb_width(), fb_height(), PANIC_BG);
        fb_fill_front(0, oy, fb_width(), 16, PANIC_FG);
    } else {
        volatile uint16_t *vga = (volatile uint16_t *)(HHDM_BASE + 0xB8000);
        for (int i = 0; i < 80 * 25; i++)
            vga[i] = ' ' | (0x4F << 8);
        for (int i = 0; i < 80; i++)
            vga[i] = ' ' | (0x70 << 8);
        outb(0x3D4, 0x0A);
        outb(0x3D5, 0x20);                /* hide the cursor */
    }
    screen_text(0, 31, "MONIS KERNEL PANIC", 0x70);
}

static bool to_msod;
static char msod_buf[4096];
static size_t msod_len;
static volatile bool msod_saving;

static void msod_append(const char *s, size_t n)
{
    if (msod_len + n + 2 > sizeof(msod_buf))
        return;
    memcpy(msod_buf + msod_len, s, n);
    msod_len += n;
    msod_buf[msod_len++] = '\n';
    msod_buf[msod_len] = '\0';
}

static void pline(uint8_t a, const char *fmt, ...)
{
    char buf[128];
    va_list ap;
    va_start(ap, fmt);
    kvsnprintf(buf, sizeof buf, fmt, ap);
    va_end(ap);
    if (line < 25)
        screen_text(line, 2, buf, a);
    line++;
    size_t blen = strlen(buf);
    if (to_serial) {
        serial_write(buf, blen);
        serial_write("\n", 1);
    }
    if (to_msod)
        msod_append(buf, blen);
}

static bool frame_ok(uint64_t rbp)
{
    if (rbp & 7)
        return false;
    if (rbp >= (uint64_t)kernel_stack_bottom && rbp + 16 <= (uint64_t)kernel_stack_top)
        return true;
    if (current && current->kstack &&
        rbp >= (uint64_t)current->kstack && rbp + 16 <= (uint64_t)current->kstack + KSTACK_SIZE)
        return true;
    struct cpu *c = this_cpu();
    if (c && c->idle_stack &&
        rbp >= (uint64_t)c->idle_stack && rbp + 16 <= (uint64_t)c->idle_stack + c->idle_stack_size)
        return true;
    return false;
}

static bool text_addr(uint64_t a)
{
    return a >= (uint64_t)_text_start && a < (uint64_t)_text_end;
}

static void backtrace(uint64_t rbp, uint64_t rip)
{
    pline(0x4E, "Backtrace:");
    int n = 0;
    if (rip)
        pline(0x4F, "  #%d  %p", n++, (void *)rip);
    while (n < 6 && frame_ok(rbp)) {
        uint64_t *frame = (uint64_t *)rbp;
        if (!text_addr(frame[1]))
            break;
        pline(0x4F, "  #%d  %p", n++, (void *)frame[1]);
        rbp = frame[0];
    }
}

/* The technical dump: drawn on the screen (details view) and/or written to the serial port. */
static void dump(struct regs *r, const char *msg)
{
    line = 2;
    pline(0x4E, "%s", msg);
    if (current)
        pline(0x4F, "Task: %s (pid %d)    Uptime: %lu ms", current->name, current->pid,
              (unsigned long)timer_ticks());
    if (r) {
        pline(0x4F, "Vector %lu (%s), error code %#lx", (unsigned long)r->int_no,
              exception_name(r->int_no), (unsigned long)r->err);
        if (r->int_no == 14)
            pline(0x4F, "Faulting address (CR2): %p", (void *)read_cr2());
        line++;
        pline(0x4F, "RAX=%016lx  RBX=%016lx  RCX=%016lx", r->rax, r->rbx, r->rcx);
        pline(0x4F, "RDX=%016lx  RSI=%016lx  RDI=%016lx", r->rdx, r->rsi, r->rdi);
        pline(0x4F, "RBP=%016lx  RSP=%016lx  R8 =%016lx", r->rbp, r->rsp, r->r8);
        pline(0x4F, "R9 =%016lx  R10=%016lx  R11=%016lx", r->r9, r->r10, r->r11);
        pline(0x4F, "R12=%016lx  R13=%016lx  R14=%016lx", r->r12, r->r13, r->r14);
        pline(0x4F, "R15=%016lx  RIP=%016lx  RFL=%016lx", r->r15, r->rip, r->rflags);
        pline(0x4F, "CS=%04lx SS=%04lx CR0=%08lx CR3=%016lx CR4=%06lx",
              r->cs, r->ss, read_cr0(), read_cr3(), read_cr4());
        line++;
        backtrace(r->rbp, r->rip);
    } else {
        line++;
        backtrace((uint64_t)__builtin_frame_address(0), 0);
    }
}

/* ---- main view ---- */

static const char *stop_name(struct regs *r)
{
    if (!r)
        return "KERNEL_PANIC";
    switch (r->int_no) {
    case 0:  return "DIVIDE_ERROR";
    case 1:  return "DEBUG_TRAP";
    case 3:  return "BREAKPOINT";
    case 4:  return "OVERFLOW";
    case 5:  return "BOUND_RANGE_EXCEEDED";
    case 6:  return "INVALID_OPCODE";
    case 7:  return "DEVICE_NOT_AVAILABLE";
    case 8:  return "DOUBLE_FAULT";
    case 10: return "INVALID_TSS";
    case 11: return "SEGMENT_NOT_PRESENT";
    case 12: return "STACK_FAULT";
    case 13: return "GENERAL_PROTECTION_FAULT";
    case 14: return "PAGE_FAULT";
    case 16: return "FPU_ERROR";
    case 17: return "ALIGNMENT_CHECK";
    case 18: return "MACHINE_CHECK";
    case 19: return "SIMD_EXCEPTION";
    default: return "KERNEL_EXCEPTION";
    }
}

/* About 1 in 1000 panics: a happy face. rdtsc is mixed so back-to-back boots differ. */
static bool pick_egg(void)
{
    if (egg_force)
        return true;
    uint64_t x = rdtsc() ^ ((uint64_t)timer_ticks() << 20);
    x ^= x >> 29;
    x *= 0x9E3779B97F4A7C15ULL;
    x ^= x >> 32;
    return (x % 1000) == 0;
}

/* The face in vector shapes, so it needs no font and scales to any resolution. (x, y) is the top left
 * of a box fh high; sad = ":(" else ":)". */
static void face_vec(struct surface *s, int x, int y, int fh, bool sad)
{
    static const int sn[9] = { 0, 98, 181, 237, 256, 237, 181, 98, 0 };    /* sin(pi*k/8) * 256 */
    int sw8 = fh * 8 / 9;                                                   /* stroke width, 1/8 px */
    int dr8 = fh;                                                           /* dot radius, 1/8 px */
    int cxc = x + fh / 6;
    gfx_disc8(s, cxc * 8, (y + fh * 3 / 10) * 8, dr8, PANIC_FG, 255);
    gfx_disc8(s, cxc * 8, (y + fh * 76 / 100) * 8, dr8, PANIC_FG, 255);
    int bx = x + fh * 7 / 10;                                               /* the arc's chord x */
    int bulge = fh * 3 / 10;
    int px = 0, py = 0;
    for (int k = 0; k <= 8; k++) {
        int yy = y + fh / 20 + (fh * 9 / 10) * k / 8;
        int xx = sad ? bx - bulge * sn[k] / 256 : bx + bulge * sn[k] / 256;
        if (k)
            gfx_capsule8(s, px * 8, py * 8, xx * 8, yy * 8, sw8, PANIC_FG, 255);
        px = xx;
        py = yy;
    }
    gfx_disc8(s, px * 8, py * 8, sw8 / 2, PANIC_FG, 255);
}

/* Scaled 8x16 text straight into the framebuffer: the fallback when there is no back buffer yet. */
static void big_text(int x, int y, int scale, const char *str, uint32_t fg)
{
    char fb[160];
    str = fold(str, fb, sizeof fb);
    for (; *str; str++, x += 8 * scale)
        for (int row = 0; row < 16; row++) {
            uint8_t bits = font8x16[(uint8_t)*str][row];
            for (int c = 0; c < 8;) {
                if (!(bits & (0x80 >> c))) {
                    c++;
                    continue;
                }
                int e = c;
                while (e < 8 && (bits & (0x80 >> e)))
                    e++;
                fb_fill_front(x + c * scale, y + row * scale, (e - c) * scale, scale, fg);
                c = e;
            }
        }
}

static void main_view(struct regs *r, bool egg)
{
    char code[32], errl[48];
    const char *name = stop_name(r);
    ksnprintf(code, sizeof code, T("Stop code 0x%02lX"), r ? (unsigned long)r->int_no : 0xFFul);
    errl[0] = 0;
    if (r && r->int_no != 3)
        ksnprintf(errl, sizeof errl, T("Error code 0x%lX"), (unsigned long)r->err);
    const char *sentence = T("Monis ran into a problem and had to stop.");

    if (!fb_present()) {                              /* VGA text mode */
        volatile uint16_t *vga = (volatile uint16_t *)(HHDM_BASE + 0xB8000);
        for (int i = 0; i < 80 * 25; i++)
            vga[i] = ' ' | (0x4F << 8);
        outb(0x3D4, 0x0A);
        outb(0x3D5, 0x20);
        to_screen = true;
        screen_text(3, 6, egg ? ":)" : ":(", 0x4F);
        screen_text(5, 6, sentence, 0x4F);
        screen_text(8, 6, name, 0x4E);
        screen_text(9, 6, code, 0x4F);
        screen_text(10, 6, errl, 0x4F);
        screen_text(21, 6, T("Press R to restart"), 0x4F);
        screen_text(22, 6, T("Press D for details"), 0x4F);
        return;
    }

    int W = fb_width(), H = fb_height();
    int mx = W / 12;
    int fh = H / 6;
    struct surface *bb = fb_backbuffer();
    if (bb && bb->px && bb->w >= W && bb->h >= H) {
        struct surface s = *bb;
        s.clip = (struct rect){ 0, 0, W, H };
        gfx_fill(&s, 0, 0, W, H, PANIC_BG);
        int ls = H / 18 < 32 ? 32 : H / 18;
        gfx_lumos_logo(&s, (mx + ls / 2) * 8, (H / 14 + ls / 2) * 8, ls * 8, LOGO_ICON_Q8, NULL, 0, 255);
        int y = H / 14 + ls + H / 24;
        face_vec(&s, mx, y, fh, !egg);
        y += fh + H / 28;
        const struct font *nf = H >= 700 ? &font_clock : &font_large;
        text_draw(&s, mx, y, &font_large, sentence, PANIC_FG);
        y += font_large.line_h + H / 24;
        if (text_width(nf, name) > W - 2 * mx)
            nf = &font_large;
        text_draw(&s, mx, y, nf, name, PANIC_FG);
        y += nf->line_h;
        text_draw(&s, mx, y, &font_large, code, PANIC_FG);
        y += font_large.line_h;
        if (errl[0])
            text_draw(&s, mx, y, &font_title, errl, PANIC_DIM);
        int by = H - H / 8;
        text_draw(&s, mx, by, &font_title, T("Press R to restart"), PANIC_FG);
        text_draw(&s, mx, by + font_title.line_h + 4, &font_title, T("Press D for details"), PANIC_FG);
        fb_blit((struct rect){ 0, 0, W, H });
        return;
    }
    /* early boot: no back buffer, no GUI. Same layout from scaled 8x16 glyphs. */
    int sc = H / 96 < 1 ? 1 : H / 96;
    int sm = sc > 1 ? sc / 2 : 1;
    fb_fill_front(0, 0, W, H, PANIC_BG);
    int y = H / 10;
    big_text(mx, y, fh / 16 < 1 ? 1 : fh / 16, egg ? ":)" : ":(", PANIC_FG);
    y += fh + H / 20;
    big_text(mx, y, sc, sentence, PANIC_FG);
    y += 16 * sc * 2;
    big_text(mx, y, sc * 2, name, PANIC_FG);
    y += 16 * sc * 2 + 8;
    big_text(mx, y, sc, code, PANIC_FG);
    y += 16 * sc + 4;
    if (errl[0])
        big_text(mx, y, sm, errl, PANIC_DIM);
    int by = H - H / 8;
    big_text(mx, by, sm, T("Press R to restart"), PANIC_FG);
    big_text(mx, by + 16 * sm + 4, sm, T("Press D for details"), PANIC_FG);
}

static void details_view(struct regs *r, const char *msg)
{
    to_screen = true;
    to_serial = false;
    details_clear();
    dump(r, msg);
    line = 23;
    pline(0x4F, "%s", T("Press D to go back, R to restart."));
}

static NORETURN void panic_screen(struct regs *r, const char *msg)
{
    cli();
    if (__atomic_exchange_n(&in_panic, true, __ATOMIC_ACQ_REL))
        for (;;)
            hlt();
    smp_panic_stop();                  /* WP-244: NMI the other CPUs; their NMI stub halts them */

    /* the full dump goes to the serial port and the kernel log first, as it always did */
    serial_write("\n*** MONIS KERNEL PANIC ***\n", 28);
    to_screen = false;
    to_serial = true;
    to_msod = true;
    msod_len = 0;
    dump(r, msg);
    line = 22;
    pline(0x4F, "The system has been halted to protect your data.");
    to_serial = false;
    to_msod = false;

    if (!__atomic_exchange_n(&msod_saving, true, __ATOMIC_ACQ_REL) && msod_len > 0) {
        extern int persist_write_panic(const char *buf, size_t len);
        int sr = persist_write_panic(msod_buf, msod_len);
        serial_write(sr == 0 ? "MSOD: saved raw MSODLOG1 to USB\n"
                             : "MSOD: persist_write_panic skipped/failed\n",
                     sr == 0 ? 31 : 40);
    }

    bool egg = pick_egg();
    bool details = false;
    main_view(r, egg);

    for (;;) {
        int key = 0;
        uint8_t st = inb(0x64);
        if ((st & 0x21) == 1) {                       /* a keyboard byte, not a mouse byte */
            uint8_t sc = inb(0x60);
            if (sc == 0x13)
                key = 'r';
            else if (sc == 0x20)
                key = 'd';
        }
        if (!key)
            key = hid_panic_poll();                   /* USB keyboards on xHCI, polled directly */
        if (key == 'r')
            power_reboot();
        if (key == 'd') {
            details = !details;
            if (details)
                details_view(r, msg);
            else
                main_view(r, egg);
        }
        cpu_relax();
    }
}

/* Hidden debug hook (Ctrl+Alt+Shift+F12; F11 for the easter egg variant): a real page fault. */
void panic_debug(bool egg)
{
    egg_force = egg;
    *(volatile uint32_t *)0xDEAD0000UL = 1;
    panic("Debug panic requested from the keyboard");
}

void panic(const char *fmt, ...)
{
    char msg[160];
    va_list ap;
    va_start(ap, fmt);
    kvsnprintf(msg, sizeof msg, fmt, ap);
    va_end(ap);
    panic_screen(NULL, msg);
}

void panic_regs(struct regs *r, const char *fmt, ...)
{
    char msg[160];
    va_list ap;
    va_start(ap, fmt);
    kvsnprintf(msg, sizeof msg, fmt, ap);
    va_end(ap);
    panic_screen(r, msg);
}
