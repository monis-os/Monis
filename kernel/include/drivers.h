#pragma once
#include "types.h"
#include <monis/abi.h>

struct file;
struct term;

/* console.c: the boot console (VGA text mode, or text on the framebuffer);
 * row 0 is a status bar, the rest is a terminal */
void console_init(void);
void console_putc(char c);
void console_write(const char *s, size_t n);
void console_set_status(const char *text, uint8_t attr);
void console_scroll_view(int lines);
bool console_scrolled_back(void);
int console_rows(void);
int console_cols(void);
struct term *console_term(void);
void console_suspend(void);                  /* the GUI owns the screen from now on */

/* serial.c: COM1, used for logs when present */
void serial_init(void);
bool serial_present(void);
void serial_write(const char *s, size_t n);

/* keyboard.c: PS/2 keyboard, scancode set 1 */
void keyboard_init(int keymap, bool forced);
bool keyboard_keymap_forced(void);
void keyboard_set_keymap(int keymap);
int keyboard_get_keymap(void);
bool keyboard_caps_lock(void);
void keyboard_byte(uint8_t scancode);
int keyboard_mods(void);

/* mouse.c: PS/2 mouse / touchpad on the auxiliary port */
void mouse_init(void);
void mouse_byte(uint8_t b);
bool mouse_touchpad_enabled(void);
void mouse_touchpad_toggle(void);

/* i2c_hid.c: Intel LPSS DesignWare I2C + HID-over-I2C touchpad (WP-301) */
void i2c_hid_init(void);
void i2c_hid_poll(void);

/* nvme.c: PCIe NVMe 1.4 Storage Driver */
void nvme_init(void);

/* tty.c: see tty.h for the per-terminal API */
void tty_init(void);
ssize_t tty_read(struct file *f, void *buf, size_t n);
ssize_t tty_write(struct file *f, const void *buf, size_t n);
int tty_ioctl(struct file *f, uint64_t req, uint64_t arg);
void tty_status_tick(void);

/* rtc.c: CMOS real-time clock */
void rtc_init(void);
uint64_t rtc_now(void);                  /* UTC epoch seconds */
uint64_t rtc_now_ms(void);
void rtc_set(uint64_t epoch, bool from_ntp);   /* set the wall clock and the CMOS RTC */
uint64_t rtc_last_sync(void);
int rtc_tz_set(const char *name, int how); /* IANA name, loads the TZif file: 0 or -errno */
void rtc_tz_name(char *buf, size_t n);
int rtc_tz_offset(uint64_t utc);          /* seconds east of UTC at that instant */
uint64_t rtc_local(uint64_t utc);        /* shifted by the zone offset, for display */
uint64_t rtc_local_now(void);
void rtc_to_time(uint64_t epoch, struct rtc_time *t);
uint64_t rtc_from_time(const struct rtc_time *t);

/* power.c */
#include "power.h"
