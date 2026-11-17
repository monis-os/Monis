#ifndef _LINUXKPI_SPINLOCK_H
#define _LINUXKPI_SPINLOCK_H

#include <linux/types.h>

#define DEFINE_SPINLOCK(x) spinlock_t x = { 0 }
#define __SPIN_LOCK_UNLOCKED(x) { 0 }

void lkpi_spin_lock(spinlock_t *lock);
void lkpi_spin_unlock(spinlock_t *lock);
unsigned long lkpi_spin_lock_irqsave(spinlock_t *lock);
void lkpi_spin_unlock_irqrestore(spinlock_t *lock, unsigned long flags);

static inline void spin_lock_init(spinlock_t *lock) { lock->v = 0; }
static inline void spin_lock(spinlock_t *lock) { lkpi_spin_lock(lock); }
static inline void spin_unlock(spinlock_t *lock) { lkpi_spin_unlock(lock); }
static inline void spin_lock_bh(spinlock_t *lock) { lkpi_spin_lock(lock); }
static inline int spin_trylock_bh(spinlock_t *lock) { (void)lock; return 1; }
static inline void spin_unlock_bh(spinlock_t *lock) { lkpi_spin_unlock(lock); }
static inline void spin_lock_irq(spinlock_t *lock) { lkpi_spin_lock(lock); }
static inline void spin_unlock_irq(spinlock_t *lock) { lkpi_spin_unlock(lock); }

#define spin_lock_irqsave(lock, flags) \
    do { (flags) = lkpi_spin_lock_irqsave(lock); } while (0)
#define spin_unlock_irqrestore(lock, flags) \
    do { lkpi_spin_unlock_irqrestore(lock, flags); } while (0)

#define spin_lock_nested(lock, subclass) spin_lock(lock)
#define spin_lock_bh_nested(lock, subclass) spin_lock_bh(lock)
#define rwlock_init(lock) spin_lock_init(lock)
#define read_lock_bh(lock) spin_lock_bh(lock)
#define local_bh_disable() do {} while (0)
#define local_bh_enable()  do {} while (0)
#define read_unlock_bh(lock) spin_unlock_bh(lock)
#define write_lock_bh(lock) spin_lock_bh(lock)
#define write_unlock_bh(lock) spin_unlock_bh(lock)
#define lockdep_assert_held(l) do { (void)(l); } while (0)

#endif /* _LINUXKPI_SPINLOCK_H */
