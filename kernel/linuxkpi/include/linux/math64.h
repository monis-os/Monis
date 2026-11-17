#ifndef _LINUXKPI_MATH64_H
#define _LINUXKPI_MATH64_H
#include <linux/types.h>
static inline u64 div_u64(u64 dividend, u32 divisor) { return dividend / divisor; }
static inline s64 div_s64(s64 dividend, s32 divisor) { return dividend / divisor; }
static inline u64 div64_u64(u64 dividend, u64 divisor) { return dividend / divisor; }
static inline u64 div_u64_rem(u64 dividend, u32 divisor, u32 *remainder) {
    *remainder = (u32)(dividend % divisor);
    return dividend / divisor;
}
#ifndef do_div
#define do_div(n, base) ({ u32 __rem = (u32)((n) % (base)); (n) /= (base); __rem; })
#endif
#endif
