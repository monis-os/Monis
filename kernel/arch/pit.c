/* 8253/8254 programmable interval timer: the system tick. */
#include "arch.h"
#include "sched.h"
#include "smp.h"

static volatile uint64_t ticks;
static uint32_t pit_hz = 1000;

/* Lost-tick recovery. Kernel code runs with interrupts off, and the PIC holds at most one pending IRQ0, so a
 * kernel path that keeps IF clear for several milliseconds (a GPU wait, a big copy) used to drop ticks for
 * good: every clock in the system, the Linux programs' CLOCK_MONOTONIC included, then ran slow (games in slow
 * motion, frame counters reading high). Each tick now measures the TSC time since the previous one and adds
 * the ticks that were missed. Late/early jitter cancels through the accumulator; the TSC length of one tick
 * is refined from normal intervals so a small calibration error cannot make the clock drift. */
static uint64_t pt_last, pt_per, pt_sum, pt_cnt;
static int64_t pt_acc;
uint64_t pit_lost_ticks;

static uint64_t pit_ticks_elapsed(void)
{
    if (!cpu.tsc_mhz)
        return 1;
    uint64_t t = rdtsc();
    if (!pt_per)
        pt_per = (uint64_t)cpu.tsc_mhz * 1000000ULL / pit_hz;
    uint64_t add = 1;
    if (pt_last && t > pt_last) {
        uint64_t d = t - pt_last;
        if (d > pt_per / 2 && d < pt_per + pt_per / 2) {      /* normal interval: refine the tick length */
            pt_sum += d;
            if (++pt_cnt == 4096) {
                pt_per = (pt_per * 3 + pt_sum / pt_cnt) / 4;
                pt_sum = pt_cnt = 0;
            }
        }
        pt_acc += (int64_t)d - (int64_t)pt_per;
        if (pt_acc >= (int64_t)pt_per) {
            uint64_t extra = (uint64_t)pt_acc / pt_per;
            if (extra <= 60000) {                              /* > 1 min would be a TSC glitch: ignore it */
                add += extra;
                pit_lost_ticks += extra;
                pt_acc -= (int64_t)(extra * pt_per);
            } else {
                pt_acc = 0;
            }
        }
        if (pt_acc < -(int64_t)(pt_per / 2))
            pt_acc = -(int64_t)(pt_per / 2);
    }
    pt_last = t;
    return add;
}

void pit_tick_early(void)
{
    uint64_t now = __atomic_add_fetch(&ticks, pit_ticks_elapsed(), __ATOMIC_RELAXED);
    pic_eoi(0);
    vdso_tick(now);                       /* WP-247: vvar page for the vDSO, lock free */
}

static void pit_irq(struct regs *r)
{
    /* WP-246: ticks++ and the PIC EOI happened in pit_tick_early(), before the BKL wait */
    __atomic_store_n(&tick_work_pending, 0, __ATOMIC_RELEASE);   /* WP-247: this run pays any owed tick work */
    sched_tick(r);
}

void pit_init(uint32_t hz)
{
    pit_hz = hz ? hz : 1000;
    uint32_t divisor = 1193182 / hz;
    outb(0x43, 0x34);                     /* channel 0, lo/hi byte, rate generator */
    outb(0x40, divisor & 0xFF);
    outb(0x40, (divisor >> 8) & 0xFF);
    irq_register(0, pit_irq);
    pic_unmask(0);
}

uint64_t timer_ticks(void)
{
    return ticks;
}
