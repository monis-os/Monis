#pragma once
/* WP-203 additions to the Linux personality: see linux_ext.c. */
#include "types.h"

struct regs;
struct file;
struct inode;

int lx_fcntl_ext(struct file *f, uint64_t cmd, uint64_t arg);
int64_t lx_mremap(uint64_t old, uint64_t oldlen, uint64_t newlen, uint64_t flags, uint64_t newaddr);
struct stat;
struct linux_stat;
void stat_to_linux(const struct stat *m, struct linux_stat *l);
struct inode *lx_lookup_nf(const char *path, int *err);
struct inode *lx_proc_lookup(const char *path, int *err);
struct file *lx_proc_open(const char *path, int flags, int *err);
bool lx_fs_syscall(struct regs *r, int64_t *ret);
bool lx_mem_syscall(struct regs *r, int64_t *ret);
bool lx_sock_syscall(struct regs *r, int64_t *ret);
int64_t lx_inet_socket(uint64_t type, uint64_t proto);                 /* WP-208: AF_INET */
bool lx_inet_call(struct regs *r, struct file *f, int64_t *ret);
int64_t lx_inet_ioctl(struct file *f, uint64_t req, uint64_t arg);
bool lx_ext_syscall(struct regs *r, int64_t *ret);      /* true: handled, *ret is the result */

/* helpers exported from linux_syscall.c / linux_ext.c */
int lx_copy_path(char *dst, uint64_t src);
int lx_copy_path_at(int64_t dirfd, char *dst, uint64_t src);
struct file *lx_getf(uint64_t fd);
struct inode *lx_lookup(const char *path, int *err);
struct file *lx_open(const char *path, int flags, int *err);
bool lx_ok(uint64_t p, uint64_t n, bool write);
int lx_install_fd(struct file *f, bool cloexec);        /* takes the file: closes it on failure */

/* linux_pty.c (WP-204) */
struct file *pty_open(const char *path, int flags, int *err);  /* NULL: not a pty path */
bool pty_is(const struct file *f);
int64_t pty_ioctl(struct file *f, uint64_t req, uint64_t arg);

/* linux_snd.c (WP-228): ALSA PCM emulation */
struct file *snd_open(const char *path, int flags, int *err);  /* NULL with *err == 0: not an ALSA path */
bool snd_is(const struct file *f);
int64_t snd_ioctl(struct file *f, uint64_t req, uint64_t arg);

/* DRM /dev/dri/card0 foundation (linux_ext.c) */
void dri_dev_init(void);
struct file *dri_open(const char *path, int flags, int *err);
bool dri_is(const struct file *f);
int64_t dri_ioctl(struct file *f, uint64_t req, uint64_t arg);
