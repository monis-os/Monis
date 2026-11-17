#ifndef _LINUXKPI_MODULE_H
#define _LINUXKPI_MODULE_H

#include <linux/types.h>
#include <linux/kernel.h>

#ifndef KBUILD_MODNAME
#define KBUILD_MODNAME "iwlwifi"
#endif

struct module { int unused; };
struct kernel_param { const char *name; };
struct kernel_param_ops {
    unsigned int flags;
    int (*set)(const char *val, const struct kernel_param *kp);
    int (*get)(char *buffer, const struct kernel_param *kp);
    void (*free)(void *arg);
};
#define module_param_cb(name, ops, arg, perm)
#define THIS_MODULE ((struct module *)0)

#define MODULE_DESCRIPTION(x)
#define MODULE_AUTHOR(x)
#define MODULE_LICENSE(x)
#define MODULE_FIRMWARE(x)
#define MODULE_ALIAS(x)
#define MODULE_DEVICE_TABLE(type, name)
#define module_param_named(name, value, type, perm)
#define module_param(name, type, perm)
#define MODULE_PARM_DESC(parm, desc)
#define EXPORT_SYMBOL(sym)
#define EXPORT_SYMBOL_GPL(sym)
#define EXPORT_SYMBOL_NS_GPL(sym, ns)
#define MODULE_IMPORT_NS(ns)
#define module_init(fn) \
    static int (* const __lkpi_init_##fn)(void) \
    __attribute__((used, section(".lkpi_init"))) = (fn)
#define module_exit(fn)

static inline bool try_module_get(struct module *m) { (void)m; return true; }
static inline void module_put(struct module *m) { (void)m; }
#define request_module(fmt, ...) (0)

#endif /* _LINUXKPI_MODULE_H */
