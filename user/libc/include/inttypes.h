/* Minimal <inttypes.h>: Monis's third-party code (netsurf libs) only needs
 * this header to exist and pull in the fixed-width integer types; none of
 * the vendored code uses the PRI-family or SCN-family format macros. */
#ifndef _INTTYPES_H
#define _INTTYPES_H

#include <stdint.h>

typedef int64_t  intmax_t;
typedef uint64_t uintmax_t;

/* Monis: the PRI*64/PRI*PTR format macros. On this x86_64 freestanding
 * GCC target (__INT64_TYPE__/__INTPTR_TYPE__ == "long int"), int64_t,
 * uint64_t, intptr_t and uintptr_t are all `long`-based, so the plain
 * `l` length modifier applies throughout (not `ll`). Vendored third-party
 * code (NetSurf) prints fixed-width values with these. */
#define PRId64  "ld"
#define PRIi64  "li"
#define PRIu64  "lu"
#define PRIx64  "lx"
#define PRIX64  "lX"
#define PRIo64  "lo"

/* Monis (WP-181): NetSurf 3.11's libdom (html_element.c) prints fixed-width
 * 32-bit values with these. int32_t/uint32_t are plain `int`-based on this
 * target, so the unmodified conversion applies. */
#define PRId32  "d"
#define PRIi32  "i"
#define PRIu32  "u"
#define PRIx32  "x"
#define PRIX32  "X"
#define PRIo32  "o"

/* Monis (WP-181): utils/nsoption.c scans 32-bit hex values (e.g. colours)
 * with this. int32_t/uint32_t are plain `int`-based, so no length modifier. */
#define SCNx32  "x"

#define PRIdPTR "ld"
#define PRIiPTR "li"
#define PRIuPTR "lu"
#define PRIxPTR "lx"
#define PRIXPTR "lX"
#define PRIoPTR "lo"

#endif
