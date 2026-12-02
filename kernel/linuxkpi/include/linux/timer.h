#ifndef _LINUXKPI_TIMER_H
#define _LINUXKPI_TIMER_H

#include <linux/types.h>
#include <linux/list.h>
#include <linux/jiffies.h>

struct timer_list {
    struct list_head entry;
    unsigned long expires;
    void (*function)(struct timer_list *);
    bool armed;
};

#define from_timer(var, callback_timer, timer_fieldname) \
    container_of(callback_timer, typeof(*var), timer_fieldname)

void lkpi_timer_setup(struct timer_list *t, void (*func)(struct timer_list *), unsigned int flags);
int  lkpi_mod_timer(struct timer_list *t, unsigned long expires);
int  lkpi_del_timer(struct timer_list *t);

#define timer_setup(t, fn, fl) lkpi_timer_setup(t, fn, fl)
#define mod_timer(t, exp)      lkpi_mod_timer(t, exp)
#define del_timer(t)           lkpi_del_timer(t)
#define del_timer_sync(t)      lkpi_del_timer(t)
#define timer_shutdown_sync(t) lkpi_del_timer(t)
#define timer_pending(t)       ((t)->armed)
#define round_jiffies(j)       (j)
#define round_jiffies_up(j)    (j)

#endif /* _LINUXKPI_TIMER_H */
