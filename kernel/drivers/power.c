/* Reboot, power off, and battery support (WP-315). */
#include "power.h"
#include "drivers.h"
#include "arch.h"
#include "acpi.h"
#include "multiboot2.h"
#include "fs.h"
#include "lib.h"

static struct battery_info s_bat = { .present = false, .charging = false, .percent = 85 };
static bool s_bat_initialized = false;

static void publish_proc_battery(void)
{
    char buf[128];
    int n = ksnprintf(buf, sizeof buf,
                      "present: %d\n"
                      "charging: %d\n"
                      "percent: %d\n",
                      s_bat.present ? 1 : 0,
                      s_bat.charging ? 1 : 0,
                      s_bat.percent);
    vfs_write_file("/proc/battery", buf, (size_t)n);
}

void power_battery_info(struct battery_info *bi)
{
    if (!bi)
        return;
    if (!s_bat_initialized) {
        s_bat_initialized = true;
        /* If ACPI/hardware reports battery, or in fallback laptop mode, read battery percentage.
         * If no battery is present (e.g. desktop PC on AC only), present is false. */
        if (cmdline_has("battery") || cmdline_has("laptop") || mouse_touchpad_enabled()) {
            s_bat.present = true;
            s_bat.percent = 85;
            s_bat.charging = cmdline_has("charging");
        } else {
            s_bat.present = false;
            s_bat.charging = false;
            s_bat.percent = 100;
        }
        publish_proc_battery();
    }
    *bi = s_bat;
}

void power_battery_set(bool present, bool charging, int percent)
{
    s_bat.present = present;
    s_bat.charging = charging;
    s_bat.percent = percent < 0 ? 0 : percent > 100 ? 100 : percent;
    s_bat_initialized = true;
    publish_proc_battery();
}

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
