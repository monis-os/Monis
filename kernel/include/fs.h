#pragma once
#include "types.h"
#include <monis/abi.h>

struct file;

/* poll readiness bits (Linux numbering) */
#define K_POLLIN    0x001
#define K_POLLPRI   0x002
#define K_POLLOUT   0x004
#define K_POLLERR   0x008
#define K_POLLHUP   0x010
#define K_POLLNVAL  0x020
#define K_POLLRDHUP 0x2000

#ifndef S_IFLNK
#define S_IFLNK     0120000
#endif
#ifndef S_ISLNK
#define S_ISLNK(m)  (((m) & S_IFMT) == S_IFLNK)
#endif
#ifndef DT_LNK
#define DT_LNK      10
#endif
#define K_ELOOP     40

struct dev_ops {
    ssize_t (*read)(struct file *f, void *buf, size_t n);
    ssize_t (*write)(struct file *f, const void *buf, size_t n);
    int (*ioctl)(struct file *f, uint64_t req, uint64_t arg);
    uint32_t (*poll)(struct file *f);
};

struct shm;

/* Generic "special file" operations: eventfd, timerfd, epoll, AF_UNIX
 * sockets, memfd. A struct file with ->fops set is dispatched through these
 * by vfs_read/vfs_write/file_poll/file_close (WP-203). */
struct fops {
    ssize_t (*read)(struct file *f, void *buf, size_t n);
    ssize_t (*write)(struct file *f, const void *buf, size_t n);
    uint32_t (*poll)(struct file *f);            /* NULL: always IN|OUT */
    void (*release)(struct file *f);
    uint32_t mode;                                /* S_IF* type for fstat */
    uint64_t (*size)(struct file *f);            /* non-NULL: seekable, this is the size */
    struct shm *(*get_shm)(struct file *f);      /* non-NULL: MAP_SHARED backing object */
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
    struct shm *shm;                   /* /dev/shm files: contents live in a shared memory object */
    bool shmdir;                       /* directory whose new regular files get a shm object */
    void *usk;                         /* S_IFSOCK inode: the listening AF_UNIX socket */
    uint64_t mtime;
    int open_count;
    bool unlinked;
    uint32_t pc_pages;                 /* page-cache pages held for this inode (WP-213) */
    const struct lazy_src *lz;         /* read-only payload file: data lives at lz_off in the source (WP-216) */
    uint64_t lz_off;
    uint64_t ra_next;                  /* WP-226: page index where the last readahead window ended */
    uint32_t ra_win;                   /* ... and its size in pages (grows on sequential misses) */
};

/* WP-216: file contents that stay on a slow medium (a boot module in memory, or a payload
 * partition on the boot stick) until first touched. read() returns 0 or -errno and fills
 * exactly n bytes at byte offset `off` of the source. */
struct lazy_src {
    int (*read)(const struct lazy_src *s, uint64_t off, void *buf, size_t n);
    /* WP-226 (optional): whole pages at a 512-byte aligned offset, straight into physical frames. */
    int (*read_pages)(const struct lazy_src *s, uint64_t off, const uint64_t *frames, size_t npages);
};

struct pipe;
struct socket;

struct file {
    struct inode *ino;                 /* NULL for pipes and sockets */
    struct pipe *pipe;
    struct socket *sock;
    const struct fops *fops;           /* special file (eventfd, epoll, unix socket, memfd...) */
    void *priv;                        /* fops private data */
    bool pipe_write;
    uint64_t off;
    int flags;
    int refs;
};

/* vfs.c */
void vfs_init(void);
struct inode *vfs_root(void);
struct inode *vfs_lookup(const char *path, int *err);
struct inode *vfs_lookup_nofollow(const char *path, int *err);
int vfs_symlink(const char *target, const char *linkpath);
int vfs_readlink(const struct inode *i, char *buf, size_t n);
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
int vfs_truncate(struct inode *i, uint64_t size);
void vfs_iref(struct inode *i);    /* extra reference on an inode (e.g. a file-backed mmap) */
void vfs_iput(struct inode *i);    /* drop it; frees the inode if unlinked and now unreferenced */

ssize_t inode_read_at(struct inode *i, uint64_t off, void *buf, size_t n);  /* regular-file bytes, lazy or resident */
int inode_materialize(struct inode *i);    /* pull a lazy file fully into RAM (exec, write, shared mmap) */

/* payload.c (WP-216): the read-only Firefox/CJK payload image */
bool payload_mount(void);
bool payload_present(void);
void payload_bench(uint32_t mib);          /* WP-226 */

/* pipe.c */
int pipe_create(struct file **rd, struct file **wr);
ssize_t pipe_read(struct pipe *p, void *buf, size_t n, bool nonblock);
ssize_t pipe_write(struct pipe *p, const void *buf, size_t n, bool nonblock);
void pipe_close(struct pipe *p, bool write_end);
size_t pipe_avail(struct pipe *p);
uint32_t pipe_poll(struct pipe *p, bool write_end);
struct task;
bool pipe_rw_fast(struct task *t, int fd, uint64_t ubuf, size_t n, bool is_write, ssize_t *ret_out);
extern volatile uint32_t poll_sleepers;

/* poll.c: readiness core (WP-203). file_poll() reports a file's current
 * readiness; waiters sleep on poll_chan, which wakeup() of ANY channel also
 * wakes, so every state change that already wakes a reader also re-checks the
 * pollers. */
uint32_t file_poll(struct file *f);
int poll_block(uint64_t deadline);          /* 0 woke, 1 timed out, <0 -EINTR */
void timerfd_tick(uint64_t now_ms);
extern const struct fops eventfd_fops, timerfd_fops, epoll_fops;
int eventfd_make(unsigned initval, int flags, struct file **out);
int timerfd_make(int clock, int flags, struct file **out);
int timerfd_settime(struct file *f, int flags, uint64_t nv_value_ms, uint64_t nv_interval_ms, uint64_t *old_value_ms, uint64_t *old_interval_ms);
int timerfd_get(struct file *f, uint64_t *value_ms, uint64_t *interval_ms);
int epoll_make(int flags, struct file **out);
int epoll_ctl_op(struct file *ep, int op, int fd, struct file *target, uint32_t events, uint64_t data);
int epoll_wait_op(struct file *ep, void *out, int max, int64_t timeout_ms);

/* dev.c: /dev/tty, /dev/null, /dev/zero, /dev/random, /dev/kmsg */
void dev_init(void);

/* initrd.c: unpack a ustar archive into the ramfs */
void initrd_load(const void *data, size_t len, uint64_t phys, uint32_t *nfiles, uint32_t *ndirs);
