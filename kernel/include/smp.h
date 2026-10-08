#pragma once
/* WP-244: SMP stage 1. Per-CPU data, LAPIC access and application processor (AP) bring-up.
 * In S1 the APs only come online and idle (their LAPIC timer ticks); no task ever runs on them. */
#include "types.h"
#include "arch.h"

#define MAX_CPUS 64

/* The TSS layout the CPU defines (long mode). */
struct tss64 {
    uint32_t reserved0;
    uint64_t rsp[3];
    uint64_t reserved1;
    uint64_t ist[7];
    uint64_t reserved2;
    uint16_t reserved3;
    uint16_t iomap_base;
} PACKED;

struct task;

/* One per CPU. The kernel's GS base points at it while in kernel mode (swapgs on every
 * user <-> kernel transition). The first fields are used by isr.asm through fixed gs: offsets. */
struct cpu {
    struct cpu *self;                 /* 0:  gs:0 yields the pointer to this struct               */
    struct task *cur;                 /* 8:  the task running on this CPU (`current`)             */
    uint64_t kstack_top;              /* 16: where `syscall` switches stacks (= TSS rsp0)         */
    uint64_t user_rsp;                /* 24: user rsp stash of the `syscall` entry                */
    struct task *idle;                /* 32: this CPU's idle task                                 */
    uint64_t slice_start;             /* 40 */
    uint32_t need_resched;            /* 48 */
    int32_t id;                       /* 52: logical index (0 = the boot CPU)                     */
    uint32_t apic_id;                 /* 56 */
    volatile uint32_t started;        /* 60: the AP reached its trampoline                        */
    volatile uint32_t online;         /* 64: ap_main finished its setup                           */
    uint32_t pad0;
    volatile uint64_t lapic_ticks;    /* 72: LAPIC timer interrupts counted on this CPU           */
    uint64_t gdt[7];
    struct tss64 tss;
    uint8_t *df_stack;                /* IST1 */
    uint8_t *nmi_stack;               /* IST2 */
    uint8_t *idle_stack;              /* base of the idle/boot stack */
    uint64_t idle_stack_size;
};

#define CPU_OFF_SELF        0
#define CPU_OFF_CUR         8
#define CPU_OFF_KSTACK_TOP  16
#define CPU_OFF_USER_RSP    24

extern struct cpu cpus[MAX_CPUS];
extern int ncpus_online;              /* CPUs that run code (the BSP counts) */
extern int ncpus_found;               /* CPUs the firmware listed */

static inline struct cpu *this_cpu(void)
{
    struct cpu *c;
    __asm__ volatile("movq %%gs:0, %0" : "=r"(c));
    return c;
}

/* Linux-visible CPU count: a single function so S2 can flip it (tasks still run on the BSP only). */
int smp_cpus_for_tasks(void);

/* gdt.c: load this CPU's GDT/TSS, reload segments and point GS at the struct. */
void gdt_load_cpu(struct cpu *c);
void idt_load(void);

/* cpu.c: the per-CPU part of CPU setup (CR0/CR4, EFER, STAR/LSTAR/SFMASK, PAT, MXCSR, FPU). */
void cpu_setup_percpu(void);

/* smp.c */
void smp_early_init(void);            /* very first thing in kmain: BSP GS base */
void smp_init(void);                  /* after TSC calibration: MADT, LAPIC, start the APs */
void smp_publish(void);               /* refresh /proc/smp and /proc/cpuinfo */
int  smp_cpuinfo_text(char *buf, size_t n, bool linux_format);
int  smp_proc_text(char *buf, size_t n);
const char *smp_apic_mode(void);
void smp_panic_stop(void);            /* NMI every other CPU */
void lapic_timer_irq(void);           /* vector 0xFE handler */
void lapic_eoi(void);

#define LAPIC_TIMER_VECTOR 0xFE
#define LAPIC_SPURIOUS_VECTOR 0xFF
#define LAPIC_TIMER_HZ 250
