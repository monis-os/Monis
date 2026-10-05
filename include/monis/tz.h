/* Time zones (WP-223): a small fixed table with the EU and US daylight saving rules.
 * Shared by the kernel (clock, lock screen, TZ for Linux programs) and user space
 * (Settings, date, localtime). Header only. */
#ifndef MONIS_TZ_H
#define MONIS_TZ_H

#include <monis/abi.h>

enum { TZ_RULE_NONE, TZ_RULE_EU, TZ_RULE_US };

struct tzdef {
    const char *name;      /* shown in Settings */
    const char *posix;     /* TZ string handed to Linux programs */
    const char *file;      /* path below /usr/share/zoneinfo */
    int std_min;           /* standard offset from UTC in minutes */
    int rule;
};

#define TZ_DEFAULT 0       /* Istanbul */
static const struct tzdef tz_table[] = {
    { "Istanbul (UTC+3)",        "<+03>-3",                       "Europe/Istanbul",     180, TZ_RULE_NONE },
    { "UTC",                     "UTC0",                          "UTC",                 0,   TZ_RULE_NONE },
    { "London (UTC+0, summer +1)", "GMT0BST,M3.5.0/1,M10.5.0",    "Europe/London",       0,   TZ_RULE_EU },
    { "Berlin (UTC+1, summer +2)", "CET-1CEST,M3.5.0,M10.5.0/3",  "Europe/Berlin",       60,  TZ_RULE_EU },
    { "Moscow (UTC+3)",          "MSK-3",                         "Europe/Moscow",       180, TZ_RULE_NONE },
    { "Dubai (UTC+4)",           "<+04>-4",                       "Asia/Dubai",          240, TZ_RULE_NONE },
    { "Tokyo (UTC+9)",           "JST-9",                         "Asia/Tokyo",          540, TZ_RULE_NONE },
    { "New York (UTC-5, summer -4)", "EST5EDT,M3.2.0,M11.1.0",    "America/New_York",    -300, TZ_RULE_US },
    { "Los Angeles (UTC-8, summer -7)", "PST8PDT,M3.2.0,M11.1.0", "America/Los_Angeles", -480, TZ_RULE_US },
};
#define TZ_COUNT ((int)(sizeof tz_table / sizeof tz_table[0]))

static inline int64_t tz_days(int64_t y, int64_t m, int64_t d)
{
    y -= m <= 2;
    int64_t era = (y >= 0 ? y : y - 399) / 400;
    int64_t yoe = y - era * 400;
    int64_t doy = (153 * (m + (m > 2 ? -3 : 9)) + 2) / 5 + d - 1;
    int64_t doe = yoe * 365 + yoe / 4 - yoe / 100 + doy;
    return era * 146097 + doe - 719468;
}

static inline int64_t tz_first_sunday(int64_t y, int m)      /* day number of the first Sunday */
{
    int64_t d1 = tz_days(y, m, 1);
    return d1 + (7 - (d1 + 4) % 7) % 7;
}

static inline int64_t tz_last_sunday(int64_t y, int m)
{
    int64_t last = tz_days(m == 12 ? y + 1 : y, m == 12 ? 1 : m + 1, 1) - 1;
    return last - (last + 4) % 7;
}

/* offset from UTC in seconds of zone z at UTC time t */
static inline int tz_offset(int z, int64_t t)
{
    if (z < 0 || z >= TZ_COUNT)
        z = TZ_DEFAULT;
    const struct tzdef *d = &tz_table[z];
    int std = d->std_min * 60;
    if (d->rule == TZ_RULE_NONE || t < 0)
        return std;
    int64_t y = 1970 + t / 31556952;
    int64_t start, end;
    if (d->rule == TZ_RULE_EU) {
        start = tz_last_sunday(y, 3) * 86400 + 3600;
        end = tz_last_sunday(y, 10) * 86400 + 3600;
    } else {
        start = (tz_first_sunday(y, 3) + 7) * 86400 + 7200 - std;
        end = tz_first_sunday(y, 11) * 86400 + 7200 - (std + 3600);
    }
    return (t >= start && t < end) ? std + 3600 : std;
}

#endif
