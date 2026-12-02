#ifndef _LINUXKPI_UUID_H
#define _LINUXKPI_UUID_H
#include <linux/types.h>
typedef struct { u8 b[16]; } guid_t;
typedef struct { u8 b[16]; } uuid_t;
#define GUID_INIT(a, b, c, d0, d1, d2, d3, d4, d5, d6, d7) \
    ((guid_t){{ (a)&0xff, ((a)>>8)&0xff, ((a)>>16)&0xff, ((a)>>24)&0xff, \
                (b)&0xff, ((b)>>8)&0xff, (c)&0xff, ((c)>>8)&0xff, \
                (d0), (d1), (d2), (d3), (d4), (d5), (d6), (d7) }})
static inline bool guid_equal(const guid_t *u1, const guid_t *u2) {
    return __builtin_memcmp(u1, u2, 16) == 0;
}
#endif
