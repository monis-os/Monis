/* Reboot, power off, and battery support (WP-315). */
#include "power.h"
#include "drivers.h"
#include "arch.h"
#include "acpi.h"
#include "multiboot2.h"
#include "fs.h"
#include "lib.h"

static struct battery_info s_bat = { .present = false, .charging = true, .percent = 100 };
static bool s_bat_initialized = false;
static uint8_t s_ec_status = 0;
static int s_ec_ibf_err = 0;
static int s_ec_obf_err = 0;
static int s_raw_ac = -1;
static int s_raw_pct = -1;
static void publish_proc_battery(void);

static uint16_t s_ec_cmd_port = 0x66;
static uint16_t s_ec_dat_port = 0x62;

#define EC_CMD_RD   0x80
#define EC_CMD_WR   0x81
#define EC_FLAG_OBF 0x01
#define EC_FLAG_IBF 0x02

static inline uint8_t ec_status(void)
{
    uint8_t st = inb(s_ec_cmd_port);
    if (st == 0xFF && s_ec_cmd_port == 0x66) {
        uint8_t alt = inb(0x6C);
        if (alt != 0xFF) {
            s_ec_cmd_port = 0x6C;
            s_ec_dat_port = 0x68;
            return alt;
        }
    }
    return st;
}

static inline void ec_flush(void)
{
    for (int i = 0; i < 200 && (inb(s_ec_cmd_port) & EC_FLAG_OBF); i++) {
        inb(s_ec_dat_port);
        io_wait();
    }
}

static int ec_wait_ibf(void)
{
    for (int i = 0; i < 50000; i++) {
        uint8_t st = inb(s_ec_cmd_port);
        if (st == 0xFF) {
            s_ec_ibf_err = -2;
            return -1;
        }
        if ((st & EC_FLAG_IBF) == 0)
            return 0;
        io_wait();
    }
    s_ec_ibf_err = -1;
    return -1;
}

static int ec_wait_obf(void)
{
    for (int i = 0; i < 50000; i++) {
        uint8_t st = inb(s_ec_cmd_port);
        if (st == 0xFF) {
            s_ec_obf_err = -2;
            return -1;
        }
        if ((st & EC_FLAG_OBF) != 0)
            return 0;
        io_wait();
    }
    s_ec_obf_err = -1;
    return -1;
}

static int ec_read(uint8_t addr)
{
    ec_flush();
    if (ec_wait_ibf() < 0)
        return -1;
    outb(s_ec_cmd_port, EC_CMD_RD);
    if (ec_wait_ibf() < 0)
        return -1;
    outb(s_ec_dat_port, addr);
    if (ec_wait_obf() < 0)
        return -1;
    return inb(s_ec_dat_port);
}

static int ec_read16(uint8_t addr)
{
    int lo = ec_read(addr);
    if (lo < 0)
        return -1;
    int hi = ec_read((uint8_t)(addr + 1));
    if (hi < 0)
        return -1;
    return lo | (hi << 8);
}

static uint64_t s_last_poll_tick = 0;
static bool s_ec_unresponsive = false;

static void ec_battery_poll(void)
{
    uint64_t now = timer_ticks();
    if (s_bat_initialized) {
        uint64_t interval = s_ec_unresponsive ? 4000 : 1000;
        if (now - s_last_poll_tick < interval) {
            return;
        }
    }
    s_last_poll_tick = now;
    s_bat_initialized = true;

    uint8_t st = ec_status();
    s_ec_status = st;
    if (st == 0xFF) {
        /* No EC (e.g. QEMU without laptop EC, or desktop machine): report desktop AC power */
        s_bat.present = false;
        s_bat.charging = true;
        s_bat.percent = 100;
        s_ec_unresponsive = false;
        publish_proc_battery();
        return;
    }

    if ((st & EC_FLAG_IBF) != 0) {
        if (ec_wait_ibf() < 0) {
            s_ec_unresponsive = true;
            publish_proc_battery();
            return;
        }
    }

    /* AC adapter presence check:
     * On Tongfang/Uniwill/Clevo, offset 0xD0 (bit 0), offset 0x10 (bit 0/1), offset 0x60 (bit 0/1) */
    int ac_val = ec_read(0xD0);
    s_raw_ac = ac_val;
    bool ac_plugged = false;
    if (ac_val >= 0 && ac_val != 0xFF) {
        ac_plugged = (ac_val & 0x01) != 0;
    } else {
        int ac10 = ec_read(0x10);
        if (ac10 >= 0 && ac10 != 0xFF) {
            ac_plugged = (ac10 & 0x01) != 0;
        } else {
            int ac60 = ec_read(0x60);
            if (ac60 >= 0 && ac60 != 0xFF) {
                ac_plugged = (ac60 & 0x01) != 0;
            } else {
                ac_plugged = true;
            }
        }
    }

    /* Battery capacity / percentage:
     * On Tongfang/Uniwill/Clevo laptops:
     * Offset 0xD2 (or 0x78 or 0xE0) holds battery percentage (0..100%).
     * Alternatively, read Relative Capacity (RCAP at offset ~0xB0) and Full Capacity (FCAP at offset ~0xB2). */
    int pct = -1;
    int d2 = ec_read(0xD2);
    s_raw_pct = d2;
    if (d2 > 0 && d2 <= 100) {
        pct = d2;
    } else {
        int rcap = ec_read16(0xB0);
        int fcap = ec_read16(0xB2);
        if (rcap > 0 && fcap > 0 && rcap <= fcap && fcap != 0xFFFF) {
            pct = (rcap * 100) / fcap;
        }
        if (pct < 1 || pct > 100) {
            int e0 = ec_read(0xE0);
            if (e0 > 0 && e0 <= 100)
                pct = e0;
            else {
                int p78 = ec_read(0x78);
                if (p78 > 0 && p78 <= 100)
                    pct = p78;
            }
        }
    }

    if (pct >= 1 && pct <= 100) {
        s_bat.present = true;
        s_bat.percent = pct;
        s_bat.charging = ac_plugged;
        s_ec_unresponsive = false;
    } else {
        /* If AC is unplugged, we know the machine is running on battery! */
        s_bat.present = !ac_plugged;
        s_bat.charging = ac_plugged;
        if (!ac_plugged && s_bat.percent == 100)
            s_bat.percent = 85; /* reasonable estimate when battery reads 0 */
    }
    publish_proc_battery();
}

static void publish_proc_battery(void)
{
    char buf[256];
    int n = ksnprintf(buf, sizeof buf,
                      "present: %d\n"
                      "charging: %d\n"
                      "percent: %d\n"
                      "ec_status: 0x%02x\n"
                      "ibf_err: %d\n"
                      "obf_err: %d\n"
                      "raw_ac: %d\n"
                      "raw_pct: %d\n",
                      s_bat.present ? 1 : 0,
                      s_bat.charging ? 1 : 0,
                      s_bat.percent,
                      s_ec_status,
                      s_ec_ibf_err,
                      s_ec_obf_err,
                      s_raw_ac,
                      s_raw_pct);
    vfs_write_file("/proc/battery", buf, (size_t)n);
}

void power_battery_info(struct battery_info *bi)
{
    if (!bi)
        return;
    ec_battery_poll();
    if (cmdline_has("nobattery")) {
        s_bat.present = false;
        s_bat.charging = false;
        s_bat.percent = 100;
    } else if (cmdline_has("discharging")) {
        s_bat.charging = false;
    }
    s_bat_initialized = true;
    publish_proc_battery();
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
