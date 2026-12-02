#ifndef _LINUXKPI_WAIT_H
#define _LINUXKPI_WAIT_H

#include <linux/types.h>
#include <linux/list.h>
#include <linux/spinlock.h>
#include <linux/jiffies.h>
#include <linux/delay.h>

typedef struct wait_queue_head {
    spinlock_t lock;
    struct list_head head;
} wait_queue_head_t;

#define DECLARE_WAIT_QUEUE_HEAD(name) \
    wait_queue_head_t name = { { 0 }, LIST_HEAD_INIT(name.head) }

static inline void init_waitqueue_head(wait_queue_head_t *q) {
    spin_lock_init(&q->lock);
    INIT_LIST_HEAD(&q->head);
}

void lkpi_poll_once(void);

#define wake_up(x)               do { (void)(x); } while (0)
#define wake_up_all(x)           do { (void)(x); } while (0)
#define wake_up_interruptible(x) do { (void)(x); } while (0)

#define wait_event_timeout(wq, condition, timeout) ({ \
    unsigned long __end = jiffies + (timeout); \
    long __rem = (long)(timeout); \
    while (!(condition)) { \
        lkpi_poll_once(); \
        if (time_after_eq(jiffies, __end)) { \
            __rem = (condition) ? 1 : 0; \
            break; \
        } \
        udelay(100); \
    } \
    __rem > 0 ? __rem : ((condition) ? 1 : 0); \
})

#define wait_event_interruptible_timeout(wq, condition, timeout) \
    wait_event_timeout(wq, condition, timeout)
#define wait_event(wq, condition) \
    do { while (!(condition)) { lkpi_poll_once(); udelay(100); } } while (0)

#endif /* _LINUXKPI_WAIT_H */
