/* PS/2 mouse (or a touchpad in PS/2 compatibility mode) on the 8042's
 * auxiliary port: 3-byte packets on IRQ 12, delivered to the desktop. */
#include "drivers.h"
#include "gui.h"
#include "arch.h"
#include "lib.h"

static uint8_t packet[4];
static int idx, packet_len = 3;
static bool enabled;

static bool wait_write(void)
{
    for (int i = 0; i < 100000; i++) {
        if (!(inb(0x64) & 2))
            return true;
        io_wait();
    }
    return false;
}

static bool wait_read(int spins)
{
    for (int i = 0; i < spins; i++) {
        if (inb(0x64) & 1)
            return true;
        io_wait();
    }
    return false;
}

static void ctrl_cmd(uint8_t c)
{
    wait_write();
    outb(0x64, c);
}

/* Sends a byte to the mouse and waits for its acknowledgement (0xFA). */
static bool aux_cmd(uint8_t b)
{
    for (int attempt = 0; attempt < 3; attempt++) {
        ctrl_cmd(0xD4);
        wait_write();
        outb(0x60, b);
        uint8_t r = 0;
        bool got = false;
        for (int spins = 0; spins < 200000 && !got; spins++) {
            uint8_t st = inb(0x64);
            if (!(st & 1)) {
                io_wait();
                continue;
            }
            r = inb(0x60);
            if (st & 0x20)
                got = true;
            else
                keyboard_byte(r);      /* a key was pressed meanwhile */
        }
        if (!got)
            return false;
        if (r == 0xFA)
            return true;
        if (r != 0xFE)
            return false;                          /* 0xFE = resend */
    }
    return false;
}

/* reads one byte the mouse sends back (e.g. its ID) */
static int aux_read(void)
{
    for (int spins = 0; spins < 200000; spins++) {
        uint8_t st = inb(0x64);
        if (!(st & 1)) {
            io_wait();
            continue;
        }
        uint8_t b = inb(0x60);
        if (st & 0x20)
            return b;
        keyboard_byte(b);
    }
    return -1;
}

/* The IntelliMouse knock: sample rates 200, 100, 80 turn on the wheel (ID 3). */
static bool enable_wheel(void)
{
    static const uint8_t rates[] = { 200, 100, 80 };
    for (int i = 0; i < 3; i++)
        if (!aux_cmd(0xF3) || !aux_cmd(rates[i]))
            return false;
    if (!aux_cmd(0xF2))
        return false;
    int id = aux_read();
    if (aux_cmd(0xF3))
        aux_cmd(100);                              /* back to 100 samples/s */
    return id == 3 || id == 4;
}

static int accel(int d)
{
    int a = d < 0 ? -d : d;
    if (a > 12)
        return d * 3;
    if (a > 5)
        return d * 2;
    return d;
}

void mouse_byte(uint8_t b)
{
    if (!enabled)
        return;
    if (idx == 0 && !(b & 0x08))
        return;                                    /* resynchronise on the first byte */
    packet[idx++] = b;
    if (idx < packet_len)
        return;
    idx = 0;
    if (packet[0] & 0xC0)
        return;                                    /* overflow: drop the packet */
    int dx = (int)packet[1] - (int)((packet[0] << 4) & 0x100);
    int dy = (int)packet[2] - (int)((packet[0] << 3) & 0x100);
    gui_mouse(accel(dx), -accel(dy), packet[0] & 7);
    if (packet_len == 4) {
        int dz = (int8_t)(uint8_t)(packet[3] << 4) >> 4;     /* low nibble, signed */
        if (dz)
            gui_wheel(dz);
    }
}

static void mouse_irq(struct regs *r)
{
    for (int i = 0; i < 16; i++) {
        uint8_t status = inb(0x64);
        if (!(status & 1))
            return;
        uint8_t b = inb(0x60);
        if (status & 0x20)
            mouse_byte(b);
        else
            keyboard_byte(b);                      /* it was a keyboard byte after all */
    }
}

void mouse_init(void)
{
    for (int i = 0; i < 64 && (inb(0x64) & 1); i++)
        (void)inb(0x60);
    ctrl_cmd(0xA8);                                /* enable the auxiliary port */
    ctrl_cmd(0x20);                                /* read the controller configuration */
    uint8_t cfg = wait_read(100000) ? inb(0x60) : 0x47;
    cfg |= 0x02;                                   /* IRQ 12 on */
    cfg &= (uint8_t)~0x20;                         /* aux clock on */
    ctrl_cmd(0x60);
    wait_write();
    outb(0x60, cfg);

    bool ok = aux_cmd(0xF6);                       /* defaults */
    for (int i = 0; i < 16 && (inb(0x64) & 1); i++)
        (void)inb(0x60);
    bool wheel = ok && enable_wheel();
    packet_len = wheel ? 4 : 3;
    for (int i = 0; i < 16 && (inb(0x64) & 1); i++)
        (void)inb(0x60);
    ok = aux_cmd(0xF4) && ok;                      /* then start streaming */
    idx = 0;
    enabled = true;
    irq_register(12, mouse_irq);
    pic_unmask(12);
    if (ok)
        boot_ok("Mouse: PS/2 pointing device on IRQ 12%s", wheel ? ", scroll wheel" : "");
    else
        boot_warn("Mouse: no PS/2 pointing device answered (keyboard shortcuts still work)");
}
