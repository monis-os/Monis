/* gmtime/ctime/asctime: civil-calendar math on top of time_t (UTC only,
 * Monis has no timezone database). */
#include <monis.h>
#include <monis/tz.h>
#include <time.h>
#include <stdio.h>
#include <string.h>

static const int mdays[2][12] = {
    { 31,28,31,30,31,30,31,31,30,31,30,31 },
    { 31,29,31,30,31,30,31,31,30,31,30,31 },
};

static int is_leap(long y)
{
    return (y % 4 == 0 && y % 100 != 0) || (y % 400 == 0);
}

struct tm *gmtime_r(const time_t *t, struct tm *out)
{
    if (!t || !out)
        return NULL;

    long long secs = *t;
    long long days = secs / 86400;
    long long rem = secs % 86400;
    if (rem < 0) { rem += 86400; days -= 1; }

    out->tm_hour = (int)(rem / 3600);
    out->tm_min = (int)((rem % 3600) / 60);
    out->tm_sec = (int)(rem % 60);

    /* 1970-01-01 was a Thursday (wday 4). */
    long long wday = (days % 7 + 4 + 7 * 100000LL) % 7;
    out->tm_wday = (int)wday;

    long long year = 1970;
    for (;;) {
        int leap = is_leap(year);
        long long ylen = leap ? 366 : 365;
        if (days >= 0 && days < ylen)
            break;
        if (days < 0) {
            year--;
            days += is_leap(year) ? 366 : 365;
        } else {
            days -= ylen;
            year++;
        }
    }
    out->tm_year = (int)(year - 1900);
    out->tm_yday = (int)days;

    int leap = is_leap(year);
    int mon = 0;
    while (mon < 12 && days >= mdays[leap][mon]) {
        days -= mdays[leap][mon];
        mon++;
    }
    out->tm_mon = mon;
    out->tm_mday = (int)days + 1;
    out->tm_isdst = 0;

    return out;
}

struct tm *gmtime(const time_t *t)
{
    static struct tm cache;
    return gmtime_r(t, &cache);
}

static const char *wday_name[7] = { "Sun","Mon","Tue","Wed","Thu","Fri","Sat" };
static const char *mon_name[12] = {
    "Jan","Feb","Mar","Apr","May","Jun","Jul","Aug","Sep","Oct","Nov","Dec"
};

char *asctime(const struct tm *tm)
{
    static char buf[32];
    if (!tm) {
        buf[0] = 0;
        return buf;
    }
    snprintf(buf, sizeof buf, "%s %s%3d %02d:%02d:%02d %d\n",
             wday_name[tm->tm_wday % 7], mon_name[tm->tm_mon % 12],
             tm->tm_mday, tm->tm_hour, tm->tm_min, tm->tm_sec,
             tm->tm_year + 1900);
    return buf;
}

char *ctime(const time_t *t)
{
    struct tm tm;
    if (!t || !gmtime_r(t, &tm))
        return NULL;
    return asctime(&tm);
}

/* Monis: localtime/localtime_r use the zone chosen in Settings (kernel zone table, WP-223). */
struct tm *localtime_r(const time_t *t, struct tm *out)
{
    time_t shifted = *t + tz_offset((int)tz_call(TZ_GET, 0), (int64_t)*t);
    return gmtime_r(&shifted, out);
}

struct tm *localtime(const time_t *t)
{
    static struct tm tmbuf;
    return localtime_r(t, &tmbuf);
}

/* Monis: minimal strftime -- only the conversion specifiers actually used
 * by vendored third-party code (NetSurf directory listings: "%a %d %b %Y"
 * and "%H:%M") plus a handful of other common ones are implemented. */
size_t strftime(char *s, size_t max, const char *format, const struct tm *tm)
{
    char tmp[64];
    size_t out = 0;

    if (!s || !max || !format || !tm)
        return 0;

#define PUT(str) do { \
        size_t l = strlen(str); \
        if (out + l >= max) return 0; \
        memcpy(s + out, (str), l); \
        out += l; \
    } while (0)

    for (const char *p = format; *p; p++) {
        if (*p != '%') {
            if (out + 1 >= max)
                return 0;
            s[out++] = *p;
            continue;
        }
        p++;
        if (!*p)
            break;
        switch (*p) {
        case 'a': PUT(wday_name[tm->tm_wday % 7]); break;
        case 'b': PUT(mon_name[tm->tm_mon % 12]); break;
        case 'd': snprintf(tmp, sizeof tmp, "%02d", tm->tm_mday); PUT(tmp); break;
        case 'e': snprintf(tmp, sizeof tmp, "%2d", tm->tm_mday); PUT(tmp); break;
        case 'H': snprintf(tmp, sizeof tmp, "%02d", tm->tm_hour); PUT(tmp); break;
        case 'M': snprintf(tmp, sizeof tmp, "%02d", tm->tm_min); PUT(tmp); break;
        case 'S': snprintf(tmp, sizeof tmp, "%02d", tm->tm_sec); PUT(tmp); break;
        case 'm': snprintf(tmp, sizeof tmp, "%02d", tm->tm_mon + 1); PUT(tmp); break;
        case 'Y': snprintf(tmp, sizeof tmp, "%d", tm->tm_year + 1900); PUT(tmp); break;
        case 'y': snprintf(tmp, sizeof tmp, "%02d", (tm->tm_year + 1900) % 100); PUT(tmp); break;
        case '%': PUT("%"); break;
        default:
            /* unsupported specifier: emit literally so callers notice */
            if (out + 2 >= max) return 0;
            s[out++] = '%';
            s[out++] = *p;
            break;
        }
    }
#undef PUT

    if (out >= max)
        return 0;
    s[out] = '\0';
    return out;
}

/* Monis: mktime -- inverse of gmtime (UTC only; tm_isdst ignored). Also
 * normalizes *tm to canonical form, as POSIX mktime does. */
time_t mktime(struct tm *tm)
{
    if (!tm)
        return (time_t)-1;

    long long year = tm->tm_year + 1900;
    long long days = 0;

    if (year >= 1970) {
        for (long long y = 1970; y < year; y++)
            days += is_leap(y) ? 366 : 365;
    } else {
        for (long long y = year; y < 1970; y++)
            days -= is_leap(y) ? 366 : 365;
    }

    int mon = tm->tm_mon;
    long long y = year;
    while (mon < 0) { mon += 12; y--; }
    while (mon >= 12) { mon -= 12; y++; }
    if (y != year) {
        /* recompute days for the normalized year if tm_mon overflowed */
        days = 0;
        if (y >= 1970) {
            for (long long yy = 1970; yy < y; yy++)
                days += is_leap(yy) ? 366 : 365;
        } else {
            for (long long yy = y; yy < 1970; yy++)
                days -= is_leap(yy) ? 366 : 365;
        }
    }

    int leap = is_leap(y);
    for (int m = 0; m < mon; m++)
        days += mdays[leap][m];
    days += tm->tm_mday - 1;

    time_t t = (time_t)(days * 86400LL + tm->tm_hour * 3600LL +
                         tm->tm_min * 60LL + tm->tm_sec);

    /* normalize the caller's struct, as POSIX mktime does */
    gmtime_r(&t, tm);

    return t;
}
