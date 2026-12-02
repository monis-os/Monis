#ifndef _LINUXKPI_PTP_H
#define _LINUXKPI_PTP_H
#include <linux/types.h>
#include <linux/time.h>
struct module;
struct device;
struct ptp_clock { int dummy; };
struct ptp_clock_info {
    struct module *owner;
    char name[16];
    s32 max_adj;
    int (*adjfine)(struct ptp_clock_info *ptp, long scaled_ppm);
    int (*adjtime)(struct ptp_clock_info *ptp, s64 delta);
    int (*getcrosststamp)(struct ptp_clock_info *ptp, struct system_device_crosststamp *cts);
    int (*gettime64)(struct ptp_clock_info *ptp, struct timespec64 *ts);
    int (*settime64)(struct ptp_clock_info *ptp, const struct timespec64 *ts);
};
static inline struct ptp_clock *ptp_clock_register(struct ptp_clock_info *info, struct device *parent) {
    (void)info; (void)parent; return NULL;
}
static inline void ptp_clock_unregister(struct ptp_clock *ptp) { (void)ptp; }
static inline int ptp_clock_index(struct ptp_clock *ptp) { (void)ptp; return 0; }
#endif
