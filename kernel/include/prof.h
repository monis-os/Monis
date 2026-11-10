#pragma once
/* WP-242: sampling profiler and always-on cycle accounting (/proc/profile, /proc/perf, /bin/prof). */
#include "types.h"
#include "arch.h"

void prof_init(void);
void prof_sample(struct regs *r);                 /* timer tick: record RIP and task (only while sampling) */
void prof_event(const char *fmt, ...) __attribute__((format(printf, 1, 2)));   /* milestone with a timestamp */
void prof_exec(const char *name, int pid);
void prof_window(const char *title, int pid);
void hang_watch_tick(uint64_t now);               /* WP-252: Firefox launch watchdog (kernel option ffwatch=<ms>, default 300000) */
bool prof_proc_refresh(const char *path);         /* open hook: (re)generates /proc/perf, /proc/profile[.start|.stop] */

/* exact accounting, called from the trap path (isr_dispatch) */
void prof_syscall(bool linux_abi, uint64_t nr, uint64_t cycles);
void prof_fault(uint64_t cycles);
void prof_irq(int irq, uint64_t cycles);
void prof_idle(uint64_t cycles);
uint64_t prof_irq_total(void);

/* timer tick parts */
enum { PT_USB, PT_NET, PT_AUDIO, PT_GUI, PT_TOTAL, PT_N };
void prof_tick_part(int part, uint64_t cycles);

/* compositor and framebuffer */
void prof_frame(uint64_t cycles, int area_px);
void prof_blit(uint64_t cycles, uint64_t bytes);

/* named kernel sections */
enum { PN_PCFILL, PN_USBREAD, PN_EXEC, PN_KMALLOC, PN_PMM, PN_N };
void prof_named(int which, uint64_t cycles, uint64_t amount);
