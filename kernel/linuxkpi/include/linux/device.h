#ifndef _LINUXKPI_DEVICE_H
#define _LINUXKPI_DEVICE_H

#include <linux/types.h>
#include <linux/kernel.h>
#include <linux/slab.h>
#include <linux/mutex.h>

struct bus_type {
    const char *name;
};

struct kobject {
    int dummy;
};

enum kobject_action {
    KOBJ_ADD,
    KOBJ_REMOVE,
    KOBJ_CHANGE,
    KOBJ_MOVE,
    KOBJ_ONLINE,
    KOBJ_OFFLINE,
};

static inline int kobject_uevent_env(struct kobject *kobj, enum kobject_action action, char *envp[]) {
    (void)kobj; (void)action; (void)envp;
    return 0;
}

struct device {
    const char *name;
    const struct bus_type *bus;
    struct kobject kobj;
    void *driver_data;
    struct device *parent;
    u64 dma_mask;
};

static inline const char *dev_name(const struct device *dev) {
    return (dev && dev->name) ? dev->name : "iwlwifi";
}
static inline void *dev_get_drvdata(const struct device *dev) {
    return dev ? dev->driver_data : NULL;
}
static inline void dev_set_drvdata(struct device *dev, void *data) {
    if (dev) dev->driver_data = data;
}

static inline void *devm_kmalloc(struct device *dev, size_t size, gfp_t gfp) {
    (void)dev;
    return lkpi_kmalloc(size, gfp);
}
static inline void *devm_kzalloc(struct device *dev, size_t size, gfp_t gfp) {
    (void)dev;
    return lkpi_kzalloc(size, gfp);
}
static inline void *devm_kcalloc(struct device *dev, size_t n, size_t size, gfp_t gfp) {
    (void)dev;
    return lkpi_kzalloc(n * size, gfp);
}
static inline void devm_kfree(struct device *dev, const void *p) {
    (void)dev;
    lkpi_kfree(p);
}
#define devm_kasprintf(dev, gfp, fmt, ...) ((void)(dev), lkpi_kasprintf(gfp, fmt, ##__VA_ARGS__))

#define dev_crit(dev, fmt, ...)   lkpi_printk("%s: " fmt, dev_name(dev), ##__VA_ARGS__)
#define dev_err(dev, fmt, ...)    lkpi_printk("%s: " fmt, dev_name(dev), ##__VA_ARGS__)
#define dev_warn(dev, fmt, ...)   lkpi_printk("%s: " fmt, dev_name(dev), ##__VA_ARGS__)
#define dev_notice(dev, fmt, ...) lkpi_printk("%s: " fmt, dev_name(dev), ##__VA_ARGS__)
#define dev_info(dev, fmt, ...)   lkpi_printk("%s: " fmt, dev_name(dev), ##__VA_ARGS__)
#define dev_dbg(dev, fmt, ...)    do {} while (0)
#define dev_err_ratelimited(dev, fmt, ...)  dev_err(dev, fmt, ##__VA_ARGS__)
#define dev_warn_ratelimited(dev, fmt, ...) dev_warn(dev, fmt, ##__VA_ARGS__)

static inline void device_release_driver(struct device *dev) { (void)dev; }
static inline int device_reprobe(struct device *dev) { (void)dev; return 0; }
static inline void put_device(struct device *dev) { (void)dev; }
static inline struct device *get_device(struct device *dev) { return dev; }

#endif /* _LINUXKPI_DEVICE_H */
