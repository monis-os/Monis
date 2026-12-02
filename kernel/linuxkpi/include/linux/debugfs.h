#ifndef _LINUXKPI_DEBUGFS_H
#define _LINUXKPI_DEBUGFS_H
#include <linux/types.h>
struct dentry { int dummy; };
struct file_operations { int dummy; };
struct debugfs_blob_wrapper {
    void *data;
    unsigned long size;
};
static inline struct dentry *debugfs_create_dir(const char *name, struct dentry *parent) { (void)name; (void)parent; return NULL; }
static inline struct dentry *debugfs_create_file(const char *name, u16 mode, struct dentry *parent, void *data, const struct file_operations *fops) {
    (void)name; (void)mode; (void)parent; (void)data; (void)fops; return NULL;
}
static inline void debugfs_remove(struct dentry *dentry) { (void)dentry; }
static inline void debugfs_remove_recursive(struct dentry *dentry) { (void)dentry; }
#endif
