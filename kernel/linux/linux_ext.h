#pragma once
/* WP-203 additions to the Linux personality: see linux_ext.c. */
#include "types.h"

struct regs;
struct file;
struct inode;

bool lx_sock_syscall(struct regs *r, int64_t *ret);
bool lx_ext_syscall(struct regs *r, int64_t *ret);      /* true: handled, *ret is the result */

/* helpers exported from linux_syscall.c / linux_ext.c */
int lx_copy_path(char *dst, uint64_t src);
struct file *lx_getf(uint64_t fd);
struct inode *lx_lookup(const char *path, int *err);
struct file *lx_open(const char *path, int flags, int *err);
bool lx_ok(uint64_t p, uint64_t n, bool write);
int lx_install_fd(struct file *f, bool cloexec);        /* takes the file: closes it on failure */
