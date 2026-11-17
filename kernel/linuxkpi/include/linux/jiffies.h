#ifndef _LINUXKPI_JIFFIES_H
#define _LINUXKPI_JIFFIES_H

#include <linux/types.h>

#define HZ 1000UL

unsigned long lkpi_jiffies(void);
#define jiffies lkpi_jiffies()

static inline unsigned long msecs_to_jiffies(const unsigned int m) { return m; }
static inline unsigned int jiffies_to_msecs(const unsigned long j) { return (unsigned int)j; }
static inline unsigned long usecs_to_jiffies(const unsigned int u) { return (u + 999) / 1000; }
static inline unsigned long round_jiffies(unsigned long j) { return j; }
static inline unsigned long round_jiffies_up(unsigned long j) { return j; }
static inline unsigned long round_jiffies_relative(unsigned long j) { return j; }

#define time_after(a, b)      ((long)((b) - (a)) < 0)
#define time_before(a, b)     time_after(b, a)
#define time_after_eq(a, b)   ((long)((a) - (b)) >= 0)
#define time_before_eq(a, b)  time_after_eq(b, a)
#define time_is_before_jiffies(a) time_after(jiffies, a)
#define time_is_after_jiffies(a)  time_before(jiffies, a)

static inline u64 ktime_get_boottime_ns(void) { return (u64)jiffies * 1000000ULL; }
static inline u64 ktime_get_ns(void) { return (u64)jiffies * 1000000ULL; }
static inline u64 ktime_get_real_seconds(void) { return (u64)jiffies / 1000ULL; }
static inline s64 ktime_ms_delta(ktime_t later, ktime_t earlier) { return (s64)(later - earlier) / 1000000LL; }
static inline ktime_t ktime_get(void) { return (ktime_t)ktime_get_ns(); }
static inline ktime_t ktime_get_boottime(void) { return (ktime_t)ktime_get_boottime_ns(); }

#endif /* _LINUXKPI_JIFFIES_H */
