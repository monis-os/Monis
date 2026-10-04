#pragma once
/* AF_UNIX sockets (kernel/net/unix.c, WP-203 step 3). */
#include "types.h"

struct file;
struct inode;

struct uiov {
    uint64_t base;
    uint64_t len;
};

#define S_ISSOCK_K(m) (((m) & 0170000) == 0140000)

bool unix_is(struct file *f);
int unix_socket(int type, int flags, struct file **out);
int unix_socketpair(int type, int flags, struct file **a, struct file **b);
int unix_bind(struct file *f, const char *path);
int unix_listen(struct file *f, int backlog);
int unix_connect(struct file *f, struct inode *target);
int unix_accept(struct file *f, int flags, struct file **out);
ssize_t unix_send(struct file *f, const struct uiov *iov, int iovcnt, struct file **fds, int nfds, int flags);
ssize_t unix_recv(struct file *f, const struct uiov *iov, int iovcnt, int flags, struct file **fds, int *nfds, int *pid, int *msg_flags);
int unix_shutdown(struct file *f, int how);
int unix_getname(struct file *f, bool peer, char *path, size_t n);
int unix_peercred(struct file *f, int *pid);
void unix_set_passcred(struct file *f, bool on);
bool unix_get_passcred(struct file *f);
int unix_type(struct file *f);
size_t unix_nread(struct file *f);
