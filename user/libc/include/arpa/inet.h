#ifndef _ARPA_INET_H
#define _ARPA_INET_H

#include <stdint.h>

/* Monis: struct in_addr, for third-party code that expects the standard
 * BSD sockets type (Monis's own inet_aton()/inet_addr() below predate this
 * and use a plain uint32_t* instead; both are layout-compatible). */
struct in_addr {
    uint32_t s_addr;
};

/* All addresses are in network byte order. */
uint32_t inet_addr(const char *cp);
/* Monis: `out` is declared void* (not uint32_t*) so both Monis's own
 * uint32_t*-based callers and third-party code passing a struct in_addr*
 * (same 4-byte layout) can call this without a pointer-type mismatch --
 * newer GCC treats -Wincompatible-pointer-types as a hard error, which -w
 * does not suppress. */
int inet_aton(const char *cp, void *out);
char *inet_ntoa(uint32_t addr);

#define AF_INET 2

/* Returns 1 on success, 0 if src does not parse, -1/EAFNOSUPPORT if af isn't
 * AF_INET. dst receives a 4-byte big-endian address. */
int inet_pton(int af, const char *src, void *dst);

#endif
