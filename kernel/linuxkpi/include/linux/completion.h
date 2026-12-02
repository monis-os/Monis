#ifndef _LINUXKPI_COMPLETION_H
#define _LINUXKPI_COMPLETION_H

#include <linux/wait.h>

struct completion {
    unsigned int done;
    wait_queue_head_t wait;
};

static inline void init_completion(struct completion *x) {
    x->done = 0;
    init_waitqueue_head(&x->wait);
}

static inline void reinit_completion(struct completion *x) {
    x->done = 0;
}

static inline void complete(struct completion *x) {
    x->done++;
}

static inline void complete_all(struct completion *x) {
    x->done = ~0U / 2;
}

static inline unsigned long wait_for_completion_timeout(struct completion *x, unsigned long timeout) {
    unsigned long rem = wait_event_timeout(x->wait, x->done > 0, timeout);
    if (x->done > 0) x->done--;
    return rem;
}

static inline void wait_for_completion(struct completion *x) {
    wait_event(x->wait, x->done > 0);
    if (x->done > 0) x->done--;
}

static inline int wait_for_completion_interruptible(struct completion *x) {
    wait_for_completion(x);
    return 0;
}

static inline bool try_wait_for_completion(struct completion *x) {
    if (x->done > 0) { x->done--; return true; }
    return false;
}

#endif /* _LINUXKPI_COMPLETION_H */
