#ifndef _LINUXKPI_MUTEX_H
#define _LINUXKPI_MUTEX_H

#include <linux/types.h>
#include <linux/spinlock.h>

struct mutex {
    spinlock_t lock;
    volatile int locked;
};

#define DEFINE_MUTEX(name) struct mutex name = { { 0 }, 0 }
#define __MUTEX_INITIALIZER(name) { { 0 }, 0 }

static inline void mutex_init(struct mutex *m) { m->lock.v = 0; m->locked = 0; }
static inline void mutex_destroy(struct mutex *m) { (void)m; }
static inline void mutex_lock(struct mutex *m) { m->locked = 1; }
static inline int mutex_trylock(struct mutex *m) {
    if (m->locked) return 0;
    m->locked = 1;
    return 1;
}
static inline void mutex_unlock(struct mutex *m) { m->locked = 0; }
static inline int mutex_is_locked(struct mutex *m) { return m->locked != 0; }
#define mutex_lock_nested(m, s) mutex_lock(m)

#endif /* _LINUXKPI_MUTEX_H */
