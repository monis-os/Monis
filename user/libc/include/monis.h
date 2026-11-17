/* Monis-specific system interfaces. */
#ifndef _MONIS_H
#define _MONIS_H

#include <stdint.h>
#include <stddef.h>
#include <sys/types.h>
#include <monis/abi.h>

int64_t uptime_ms(void);
int sysinfo(struct sysinfo *info);
int proclist(struct procinfo *buf, int max);
int64_t gettime(struct rtc_time *tm);
int settime(int64_t epoch, uint32_t ntp_ip);    /* set the wall clock (UTC) and the CMOS RTC */
int64_t tz_call(int op, long arg, long n);   /* TZ_GET (buf, n) / TZ_SET (name) / TZ_LAST_SYNC */
int tz_local_offset(int64_t utc);           /* seconds east of UTC in the current zone (TZif from the initrd) */
int tz_apply(const char *name, int how);   /* kernel zone + /linux/etc/localtime + tz= in /home/.settings; 0 or -1 */
int tz_get_name(char *buf, size_t n);
int settings_get(const char *key, char *out, size_t n);   /* /home/.settings: 0 when found */
int settings_set(const char *key, const char *val);       /* replace or append one key */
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
int bt_sys(int op, void *arg, int count);
const char *sound_name(int id);               /* WP-293: name of system sound id SND_*, NULL past the end */
int sound_play(const char *name);            /* "startup" "unlock" "lock" "notify" "error" "tick" "trash" "usb_in" "usb_out" "wifi" "shot" "lowbat" "shutdown" "win_open" "win_close" "win_min" "win_restore" "menu_open" "menu_select" "click" "warning" "question" "info" "wifi_off" "complete" */
long audio(int op, long arg, long count);   /* AUDIO_* in <monis/abi.h>; arg is a pointer cast to long */

#endif
