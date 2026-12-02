#ifndef _LINUXKPI_TYPES_H
#define _LINUXKPI_TYPES_H

#include <stdint.h>
#include <stddef.h>
#include <stdbool.h>
#include <stdarg.h>
#include <linux/compiler.h>

typedef uint8_t   u8;
typedef uint16_t  u16;
typedef uint32_t  u32;
typedef uint64_t  u64;
typedef int8_t    s8;
typedef int16_t   s16;
typedef int32_t   s32;
typedef int64_t   s64;

typedef uint8_t   __u8;
typedef uint16_t  __u16;
typedef uint32_t  __u32;
typedef uint64_t  __u64;
typedef int8_t    __s8;
typedef int16_t   __s16;
typedef int32_t   __s32;
typedef int64_t   __s64;

#ifndef S8_MIN
#define S8_MIN  ((s8)(-128))
#define S8_MAX  ((s8)127)
#define U8_MAX  ((u8)255)
#define S16_MIN ((s16)(-32768))
#define S16_MAX ((s16)32767)
#define U16_MAX ((u16)65535)
#define S32_MIN ((s32)(-2147483647 - 1))
#define S32_MAX ((s32)2147483647)
#define U32_MAX ((u32)0xffffffffU)
#define S64_MIN ((s64)(-9223372036854775807LL - 1))
#define S64_MAX ((s64)9223372036854775807LL)
#define U64_MAX ((u64)0xffffffffffffffffULL)
#endif

typedef uint16_t  __le16;
typedef uint32_t  __le32;
typedef uint64_t  __le64;
typedef uint16_t  __be16;
typedef uint32_t  __be32;
typedef uint64_t  __be64;
typedef uint16_t  __sum16;
typedef uint32_t  __wsum;

typedef int64_t   ssize_t;
typedef int64_t   loff_t;
typedef long      off_t;
typedef uint64_t  dma_addr_t;
typedef uint64_t  phys_addr_t;
typedef uint64_t  resource_size_t;
typedef unsigned int gfp_t;
typedef unsigned int fmode_t;
typedef uint32_t  dev_t;
typedef int       pid_t;
typedef uint64_t  ktime_t;
typedef int64_t   time64_t;
typedef unsigned long ulong;
typedef unsigned long kernel_ulong_t;
typedef unsigned int  uint;
typedef unsigned short ushort;
typedef unsigned char unchar;
#ifndef TRUE
#define TRUE 1
#endif
#ifndef FALSE
#define FALSE 0
#endif

typedef struct { volatile int counter; } atomic_t;
typedef struct { volatile long counter; } atomic64_t;
typedef struct { uint8_t b[6]; } mac_addr_t;
typedef struct cpumask { unsigned long bits[1]; } cpumask_t;

struct list_head {
    struct list_head *next, *prev;
};

struct hlist_head {
    struct hlist_node *first;
};

struct hlist_node {
    struct hlist_node *next, **pprev;
};

struct rcu_head {
    struct rcu_head *next;
    void (*func)(struct rcu_head *head);
};

typedef struct lkpi_spinlock {
    volatile uint32_t v;
} lkpi_spinlock_t;
#define spinlock_t lkpi_spinlock_t

typedef lkpi_spinlock_t rwlock_t;

#define DECLARE_BITMAP(name, bits) \
    unsigned long name[((bits) + sizeof(unsigned long) * 8 - 1) / (sizeof(unsigned long) * 8)]

#ifndef BITS_PER_LONG
#define BITS_PER_LONG 64
#endif
#ifndef BITS_PER_BYTE
#define BITS_PER_BYTE 8
#endif

#ifndef ALIGN
#define ALIGN(x, a)       (((x) + ((typeof(x))(a) - 1)) & ~((typeof(x))(a) - 1))
#endif
#ifndef ALIGN_DOWN
#define ALIGN_DOWN(x, a)  ((x) & ~((typeof(x))(a) - 1))
#endif
#ifndef PTR_ALIGN
#define PTR_ALIGN(p, a)   ((typeof(p))ALIGN((unsigned long)(p), (a)))
#endif
#ifndef IS_ALIGNED
#define IS_ALIGNED(x, a)  (((x) & ((typeof(x))(a) - 1)) == 0)
#endif

#ifndef DECLARE_FLEX_ARRAY
#define DECLARE_FLEX_ARRAY(TYPE, NAME) \
    struct { \
        struct {} __empty_ ## NAME; \
        TYPE NAME[]; \
    }
#endif

#endif /* _LINUXKPI_TYPES_H */
