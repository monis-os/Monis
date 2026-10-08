/* 8253/8254 programmable interval timer: the system tick. */
#include "arch.h"
#include "sched.h"

static volatile uint64_t ticks;

void pit_tick_early(void)
{
    __atomic_add_fetch(&ticks, 1, __ATOMIC_RELAXED);
    pic_eoi(0);
}

static void pit_irq(struct regs *r)
{
    /* WP-246: ticks++ and the PIC EOI happened in pit_tick_early(), before the BKL wait */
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
