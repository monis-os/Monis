/* Monis-specific system interfaces. */
#ifndef _MONIS_H
#define _MONIS_H

#include <stdint.h>
#include <sys/types.h>
#include <monis/abi.h>

int64_t uptime_ms(void);
int sysinfo(struct sysinfo *info);
int proclist(struct procinfo *buf, int max);
int64_t gettime(struct rtc_time *tm);
int settime(int64_t epoch, uint32_t ntp_ip);    /* set the wall clock (UTC) and the CMOS RTC */
int64_t tz_call(int op, long arg);          /* TZ_GET / TZ_SET / TZ_LAST_SYNC */       /* returns seconds since 1970 */
int power(int cmd);                          /* POWER_REBOOT / POWER_OFF */
int ioctl(int fd, unsigned long req, unsigned long arg);
int tty_getmode(void);                       /* mode bits of stdin's tty */
int tty_setmode(int mode);
int tty_winsize(int *rows, int *cols);
int uname(struct utsname *u);
int64_t klog_read(char *buf, uint64_t off, uint64_t n);
void yield(void);
int msleep(unsigned int ms);
int monis_sync(void);                         /* save /home now */
int storage_info(struct storage_info *si);
int sys_win_create(const struct win_desc *d);
int sys_win_present(int id, const struct win_blit *b);
int sys_win_event(int id, struct win_event *ev, int timeout_ms);
int sys_win_ctl(int id, int op, unsigned long arg);
int netinfo(struct netinfo *ni);
int wifi(int op, void *arg, int count);
long audio(int op, long arg, long count);   /* AUDIO_* in <monis/abi.h>; arg is a pointer cast to long */

#endif
