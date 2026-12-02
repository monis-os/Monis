#ifndef _LINUXKPI_DELAY_H
#define _LINUXKPI_DELAY_H

#include <linux/types.h>

void lkpi_udelay(unsigned long us);
void lkpi_mdelay(unsigned long ms);
void lkpi_msleep(unsigned int ms);
void lkpi_poll_once(void);

#define udelay(us) lkpi_udelay(us)
#define mdelay(ms) lkpi_mdelay(ms)
#define msleep(ms) lkpi_msleep(ms)
#define usleep_range(min, max) do { \
    if ((min) >= 1000) lkpi_msleep(((min) + 999) / 1000); \
    else { lkpi_poll_once(); lkpi_udelay(min); } \
} while (0)
#define fsleep(us) do { if ((us) >= 1000) lkpi_msleep((us)/1000); else lkpi_udelay(us); } while (0)
#define msleep_interruptible(ms) (lkpi_msleep(ms), 0)

#endif /* _LINUXKPI_DELAY_H */
