#pragma once
#include "types.h"
#include <monis/abi.h>

struct file;

struct dev_ops {
    ssize_t (*read)(struct file *f, void *buf, size_t n);
    ssize_t (*write)(struct file *f, const void *buf, size_t n);
    int (*ioctl)(struct file *f, uint64_t req, uint64_t arg);
};

/* ramfs inode: the whole file system lives in memory */
struct inode {
    uint32_t ino;
    uint32_t mode;                     /* S_IFREG / S_IFDIR / S_IFCHR */
    char name[NAME_MAX + 1];
    struct inode *parent;
    struct inode *children;            /* directories: sorted by name */
    struct inode *next;                /* sibling */
    uint8_t *data;                     /* regular files */
    uint64_t size, cap;
    const struct dev_ops *dev;         /* character devices */
    uint64_t mtime;
    int open_count;
    bool unlinked;
};

struct pipe;
struct socket;

struct file {
    struct inode *ino;                 /* NULL for pipes and sockets */
    struct pipe *pipe;
    struct socket *sock;
    bool pipe_write;
    uint64_t off;
    int flags;
    int refs;
};

/* vfs.c */
void vfs_init(void);
struct inode *vfs_root(void);
struct inode *vfs_lookup(const char *path, int *err);
struct inode *vfs_create(const char *path, uint32_t mode, const struct dev_ops *dev, int *err);
int vfs_mkdir(const char *path);
int vfs_mkdir_p(const char *path);
int vfs_unlink(const char *path);
int vfs_rename(const char *oldpath, const char *newpath);
int vfs_write_file(const char *path, const void *data, size_t n);
struct file *vfs_open(const char *path, int flags, int *err);
ssize_t vfs_read(struct file *f, void *buf, size_t n);
ssize_t vfs_write(struct file *f, const void *buf, size_t n);
int vfs_readdir(struct file *f, struct dirent *d);
int64_t vfs_seek(struct file *f, int64_t off, int whence);
void vfs_stat(const struct inode *ino, struct stat *st);
int vfs_getpath(const struct inode *ino, char *buf, size_t n);
void vfs_counts(uint32_t *files, uint32_t *dirs, uint64_t *bytes);
uint64_t vfs_generation(void);              /* bumps on every change */
struct file *file_dup(struct file *f);
void file_close(struct file *f);
void vfs_iref(struct inode *i);    /* extra reference on an inode (e.g. a file-backed mmap) */
void vfs_iput(struct inode *i);    /* drop it; frees the inode if unlinked and now unreferenced */

/* pipe.c */
int pipe_create(struct file **rd, struct file **wr);
ssize_t pipe_read(struct pipe *p, void *buf, size_t n);
ssize_t pipe_write(struct pipe *p, const void *buf, size_t n);
void pipe_close(struct pipe *p, bool write_end);
size_t pipe_avail(struct pipe *p);

/* dev.c: /dev/tty, /dev/null, /dev/zero, /dev/random, /dev/kmsg */
void dev_init(void);

/* initrd.c: unpack a ustar archive into the ramfs */
void initrd_load(const void *data, size_t len, uint32_t *nfiles, uint32_t *ndirs);
