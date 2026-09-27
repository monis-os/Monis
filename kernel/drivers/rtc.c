/* CMOS real-time clock, read once at boot and advanced by the PIT. */
#include "drivers.h"
#include "arch.h"
#include "lib.h"

static uint64_t boot_epoch, boot_ms;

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

uint64_t rtc_now(void)
{
    return boot_epoch + (timer_ticks() - boot_ms) / 1000;
}
