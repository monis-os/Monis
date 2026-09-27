#ifndef _SYS_SOCKET_H
#define _SYS_SOCKET_H

#include <stdint.h>
#include <sys/types.h>
#include <monis/abi.h>

typedef uint32_t socklen_t;

int socket(int domain, int type, int protocol);
int connect(int fd, const struct sockaddr_in *addr, socklen_t len);
int bind(int fd, const struct sockaddr_in *addr, socklen_t len);
ssize_t sendto(int fd, const void *buf, size_t n, int flags, const struct sockaddr_in *addr);
ssize_t recvfrom(int fd, void *buf, size_t n, int flags, struct sockaddr_in *addr);
ssize_t send(int fd, const void *buf, size_t n, int flags);
ssize_t recv(int fd, void *buf, size_t n, int flags);
int sockopt(int fd, int opt, uint64_t value);

#endif
