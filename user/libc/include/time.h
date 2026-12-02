#ifndef _TIME_H
#define _TIME_H

#include <sys/types.h>
#include <stddef.h>

typedef int clockid_t;

#define CLOCK_REALTIME  0
#define CLOCK_MONOTONIC 1

struct timespec {
    time_t tv_sec;
    long   tv_nsec;
};

struct tm {
    int tm_sec;
    int tm_min;
    int tm_hour;
    int tm_mday;
    int tm_mon;
    int tm_year;
    int tm_wday;
    int tm_yday;
    int tm_isdst;
};

time_t time(time_t *t);
int clock_gettime(clockid_t clk_id, struct timespec *tp);

struct tm *gmtime(const time_t *t);
struct tm *gmtime_r(const time_t *t, struct tm *out);
char *asctime(const struct tm *tm);
char *ctime(const time_t *t);

/* Monis: Monis has no timezone database, so "local time" is treated as
 * UTC (same as gmtime/gmtime_r). */
struct tm *localtime(const time_t *t);
struct tm *localtime_r(const time_t *t, struct tm *out);

/* Monis: inverse of gmtime -- also UTC-only (tm_isdst is ignored). */
time_t mktime(struct tm *tm);

size_t strftime(char *s, size_t max, const char *format, const struct tm *tm);

#endif
