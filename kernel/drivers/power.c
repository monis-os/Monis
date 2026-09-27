/* Reboot and power off. */
#include "drivers.h"
#include "arch.h"
#include "acpi.h"

static void delay(int us)
{
    for (int i = 0; i < us; i++)
        io_wait();
}

void power_reboot(void)
{
    cli();
    acpi_reset();
    for (int attempt = 0; attempt < 3; attempt++) {      /* 8042: pulse the reset line */
        for (int i = 0; i < 100000 && (inb(0x64) & 2); i++)
            io_wait();
        outb(0x64, 0xFE);
        delay(50000);
    }
    outb(0xCF9, 0x02);                                   /* PCI reset control register */
    delay(10);
    outb(0xCF9, 0x06);
    delay(50000);
    struct {
        uint16_t limit;
        uint64_t base;
    } PACKED null_idt = { 0, 0 };
    __asm__ volatile("lidt %0; int3" :: "m"(null_idt));  /* triple fault */
    for (;;)
        hlt();
}

void power_off(void)
{
    cli();
    acpi_poweroff();
    outw(0x604, 0x2000);                                 /* QEMU */
    outw(0xB004, 0x2000);                                /* Bochs and older QEMU */
    outw(0x4004, 0x3400);                                /* VirtualBox */
}
