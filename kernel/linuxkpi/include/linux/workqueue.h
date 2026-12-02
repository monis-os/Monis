#ifndef _LINUXKPI_WORKQUEUE_H
#define _LINUXKPI_WORKQUEUE_H

#include <linux/types.h>
#include <linux/list.h>
#include <linux/timer.h>
#include <linux/kernel.h>
#include <linux/wait.h>

struct work_struct;
typedef void (*work_func_t)(struct work_struct *work);

struct work_struct {
    struct list_head entry;
    work_func_t func;
    bool pending;
};

struct delayed_work {
    struct work_struct work;
    struct timer_list timer;
};

struct workqueue_struct {
    const char *name;
};

extern struct workqueue_struct *system_wq;
extern struct workqueue_struct *system_unbound_wq;

#define INIT_WORK(_work, _func) do { \
    INIT_LIST_HEAD(&(_work)->entry); \
    (_work)->func = (_func); \
    (_work)->pending = false; \
} while (0)

#define INIT_DELAYED_WORK(_dwork, _func) do { \
    INIT_WORK(&(_dwork)->work, (_func)); \
    lkpi_timer_setup(&(_dwork)->timer, NULL, 0); \
} while (0)

static inline struct delayed_work *to_delayed_work(struct work_struct *work) {
    return container_of(work, struct delayed_work, work);
}

bool lkpi_schedule_work(struct work_struct *work);
bool lkpi_schedule_delayed_work(struct delayed_work *dwork, unsigned long delay);
bool lkpi_cancel_work_sync(struct work_struct *work);
bool lkpi_cancel_delayed_work_sync(struct delayed_work *dwork);
void lkpi_flush_workqueue(struct workqueue_struct *wq);

#define schedule_work(w)               lkpi_schedule_work(w)
#define queue_work(wq, w)              lkpi_schedule_work(w)
#define schedule_delayed_work(dw, d)   lkpi_schedule_delayed_work(dw, d)
#define queue_delayed_work(wq, dw, d)  lkpi_schedule_delayed_work(dw, d)
#define mod_delayed_work(wq, dw, d)    lkpi_schedule_delayed_work(dw, d)
#define cancel_work_sync(w)            lkpi_cancel_work_sync(w)
#define cancel_work(w)                 lkpi_cancel_work_sync(w)
#define cancel_delayed_work(dw)        lkpi_cancel_delayed_work_sync(dw)
#define cancel_delayed_work_sync(dw)   lkpi_cancel_delayed_work_sync(dw)
#define flush_work(w)                  do {} while (0)
#define flush_delayed_work(dw)         do {} while (0)
#define flush_workqueue(wq)            lkpi_flush_workqueue(wq)
#define drain_workqueue(wq)            lkpi_flush_workqueue(wq)

static inline struct workqueue_struct *alloc_workqueue(const char *fmt, unsigned int flags, int max_active, ...) {
    (void)fmt; (void)flags; (void)max_active;
    return system_wq;
}
static inline struct workqueue_struct *alloc_ordered_workqueue(const char *fmt, unsigned int flags, ...) {
    (void)fmt; (void)flags;
    return system_wq;
}
static inline void destroy_workqueue(struct workqueue_struct *wq) { (void)wq; }

#define WQ_UNBOUND    1
#define WQ_HIGHPRI    2
#define WQ_MEM_RECLAIM 4

#endif /* _LINUXKPI_WORKQUEUE_H */
