#ifndef _LINUXKPI_KERNEL_H
#define _LINUXKPI_KERNEL_H

#include <linux/types.h>
#include <linux/errno.h>
#include <linux/err.h>
#include <linux/bitops.h>
#include <linux/atomic.h>
#include <linux/rcupdate.h>
#include <linux/string.h>
#include <linux/export.h>
#include <asm/byteorder.h>
#include <asm/unaligned.h>

#define upper_32_bits(n) ((u32)(((n) >> 16) >> 16))
#define lower_32_bits(n) ((u32)(n))

#define ARRAY_SIZE(arr) (sizeof(arr) / sizeof((arr)[0]))
#define struct_size(p, member, count) (sizeof(*(p)) + (size_t)(count) * sizeof(*(p)->member))

#define container_of(ptr, type, member) ({                  \
    void *__mptr = (void *)(ptr);                           \
    ((type *)(__mptr - offsetof(type, member))); })

#define min(x, y) ({ typeof(x) _min1 = (x); typeof(y) _min2 = (y); (void)(&_min1 == &_min2); _min1 < _min2 ? _min1 : _min2; })
#define max(x, y) ({ typeof(x) _max1 = (x); typeof(y) _max2 = (y); (void)(&_max1 == &_max2); _max1 > _max2 ? _max1 : _max2; })
#define min_t(type, x, y) ({ type __min1 = (x); type __min2 = (y); __min1 < __min2 ? __min1 : __min2; })
#define max_t(type, x, y) ({ type __max1 = (x); type __max2 = (y); __max1 > __max2 ? __max1 : __max2; })
#define clamp(val, lo, hi) min((typeof(val))max(val, lo), hi)
#define clamp_t(type, val, lo, hi) min_t(type, max_t(type, val, lo), hi)
#define swap(a, b) do { typeof(a) __tmp = (a); (a) = (b); (b) = __tmp; } while (0)

#define DIV_ROUND_UP(n, d) (((n) + (d) - 1) / (d))
#define round_up(x, y)   ((((x) - 1) | ((y) - 1)) + 1)
#define round_down(x, y) ((x) & ~((typeof(x))((y) - 1)))
#define roundup(x, y)    ((((x) + ((y) - 1)) / (y)) * (y))

#define BUILD_BUG_ON(condition) ((void)sizeof(char[1 - 2 * !!(condition)]))
#define BUILD_BUG_ON_MSG(cond, msg) BUILD_BUG_ON(cond)

void lkpi_printk(const char *fmt, ...) __printf(1, 2);
int lkpi_snprintf(char *buf, size_t size, const char *fmt, ...) __printf(3, 4);
int lkpi_vsnprintf(char *buf, size_t size, const char *fmt, va_list ap);
char *lkpi_kasprintf(gfp_t gfp, const char *fmt, ...) __printf(2, 3);

#define printk lkpi_printk
#define snprintf lkpi_snprintf
#define scnprintf lkpi_snprintf
#define vsnprintf lkpi_vsnprintf
#define vscnprintf lkpi_vsnprintf
#define kasprintf lkpi_kasprintf

#define pr_emerg(fmt, ...)  lkpi_printk("iwl: " fmt, ##__VA_ARGS__)
#define pr_alert(fmt, ...)  lkpi_printk("iwl: " fmt, ##__VA_ARGS__)
#define pr_crit(fmt, ...)   lkpi_printk("iwl: " fmt, ##__VA_ARGS__)
#define pr_err(fmt, ...)    lkpi_printk("iwl: " fmt, ##__VA_ARGS__)
#define pr_warn(fmt, ...)   lkpi_printk("iwl: " fmt, ##__VA_ARGS__)
#define pr_notice(fmt, ...) lkpi_printk("iwl: " fmt, ##__VA_ARGS__)
#define pr_info(fmt, ...)   lkpi_printk("iwl: " fmt, ##__VA_ARGS__)
#define pr_debug(fmt, ...)  do {} while (0)

#define WARN(cond, fmt, ...) ({ int __ret = !!(cond); if (__ret) lkpi_printk("WARN: " fmt "\n", ##__VA_ARGS__); __ret; })
#define WARN_ON(cond) ({ int __ret = !!(cond); if (__ret) lkpi_printk("WARN_ON: %s:%d\n", __FILE__, __LINE__); __ret; })
#define WARN_ONCE(cond, fmt, ...) WARN(cond, fmt, ##__VA_ARGS__)
#define WARN_ON_ONCE(cond) WARN_ON(cond)
#define BUG() do { lkpi_printk("BUG at %s:%d\n", __FILE__, __LINE__); } while (0)
#define BUG_ON(cond) do { if (unlikely(cond)) BUG(); } while (0)

#define KERN_EMERG   ""
#define KERN_ALERT   ""
#define KERN_CRIT    ""
#define KERN_ERR     ""
#define KERN_WARNING ""
#define KERN_NOTICE  ""
#define KERN_INFO    ""
#define KERN_DEBUG   ""

#define USHRT_MAX ((u16)(~0U))
#define SHRT_MAX  ((s16)(USHRT_MAX >> 1))
#define INT_MAX   ((int)(~0U >> 1))
#define INT_MIN   (-INT_MAX - 1)
#define UINT_MAX  (~0U)
#define LONG_MAX  ((long)(~0UL >> 1))
#define ULONG_MAX (~0UL)

#define PAGE_SIZE  4096UL
#define PAGE_SHIFT 12
#define PAGE_MASK  (~(PAGE_SIZE - 1))

static inline void might_sleep(void) {}
struct va_format { const char *fmt; __builtin_va_list *va; };
int lkpi_sprintf(char *buf, const char *fmt, ...);
#define sprintf lkpi_sprintf

#define MSEC_PER_SEC  1000L
#define USEC_PER_MSEC 1000L
#define USEC_PER_SEC  1000000L
#define NSEC_PER_SEC  1000000000L
#define NSEC_PER_MSEC 1000000L
#define NSEC_PER_USEC 1000L

#define roundup_pow_of_two(n) ((n) <= 1 ? 1UL : (1UL << (64 - __builtin_clzll((u64)(n) - 1))))
#define rounddown_pow_of_two(n) ((n) <= 1 ? 1UL : (1UL << (63 - __builtin_clzll((u64)(n)))))
#define SMP_CACHE_BYTES 64
static inline u32 get_random_u32_inclusive(u32 floor, u32 ceil) {
    (void)ceil;
    return floor;
}
static inline void get_random_mask_addr(u8 *dst, const u8 *addr, const u8 *mask) {
    for (int i = 0; i < 6; i++) dst[i] = addr[i] & mask[i];
    dst[0] = (dst[0] & 0xfe) | 0x02;
}
#define net_ratelimit() (1)

enum { DUMP_PREFIX_NONE = 0, DUMP_PREFIX_ADDRESS, DUMP_PREFIX_OFFSET };
static inline void print_hex_dump(const char *level, const char *prefix_str, int prefix_type,
                                  int rowsize, int groupsize, const void *buf, size_t len, bool ascii) {
    (void)level; (void)prefix_str; (void)prefix_type; (void)rowsize;
    (void)groupsize; (void)buf; (void)len; (void)ascii;
}

#define this_cpu_ptr(p) (p)
#define per_cpu_ptr(p, cpu) ((void)(cpu), (p))
#define alloc_percpu(type) lkpi_kzalloc(sizeof(type), GFP_KERNEL)
#define free_percpu(p) lkpi_kfree(p)
#define nr_cpu_ids 1
#define num_online_cpus() 1
#define cpu_online_mask ((const cpumask_t *)0)
#define cpumask_next(n, mask) ((void)(mask), (n) + 1)
#define cpumask_set_cpu(cpu, mask) do { (void)(cpu); (void)(mask); } while (0)
#define irq_set_affinity_hint(irq, mask) ((void)(irq), (void)(mask), 0)
#define for_each_possible_cpu(cpu) for ((cpu) = 0; (cpu) < 1; (cpu)++)
#define is_power_of_2(n) ((n) != 0 && (((n) & ((n) - 1)) == 0))

static inline int kstrtou32(const char *s, unsigned int base, u32 *res) {
    (void)base; u32 v = 0;
    if (!s || !*s) return -EINVAL;
    while (*s >= '0' && *s <= '9') v = v * 10 + (u32)(*s++ - '0');
    *res = v; return 0;
}
static inline int kstrtou16(const char *s, unsigned int base, u16 *res) {
    u32 v = 0; int r = kstrtou32(s, base, &v); *res = (u16)v; return r;
}
static inline int kstrtou8(const char *s, unsigned int base, u8 *res) {
    u32 v = 0; int r = kstrtou32(s, base, &v); *res = (u8)v; return r;
}
static inline int kstrtoint(const char *s, unsigned int base, int *res) {
    u32 v = 0; int r = kstrtou32(s, base, &v); *res = (int)v; return r;
}
static inline int kstrtobool(const char *s, bool *res) {
    if (!s) return -EINVAL;
    *res = (*s == '1' || *s == 'y' || *s == 'Y' || *s == 't' || *s == 'T');
    return 0;
}

static inline void dump_stack(void) { }

#ifndef abs
#define abs(x) ({ typeof(x) _x = (x); _x < 0 ? -_x : _x; })
#endif

static inline u64 mul_u64_u64_div_u64(u64 a, u64 b, u64 c) {
    if (!c) return 0;
    __uint128_t prod = (__uint128_t)a * b;
    u64 hi = (u64)(prod >> 64);
    u64 lo = (u64)prod;
    if (hi == 0) return lo / c;
    u64 q = 0, r = 0;
    for (int i = 127; i >= 0; i--) {
        int ov = (int)(r >> 63);
        r = (r << 1) | (u64)((prod >> i) & 1);
        if (ov || r >= c) {
            r -= c;
            if (i < 64) q |= (1ULL << i);
        }
    }
    return q;
}

#ifndef do_div
#define do_div(n, base) ({ \
    u32 __base = (base); \
    u32 __rem = (u32)((u64)(n) % __base); \
    (n) = (u64)(n) / __base; \
    __rem; \
})
#endif

#endif /* _LINUXKPI_KERNEL_H */
