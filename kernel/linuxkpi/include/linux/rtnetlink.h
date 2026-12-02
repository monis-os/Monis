#ifndef _LINUXKPI_RTNETLINK_H
#define _LINUXKPI_RTNETLINK_H
static inline void rtnl_lock(void) {}
static inline void rtnl_unlock(void) {}
#define ASSERT_RTNL() do {} while (0)
#endif
