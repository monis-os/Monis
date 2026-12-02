#ifndef _LINUXKPI_LOCKDEP_H
#define _LINUXKPI_LOCKDEP_H
#define lockdep_assert(c) do { (void)(c); } while (0)
#define lockdep_is_held(l) 1
struct lock_class_key { int unused; };
#define lockdep_init_map(m, n, k, s) do {} while (0)
#define lock_map_acquire(m) do {} while (0)
#define lock_map_acquire_read(m) do {} while (0)
#define lock_map_release(m) do {} while (0)
#define lockdep_set_class(lock, key) do { (void)(lock); (void)(key); } while (0)
#endif
