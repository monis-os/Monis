#ifndef _SYS_TIME_H
#define _SYS_TIME_H

#include <sys/types.h>

struct timeval {
    time_t tv_sec;
    long   tv_usec;
};

/* Implemented in terms of Monis's clock_gettime (see <time.h>); there is no
 * gettimeofday syscall. tz is accepted for source compatibility and ignored. */
int gettimeofday(struct timeval *tv, void *tz);

#define timerisset(tvp)   ((tvp)->tv_sec || (tvp)->tv_usec)
#define timerclear(tvp)   ((tvp)->tv_sec = (tvp)->tv_usec = 0)
#define timercmp(a, b, CMP) \
    (((a)->tv_sec == (b)->tv_sec) ? \
     ((a)->tv_usec CMP (b)->tv_usec) : \
     ((a)->tv_sec CMP (b)->tv_sec))

#define timeradd(a, b, res)                              \
    do {                                                  \
        (res)->tv_sec  = (a)->tv_sec  + (b)->tv_sec;       \
        (res)->tv_usec = (a)->tv_usec + (b)->tv_usec;      \
        if ((res)->tv_usec >= 1000000) {                   \
            (res)->tv_sec++;                               \
            (res)->tv_usec -= 1000000;                     \
        }                                                  \
    } while (0)

#define timersub(a, b, res)                              \
    do {                                                  \
        (res)->tv_sec  = (a)->tv_sec  - (b)->tv_sec;       \
        (res)->tv_usec = (a)->tv_usec - (b)->tv_usec;      \
        if ((res)->tv_usec < 0) {                          \
            (res)->tv_sec--;                               \
            (res)->tv_usec += 1000000;                     \
        }                                                  \
    } while (0)

#endif
