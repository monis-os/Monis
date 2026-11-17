#ifndef _LINUXKPI_TIMEKEEPING_H
#define _LINUXKPI_TIMEKEEPING_H
#include <linux/time.h>
static inline void ktime_get_ts64(struct timespec64 *ts) { ts->tv_sec = 0; ts->tv_nsec = 0; }
static inline void ktime_get_real_ts64(struct timespec64 *ts) { ts->tv_sec = 0; ts->tv_nsec = 0; }
#endif
