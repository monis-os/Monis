#ifndef _LINUXKPI_BITOPS_H
#define _LINUXKPI_BITOPS_H

#include <linux/types.h>
#include <linux/bits.h>

static inline void set_bit(long nr, volatile unsigned long *addr) {
    __sync_fetch_and_or(&addr[BIT_WORD(nr)], BIT_MASK(nr));
}
static inline void clear_bit(long nr, volatile unsigned long *addr) {
    __sync_fetch_and_and(&addr[BIT_WORD(nr)], ~BIT_MASK(nr));
}
static inline void change_bit(long nr, volatile unsigned long *addr) {
    __sync_fetch_and_xor(&addr[BIT_WORD(nr)], BIT_MASK(nr));
}
static inline bool test_bit(long nr, const volatile unsigned long *addr) {
    return (addr[BIT_WORD(nr)] & BIT_MASK(nr)) != 0;
}
static inline bool test_and_set_bit(long nr, volatile unsigned long *addr) {
    unsigned long mask = BIT_MASK(nr);
    unsigned long old = __sync_fetch_and_or(&addr[BIT_WORD(nr)], mask);
    return (old & mask) != 0;
}
static inline bool test_and_clear_bit(long nr, volatile unsigned long *addr) {
    unsigned long mask = BIT_MASK(nr);
    unsigned long old = __sync_fetch_and_and(&addr[BIT_WORD(nr)], ~mask);
    return (old & mask) != 0;
}

#define __set_bit(nr, addr)   set_bit(nr, addr)
#define __clear_bit(nr, addr) clear_bit(nr, addr)
#define __test_and_set_bit(nr, addr)   test_and_set_bit(nr, addr)
#define __test_and_clear_bit(nr, addr) test_and_clear_bit(nr, addr)

static inline unsigned long __ffs(unsigned long word) {
    return (unsigned long)__builtin_ctzl(word);
}
#define ffz(x) __ffs(~(unsigned long)(x))
static inline unsigned long __fls(unsigned long word) {
    return (BITS_PER_LONG - 1) - (unsigned long)__builtin_clzl(word);
}
static inline int ffs(int x) { return __builtin_ffs(x); }
static inline int fls(unsigned int x) { return x ? 32 - __builtin_clz(x) : 0; }
static inline int fls64(u64 x) { return x ? 64 - __builtin_clzll(x) : 0; }
static inline unsigned int __lkpi_popcount64(u64 x) {
    x = x - ((x >> 1) & 0x5555555555555555ULL);
    x = (x & 0x3333333333333333ULL) + ((x >> 2) & 0x3333333333333333ULL);
    x = (x + (x >> 4)) & 0x0f0f0f0f0f0f0f0fULL;
    return (unsigned int)((x * 0x0101010101010101ULL) >> 56);
}
static inline unsigned int hweight8(unsigned int w) { return __lkpi_popcount64(w & 0xffU); }
static inline unsigned int hweight16(unsigned int w) { return __lkpi_popcount64(w & 0xffffU); }
static inline unsigned int hweight32(unsigned int w) { return __lkpi_popcount64((u32)w); }
static inline unsigned long hweight64(u64 w) { return (unsigned long)__lkpi_popcount64(w); }
static inline unsigned long hweight_long(unsigned long w) { return (unsigned long)__lkpi_popcount64((u64)w); }

#define ilog2(n) ((n) <= 1 ? 0 : (63 - __builtin_clzll((u64)(n))))

static inline unsigned long find_first_bit(const unsigned long *addr, unsigned long size) {
    for (unsigned long i = 0; i * BITS_PER_LONG < size; i++) {
        if (addr[i]) {
            unsigned long res = i * BITS_PER_LONG + __ffs(addr[i]);
            return res < size ? res : size;
        }
    }
    return size;
}

static inline unsigned long find_next_bit(const unsigned long *addr, unsigned long size, unsigned long offset) {
    for (unsigned long i = offset; i < size; i++) {
        if (test_bit((long)i, addr))
            return i;
    }
    return size;
}

static inline unsigned long find_first_zero_bit(const unsigned long *addr, unsigned long size) {
    for (unsigned long i = 0; i < size; i++) {
        if (!test_bit((long)i, addr))
            return i;
    }
    return size;
}

static inline unsigned long find_last_bit(const unsigned long *addr, unsigned long size) {
    for (long i = (long)size - 1; i >= 0; i--) {
        if (test_bit(i, addr))
            return (unsigned long)i;
    }
    return size;
}

#define for_each_set_bit(bit, addr, size) \
    for ((bit) = find_first_bit((addr), (size)); (bit) < (size); (bit) = find_next_bit((addr), (size), (bit) + 1))

#define HWEIGHT8(w)  ( \
    (!!((w) & 0x01)) + (!!((w) & 0x02)) + (!!((w) & 0x04)) + (!!((w) & 0x08)) + \
    (!!((w) & 0x10)) + (!!((w) & 0x20)) + (!!((w) & 0x40)) + (!!((w) & 0x80)))
#define HWEIGHT16(w) (HWEIGHT8(w) + HWEIGHT8((w) >> 8))
#define HWEIGHT32(w) (HWEIGHT16(w) + HWEIGHT16((w) >> 16))
#define HWEIGHT64(w) (HWEIGHT32(w) + HWEIGHT32((u64)(w) >> 32))
#ifndef BUILD_BUG_ON_ZERO
#define BUILD_BUG_ON_ZERO(e) ((int)(sizeof(struct { int:(-!!(e)); })))
#endif

#endif /* _LINUXKPI_BITOPS_H */
