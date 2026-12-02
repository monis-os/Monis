/* 8253/8254 programmable interval timer: the system tick. */
#include "arch.h"
#include "sched.h"
#include "smp.h"

static volatile uint64_t ticks;

void pit_tick_early(void)
{
    uint64_t now = __atomic_add_fetch(&ticks, 1, __ATOMIC_RELAXED);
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
