#ifndef _LINUXKPI_TIME_H
#define _LINUXKPI_TIME_H
#include <linux/ktime.h>
#define CLOCK_REALTIME  0
#define CLOCK_MONOTONIC 1
#define CLOCK_BOOTTIME  7
struct timespec64 { time64_t tv_sec; long tv_nsec; };
struct system_device_crosststamp { ktime_t device; ktime_t sys_realtime; ktime_t sys_monoraw; };
static inline struct timespec64 ns_to_timespec64(s64 nsec) {
    struct timespec64 ts;
    ts.tv_sec = nsec / NSEC_PER_SEC;
    ts.tv_nsec = (long)(nsec % NSEC_PER_SEC);
    if (ts.tv_nsec < 0) { ts.tv_sec--; ts.tv_nsec += NSEC_PER_SEC; }
    return ts;
}
#endif
