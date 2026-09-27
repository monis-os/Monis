#ifndef _NETDB_H
#define _NETDB_H

#include <stdint.h>

/* Resolves a hostname (or dotted-quad literal) to an IPv4 address in
 * network byte order. Returns 0 on success, or a negative errno
 * (e.g. -ENOENT for NXDOMAIN, -ETIMEDOUT if the DNS server never answers). */
int resolve_host(const char *name, uint32_t *addr);

#endif
