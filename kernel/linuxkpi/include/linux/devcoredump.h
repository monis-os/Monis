#ifndef _LINUXKPI_DEVCOREDUMP_H
#define _LINUXKPI_DEVCOREDUMP_H
#include <linux/device.h>
static inline void dev_coredumpm(struct device *dev, void *owner, void *data, size_t datalen, gfp_t gfp,
                                 ssize_t (*read)(char *buffer, loff_t offset, size_t count, void *data, size_t datalen),
                                 void (*free)(void *data)) {
    (void)dev; (void)owner; (void)datalen; (void)gfp; (void)read;
    if (free) free(data);
}
static inline void dev_coredumpv(struct device *dev, void *data, size_t datalen, gfp_t gfp) {
    (void)dev; (void)datalen; (void)gfp; kfree(data);
}
static inline void dev_coredumpsg(struct device *dev, void *table, size_t datalen, gfp_t gfp) {
    (void)dev; (void)table; (void)datalen; (void)gfp;
}
#endif
