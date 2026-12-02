#ifndef _LINUXKPI_COMPILER_H
#define _LINUXKPI_COMPILER_H

#define __user
#define __kernel
#define __iomem
#define __percpu
#define __rcu
#define __force
#define __bitwise
#define __acquires(x)
#define __releases(x)
#define __acquire(x)            (void)0
#define __release(x)            (void)0
#define __cond_lock(x, c)       (c)
#define __must_check            __attribute__((warn_unused_result))
#define __always_inline         inline __attribute__((always_inline))
#define noinline                __attribute__((noinline))
#define __packed                __attribute__((packed))
#define __aligned(x)            __attribute__((aligned(x)))
#define ____cacheline_aligned   __attribute__((aligned(64)))
#define ____cacheline_aligned_in_smp __attribute__((aligned(64)))
#define __weak                  __attribute__((weak))
#define __maybe_unused          __attribute__((unused))
#define __used                  __attribute__((used))
#define __noreturn              __attribute__((noreturn))
#define __printf(a, b)          __attribute__((format(printf, a, b)))
#define __scanf(a, b)           __attribute__((format(scanf, a, b)))
#define __init
#define __exit
#define __initdata
#define __exitdata
#define __ro_after_init
#define __read_mostly
#define fallthrough             __attribute__((fallthrough))
#define __same_type(a, b)       __builtin_types_compatible_p(typeof(a), typeof(b))
#define __must_be_array(a)      0

#ifndef likely
#define likely(x)               __builtin_expect(!!(x), 1)
#endif
#ifndef unlikely
#define unlikely(x)             __builtin_expect(!!(x), 0)
#endif

#define barrier()               __asm__ volatile("" ::: "memory")
#define READ_ONCE(x)            (*(const volatile typeof(x) *)&(x))
#define WRITE_ONCE(x, val)      do { *(volatile typeof(x) *)&(x) = (val); } while (0)

#define __compiletime_error(msg) __attribute__((__error__(msg)))
#define __compiletime_warning(msg) __attribute__((__warning__(msg)))

#define sizeof_field(TYPE, MEMBER) sizeof((((TYPE *)0)->MEMBER))
#define offsetofend(TYPE, MEMBER) (offsetof(TYPE, MEMBER) + sizeof_field(TYPE, MEMBER))

#ifndef struct_group
#define struct_group(NAME, MEMBERS...) \
    union { struct { MEMBERS }; struct { MEMBERS } NAME; }
#define struct_group_attr(NAME, ATTRS, MEMBERS...) \
    union { struct { MEMBERS } ATTRS; struct { MEMBERS } ATTRS NAME; }
#define struct_group_tagged(TAG, NAME, MEMBERS...) \
    union { struct TAG { MEMBERS } NAME; struct { MEMBERS }; }
#endif

#define __counted_by(member)

#endif /* _LINUXKPI_COMPILER_H */
