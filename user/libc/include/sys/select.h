#ifndef _SYS_SELECT_H
#define _SYS_SELECT_H

#include <sys/types.h>
#include <sys/time.h>

#define FD_SETSIZE 64

typedef struct {
    unsigned long fds_bits[(FD_SETSIZE + (8 * sizeof(unsigned long)) - 1)
                           / (8 * sizeof(unsigned long))];
} fd_set;

#define _FD_WORD(fd)  ((fd) / (8 * (int)sizeof(unsigned long)))
#define _FD_BIT(fd)   (1UL << ((fd) % (8 * (int)sizeof(unsigned long))))

#define FD_ZERO(set) \
    do { for (unsigned _i = 0; _i < sizeof((set)->fds_bits) / sizeof(unsigned long); _i++) \
             (set)->fds_bits[_i] = 0; } while (0)
#define FD_SET(fd, set)   ((set)->fds_bits[_FD_WORD(fd)] |=  _FD_BIT(fd))
#define FD_CLR(fd, set)   ((set)->fds_bits[_FD_WORD(fd)] &= ~_FD_BIT(fd))
#define FD_ISSET(fd, set) (((set)->fds_bits[_FD_WORD(fd)] & _FD_BIT(fd)) != 0)

/*
 * Monis has no select() syscall. This implementation only supports the
 * degenerate "sleep for a timeout" use (all three fd_sets NULL or empty),
 * which is what a bare timeout/poll-delay caller needs; it is done with
 * the msleep() syscall wrapper (see user/libc/syscalls.c). Any real fd
 * readiness request (a non-empty set) is not supported: it fails with
 * errno = ENOSYS rather than silently mis-reporting readiness.
 */
int select(int nfds, fd_set *readfds, fd_set *writefds, fd_set *exceptfds,
           struct timeval *timeout);

#endif
