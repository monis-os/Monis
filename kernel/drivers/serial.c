/* COM1 serial port: mirrors the console for QEMU logs; absent on most laptops. */
#include "drivers.h"
#include "arch.h"

#define COM1 0x3F8

static bool present;

void serial_init(void)
{
    outb(COM1 + 1, 0x00);                 /* no interrupts           */
    outb(COM1 + 3, 0x80);                 /* DLAB on                 */
    outb(COM1 + 0, 0x01);                 /* divisor 1 = 115200 baud */
    outb(COM1 + 1, 0x00);
    outb(COM1 + 3, 0x03);                 /* 8N1                     */
    outb(COM1 + 2, 0xC7);                 /* FIFO on, cleared        */
    outb(COM1 + 4, 0x1E);                 /* loopback test mode      */
    outb(COM1 + 0, 0xAE);
    if (inb(COM1 + 0) != 0xAE) {
        present = false;                  /* nothing there */
        return;
    }
    outb(COM1 + 4, 0x0F);                 /* normal operation        */
    present = true;
}

bool serial_present(void)
{
    return present;
}

static void serial_putc(char c)
{
    for (int spin = 0; spin < 100000 && !(inb(COM1 + 5) & 0x20); spin++)
        ;
    outb(COM1, (uint8_t)c);
}

void serial_write(const char *s, size_t n)
{
    if (!present)
        return;
    for (size_t i = 0; i < n; i++) {
        if (s[i] == '\n')
            serial_putc('\r');
        serial_putc(s[i]);
    }
}
