/* CMOS real-time clock, read once at boot and advanced by the PIT. */
#include "drivers.h"
#include "arch.h"
#include "lib.h"
#include "smp.h"
#include "fs.h"
#include <monis/tz.h>

static uint64_t boot_epoch, boot_ms;     /* UTC epoch seconds at tick boot_ms (wall clock base) */
static uint64_t last_sync;               /* UTC epoch of the last SNTP sync, 0 = never */
static bool cmos_tz_applied;             /* true once CMOS local time has been converted to UTC */
/* WP-224: the zone is a TZif file read from the initrd. Two buffers: a new zone is parsed in
 * the idle one and then published by flipping the index, so readers never see a half-loaded zone. */
#define TZ_BUF 16384
static uint8_t tz_buf[2][TZ_BUF];
static struct tzif tz_data[2];
static char tz_names[2][TZ_NAME_MAX];
static volatile int tz_cur = -1;         /* -1: nothing loaded yet (UTC) */
static bool tz_tried;

static uint8_t cmos(uint8_t reg)
{
    outb(0x70, reg);
    return inb(0x71);
}

static void read_raw(uint8_t r[7])
{
    for (int spin = 0; spin < 100000 && (cmos(0x0A) & 0x80); spin++)
        ;
    r[0] = cmos(0x00);
    r[1] = cmos(0x02);
    r[2] = cmos(0x04);
    r[3] = cmos(0x07);
    r[4] = cmos(0x08);
    r[5] = cmos(0x09);
    r[6] = cmos(0x32);
}

static uint8_t from_bcd(uint8_t v)
{
    return (uint8_t)((v & 0x0F) + (v >> 4) * 10);
}

static int64_t days_from_civil(int64_t y, int64_t m, int64_t d)
{
    y -= m <= 2;
    int64_t era = (y >= 0 ? y : y - 399) / 400;
    int64_t yoe = y - era * 400;
    int64_t doy = (153 * (m + (m > 2 ? -3 : 9)) + 2) / 5 + d - 1;
    int64_t doe = yoe * 365 + yoe / 4 - yoe / 100 + doy;
    return era * 146097 + doe - 719468;
}

uint64_t rtc_from_time(const struct rtc_time *t)
{
    int64_t days = days_from_civil(t->year, t->month, t->day);
    return (uint64_t)(days * 86400 + t->hour * 3600 + t->minute * 60 + t->second);
}

void rtc_to_time(uint64_t epoch, struct rtc_time *t)
{
    int64_t z = (int64_t)(epoch / 86400);
    uint64_t rem = epoch % 86400;
    t->weekday = (uint8_t)((z + 4) % 7);        /* 1970-01-01 was a Thursday */
    z += 719468;
    int64_t era = (z >= 0 ? z : z - 146096) / 146097;
    int64_t doe = z - era * 146097;
    int64_t yoe = (doe - doe / 1460 + doe / 36524 - doe / 146096) / 365;
    int64_t y = yoe + era * 400;
    int64_t doy = doe - (365 * yoe + yoe / 4 - yoe / 100);
    int64_t mp = (5 * doy + 2) / 153;
    int64_t d = doy - (153 * mp + 2) / 5 + 1;
    int64_t m = mp < 10 ? mp + 3 : mp - 9;
    t->year = (uint16_t)(y + (m <= 2));
    t->month = (uint8_t)m;
    t->day = (uint8_t)d;
    t->hour = (uint8_t)(rem / 3600);
    t->minute = (uint8_t)(rem / 60 % 60);
    t->second = (uint8_t)(rem % 60);
}

void rtc_init(void)
{
    uint8_t a[7], b[7];
    read_raw(a);
    for (int tries = 0; tries < 5; tries++) {
        read_raw(b);
        if (!memcmp(a, b, sizeof a))
            break;
        memcpy(a, b, sizeof a);
    }
    uint8_t regb = cmos(0x0B);
    uint8_t sec = a[0], min = a[1], hour = a[2], day = a[3], mon = a[4], year = a[5], century = a[6];
    bool pm = hour & 0x80;
    hour &= 0x7F;
    if (!(regb & 0x04)) {
        sec = from_bcd(sec);
        min = from_bcd(min);
        hour = from_bcd(hour);
        day = from_bcd(day);
        mon = from_bcd(mon);
        year = from_bcd(year);
        century = from_bcd(century);
    }
    if (!(regb & 0x02)) {
        hour %= 12;
        if (pm)
            hour += 12;
    }
    struct rtc_time t;
    t.year = (uint16_t)((century >= 19 && century <= 21) ? century * 100 + year : 2000 + year);
    t.month = mon;
    t.day = day;
    t.hour = hour;
    t.minute = min;
    t.second = sec;
    if (t.month < 1 || t.month > 12 || t.day < 1 || t.day > 31 || t.hour > 23 || t.minute > 59 || t.second > 60) {
        t.year = 2026; t.month = 1; t.day = 1; t.hour = 0; t.minute = 0; t.second = 0;
    }
    boot_epoch = rtc_from_time(&t);
    boot_ms = timer_ticks();
}

/* Wall clock, always UTC. Monotonic users read timer_ticks() and never see steps. */
uint64_t rtc_now(void)
{
    return boot_epoch + (timer_ticks() - boot_ms) / 1000;
}

/* WP-247: CLOCK_REALTIME(ms) = timer ticks + this; the vDSO vvar page carries it */
int64_t rtc_wall_offset_ms(void)
{
    return (int64_t)(boot_epoch * 1000) - (int64_t)boot_ms;
}

uint64_t rtc_now_ms(void)
{
    return boot_epoch * 1000 + (timer_ticks() - boot_ms);
}

static uint8_t to_bcd(uint8_t v)
{
    return (uint8_t)((v / 10) << 4 | (v % 10));
}

static void cmos_write_local(uint64_t utc_epoch)
{
    uint64_t local_ep = rtc_local(utc_epoch);
    struct rtc_time t;
    rtc_to_time(local_ep, &t);
    uint8_t regb = cmos(0x0B);
    uint8_t v[7] = { t.second, t.minute, t.hour, t.day, t.month, (uint8_t)(t.year % 100), (uint8_t)(t.year / 100) };
    if (!(regb & 0x04))
        for (int i = 0; i < 7; i++)
            v[i] = to_bcd(v[i]);
    static const uint8_t regs[7] = { 0x00, 0x02, 0x04, 0x07, 0x08, 0x09, 0x32 };
    outb(0x70, 0x0B);
    outb(0x71, regb | 0x80);                              /* SET: stop updates while writing */
    for (int i = 0; i < 7; i++) {
        outb(0x70, regs[i]);
        outb(0x71, v[i]);
    }
    outb(0x70, 0x0B);
    outb(0x71, (uint8_t)(regb & ~0x80));
}

/* WP-223: sets the wall clock (UTC) and writes Local Time back to the CMOS RTC
 * (matching Windows, which reads/writes the hardware CMOS RTC in local time). */
void rtc_set(uint64_t epoch, bool from_ntp)
{
    boot_epoch = epoch;
    boot_ms = timer_ticks();
    cmos_tz_applied = true;
    vdso_wall_changed();
    if (from_ntp)
        last_sync = epoch;
    cmos_write_local(epoch);
}

uint64_t rtc_last_sync(void)
{
    return last_sync;
}

static int tz_load(const char *name)
{
    if (!tz_name_ok(name))
        return -EINVAL;
    char path[PATH_MAX];
    ksnprintf(path, sizeof path, "%s/%s", TZ_ZONEINFO_DIR, name);
    int err = 0;
    struct file *f = vfs_open(path, O_RDONLY, &err);
    if (!f)
        return err ? err : -ENOENT;
    int slot = tz_cur == 0 ? 1 : 0;
    size_t n = 0;
    ssize_t r;
    while (n < TZ_BUF && (r = vfs_read(f, tz_buf[slot] + n, TZ_BUF - n)) > 0)
        n += (size_t)r;
    file_close(f);
    if (tzif_parse(&tz_data[slot], tz_buf[slot], n) < 0)
        return -EINVAL;
    int prev = tz_cur;
    strlcpy(tz_names[slot], name, TZ_NAME_MAX);
    tz_cur = slot;
    if (!cmos_tz_applied && !last_sync) {
        int off = tzif_offset(&tz_data[slot], (int64_t)boot_epoch, NULL);
        boot_epoch = (uint64_t)((int64_t)boot_epoch - off);
        cmos_tz_applied = true;
        vdso_wall_changed();
    } else if (prev >= 0 && !last_sync) {
        int old_off = tzif_offset(&tz_data[prev], (int64_t)boot_epoch, NULL);
        int new_off = tzif_offset(&tz_data[slot], (int64_t)boot_epoch, NULL);
        boot_epoch = (uint64_t)((int64_t)boot_epoch + old_off - new_off);
        vdso_wall_changed();
    } else if (last_sync) {
        cmos_write_local(rtc_now());
    }
    return 0;
}

/* Sets the zone by IANA name ("Europe/Berlin"); the old zone stays when the name is bad. */
int rtc_tz_set(const char *name, int how)
{
    tz_tried = true;
    int rc = tz_load(name);
    if (rc == 0) {
        static const char *const by[] = { "chosen by the user", "saved setting", "DHCP option 101", "ipapi.co", "worldtimeapi.org", "ipwho.is", "ip-api.com" };
        kprintf("time: zone %s (%s)\n", name, by[how >= 0 && how <= 6 ? how : 0]);
    }
    return rc;
}

static void tz_default(void)
{
    if (tz_cur < 0 && !tz_tried) {
        tz_tried = true;
        tz_load("Europe/Istanbul");       /* until Settings applies the saved zone */
    }
}

/* Copies the current zone name ("UTC" when none could be loaded). */
void rtc_tz_name(char *buf, size_t n)
{
    tz_default();
    strlcpy(buf, tz_cur < 0 ? "UTC" : tz_names[tz_cur], n);
}

int rtc_tz_offset(uint64_t utc)
{
    tz_default();
    int c = tz_cur;
    return c < 0 ? 0 : tzif_offset(&tz_data[c], (int64_t)utc, NULL);
}

/* local wall time as epoch-style seconds (UTC shifted by the zone offset), for display */
uint64_t rtc_local(uint64_t utc)
{
    return (uint64_t)((int64_t)utc + rtc_tz_offset(utc));
}

uint64_t rtc_local_now(void)
{
    return rtc_local(rtc_now());
}
