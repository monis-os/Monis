#ifndef _LINUXKPI_KTIME_H
#define _LINUXKPI_KTIME_H
#include <linux/jiffies.h>
#define NSEC_PER_SEC  1000000000L
#define NSEC_PER_MSEC 1000000L
#define USEC_PER_MSEC 1000L
#define MSEC_PER_SEC  1000L
static inline ktime_t ktime_set(const s64 secs, const unsigned long nsecs) {
    return (ktime_t)(secs * NSEC_PER_SEC + (s64)nsecs);
}
static inline s64 ktime_to_ns(const ktime_t kt) { return (s64)kt; }
static inline ktime_t ktime_get_real(void) { return ktime_get_ns(); }
#endif
