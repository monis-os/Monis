/* The kernel panic screen: full register dump, backtrace, press R to reboot.
 * Works both in VGA text mode and on the framebuffer. */
#include "lib.h"
#include "arch.h"
#include "drivers.h"
#include "sched.h"
#include "gfx.h"

extern char _text_start[], _text_end[];
extern char kernel_stack_bottom[], kernel_stack_top[];

static bool in_panic;
static int line;
static int ox, oy;

static void screen_text(int row, int col, const char *s, uint8_t a)
{
    if (fb_present()) {
        for (; *s && col < 80; s++, col++)
            fb_glyph_front(ox + col * 8, oy + row * 16, (uint8_t)*s, term_palette[a & 15], term_palette[a >> 4]);
        return;
    }
    volatile uint16_t *vga = (volatile uint16_t *)(HHDM_BASE + 0xB8000);
    for (; *s && col < 80; s++, col++)
        vga[row * 80 + col] = (uint16_t)(uint8_t)*s | ((uint16_t)a << 8);
}

static void screen_clear(void)
{
    if (fb_present()) {
        ox = (fb_width() - 640) / 2;
        oy = (fb_height() - 400) / 2;
        fb_fill_front(0, 0, fb_width(), fb_height(), term_palette[4]);
        fb_fill_front(0, oy, fb_width(), 16, term_palette[7]);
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
    serial_write(buf, strlen(buf));
    serial_write("\n", 1);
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

static NORETURN void panic_screen(struct regs *r, const char *msg)
{
    cli();
    if (in_panic)
        for (;;)
            hlt();
    in_panic = true;

    screen_clear();
    serial_write("\n*** KERNEL PANIC ***\n", 22);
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

    line = 22;
    pline(0x4F, "The system has been halted to protect your data.");
    pline(0x4F, "Press R to reboot.");

    for (;;) {
        if (inb(0x64) & 1) {
            uint8_t sc = inb(0x60);
            if (sc == 0x13)
                power_reboot();
        }
        cpu_relax();
    }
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
