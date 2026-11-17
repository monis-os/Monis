#ifndef _LINUXKPI_RCUPDATE_H
#define _LINUXKPI_RCUPDATE_H

#include <linux/types.h>

#define rcu_read_lock()     do {} while (0)
#define rcu_read_unlock()   do {} while (0)
#define synchronize_rcu()   do {} while (0)
#define synchronize_net()   do {} while (0)
#define rcu_dereference(p)  READ_ONCE(p)
#define rcu_dereference_protected(p, c) (p)
#define rcu_dereference_check(p, c) READ_ONCE(p)
#define rcu_access_pointer(p)       READ_ONCE(p)
#define rcu_assign_pointer(p, v) do { smp_wmb(); WRITE_ONCE((p), (v)); } while (0)
#define RCU_INIT_POINTER(p, v) do { (p) = (v); } while (0)
#define kfree_rcu(ptr, rcu_head) kfree(ptr)
#define call_rcu(head, func) do { (func)(head); } while (0)

#endif /* _LINUXKPI_RCUPDATE_H */
