#ifndef _LINUXKPI_ATOMIC_H
#define _LINUXKPI_ATOMIC_H

#include <linux/types.h>

#define ATOMIC_INIT(i) { (i) }
#define ATOMIC64_INIT(i) { (i) }

static inline int atomic_read(const atomic_t *v) { return READ_ONCE(v->counter); }
static inline void atomic_set(atomic_t *v, int i) { WRITE_ONCE(v->counter, i); }
static inline void atomic_add(int i, atomic_t *v) { __sync_add_and_fetch(&v->counter, i); }
static inline void atomic_sub(int i, atomic_t *v) { __sync_sub_and_fetch(&v->counter, i); }
static inline void atomic_inc(atomic_t *v) { __sync_add_and_fetch(&v->counter, 1); }
static inline void atomic_dec(atomic_t *v) { __sync_sub_and_fetch(&v->counter, 1); }
static inline int atomic_inc_return(atomic_t *v) { return __sync_add_and_fetch(&v->counter, 1); }
static inline int atomic_dec_return(atomic_t *v) { return __sync_sub_and_fetch(&v->counter, 1); }
static inline int atomic_dec_if_positive(atomic_t *v) {
    int c = READ_ONCE(v->counter);
    do {
        if (c - 1 < 0) return c - 1;
    } while (!__sync_bool_compare_and_swap(&v->counter, c, c - 1) && (c = READ_ONCE(v->counter), 1));
    return c - 1;
}
static inline bool atomic_dec_and_test(atomic_t *v) { return __sync_sub_and_fetch(&v->counter, 1) == 0; }
static inline bool atomic_inc_and_test(atomic_t *v) { return __sync_add_and_fetch(&v->counter, 1) == 0; }
static inline int atomic_cmpxchg(atomic_t *v, int old, int new) {
    return __sync_val_compare_and_swap(&v->counter, old, new);
}
static inline int atomic_xchg(atomic_t *v, int new) {
    return __sync_lock_test_and_set(&v->counter, new);
}
static inline void atomic_or(int i, atomic_t *v) { __sync_fetch_and_or(&v->counter, i); }
static inline void atomic_and(int i, atomic_t *v) { __sync_fetch_and_and(&v->counter, i); }
static inline int atomic_fetch_add_unless(atomic_t *v, int a, int u) {
    int c = v->counter;
    while (c != u) {
        if (__sync_bool_compare_and_swap(&v->counter, c, c + a))
            break;
        c = v->counter;
    }
    return c;
}

static inline s64 atomic64_read(const atomic64_t *v) { return READ_ONCE(v->counter); }
static inline void atomic64_set(atomic64_t *v, s64 i) { WRITE_ONCE(v->counter, i); }
static inline void atomic64_add(s64 i, atomic64_t *v) { __sync_add_and_fetch(&v->counter, i); }
static inline void atomic64_sub(s64 i, atomic64_t *v) { __sync_sub_and_fetch(&v->counter, i); }
static inline void atomic64_inc(atomic64_t *v) { __sync_add_and_fetch(&v->counter, 1); }
static inline s64 atomic64_inc_return(atomic64_t *v) { return __sync_add_and_fetch(&v->counter, 1); }

typedef atomic_t refcount_t;
#define REFCOUNT_INIT(n) ATOMIC_INIT(n)
#define refcount_set(r, n) atomic_set(r, n)
#define refcount_read(r) atomic_read(r)
#define refcount_inc(r) atomic_inc(r)
#define refcount_dec_and_test(r) atomic_dec_and_test(r)

#endif /* _LINUXKPI_ATOMIC_H */
