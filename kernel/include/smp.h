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

typedef struct { volatile uint32_t v; } spinlock_t;
#define SPINLOCK_INIT { 0 }

/* WP-311: Per-CPU runqueue for O(1) scheduling and cacheline-isolated work stealing */
struct runqueue {
    spinlock_t lock;
    struct task *head;
    struct task *tail;
    uint32_t count;
    uint64_t enqueues;
    uint64_t dequeues;
    uint64_t steals_out;
    uint64_t steals_in;
};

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
    /* WP-246 (stage 2) */
    uint32_t bkl_depth;               /* BKL nesting of the task running here (swapped by schedule()) */
    volatile uint32_t idle_flag;      /* 1 while this CPU sits in hlt without the BKL (kick target)     */
    volatile uint32_t flush_pending;  /* TLB shootdown requested by the BKL holder                      */
    volatile uint32_t resched_ipis;   /* reschedule IPIs received (statistics)                          */
    volatile uint32_t kicked;         /* a wakeup is waiting for this idle CPU (set by sched_kick) */
    uint32_t idle_gen;                /* WP-247: sched_gen as of the last schedule() that found nothing to run */
    /* WP-310 (stage 3d) */
    volatile uint64_t flush_va;       /* single-page invlpg target (TLB_FLUSH_ALL = reload CR3)         */
    void (* volatile cf_fn)(void *);  /* cross-CPU function call (vector 0xF2)                          */
    void * volatile cf_arg;
    volatile uint32_t cf_pending;
    volatile uint32_t callfunc_ipis;
    uint64_t sched_switches;          /* context switches executed on this CPU                          */
    uint64_t tasks_stolen;            /* runnable tasks stolen/migrated from another CPU                */
    /* WP-311: Per-CPU runqueue */
    struct runqueue rq;
    /* WP-312: Per-CPU RCU quiescent state tracking */
    uint64_t rcu_qs_seq;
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
bool smp_ioapic_active(void);         /* WP-310: true when IOAPIC redirection routing is active */
int  ioapic_route_isa_irq(uint8_t irq, uint8_t vector, int dest_cpu, bool masked);
int  ioapic_set_gsi(uint32_t gsi, uint8_t vector, uint32_t dest_apic_id, uint16_t flags, bool masked);

#define LAPIC_TIMER_VECTOR 0xFE
#define LAPIC_SPURIOUS_VECTOR 0xFF
#define LAPIC_TIMER_HZ 250

/* ---- WP-246 / WP-310: Big Kernel Lock, TLB shootdown, IPIs (kernel/arch/bkl.c) ---- */
#define RESCHED_VECTOR 0xF0
#define TLBFLUSH_VECTOR 0xF1
#define CALLFUNC_VECTOR 0xF2
#define TLB_FLUSH_ALL (~0ULL)

/* Entry context for the BKL statistics: kind in bits 56+, value below. */
#define BKL_CTX_SYSCALL(lx, nr) ((1ULL << 56) | ((uint64_t)(lx) << 48) | ((nr) & 0xFFFFFFFFULL))
#define BKL_CTX_VECTOR(v)       ((2ULL << 56) | (v))
#define BKL_CTX_IDLE            (3ULL << 56)
#define BKL_CTX_BOOT            (4ULL << 56)
#define BKL_CTX_RESUME          (5ULL << 56)    /* WP-247: re-entry after a hardware wait without the lock */
#define BKL_CTX_KTHREAD         (6ULL << 56)    /* WP-313: kernel threads */
#define BKL_CTX_SYS             BKL_CTX_KTHREAD

void bkl_enter(uint64_t ctx);         /* take the lock, or deepen the nesting if this CPU already holds it */
void bkl_exit(void);                  /* leave one level; the last one syncs TLB shootdowns and unlocks */
bool bkl_held(void);                  /* does this CPU hold the lock? */
int  bkl_stats_text(char *buf, size_t n);
extern volatile uint32_t smp_go;      /* set by the BSP when the scheduler may run on the APs */
void bkl_options(void);               /* bklwatch=<ms> boot option */

/* ---- WP-247: vDSO / vvar / lock-free time (kernel/arch/vdso.c) ---- */
struct task;
struct regs;
void vdso_init(void);                 /* after smp_init: image, vvar page, TSC decision */
void vdso_tick(uint64_t now);         /* BSP tick, before the BKL wait */
void vdso_wall_changed(void);         /* the wall clock was set */
int  vdso_map(struct task *scratch);  /* map vDSO + vvar into a new Linux image */
uint64_t vdso_base(void);             /* user address of the vDSO ELF header, 0 when there is none */
bool vdso_fast_syscall(struct regs *r);   /* time syscalls without the BKL; true when handled */
bool vdso_tsc_clock(void);
bool vdso_rdtscp(void);
bool smp_tsc_skew_ok(void);           /* every started AP measured a TSC skew below 2 us against the BSP */
extern uint64_t vdso_fast_calls;

void smp_ipi(int cpu, uint8_t vector);
bool bkl_trylock(uint64_t ctx);          /* WP-247: take the BKL only if it is free right now */
uint32_t bkl_drop(void);              /* WP-247: give the BKL back for a pure hardware wait; returns the depth to restore */
void bkl_retake(uint32_t depth);
void bkl_watch_hold(int delta);      /* WP-270: +1/-1 around a bounded hardware wait done with the BKL held: the watchdog stands down */
void bkl_pause(void);                 /* WP-247: for contexts that cannot sleep: give the BKL away for a moment, then take it back */
extern uint64_t st_tick_deferred, st_tick_forced, tick_pend_since;
#define TICK_DEFER_MAX_MS 10
bool sched_kick(struct task *t);     /* t became runnable: kick at most ONE idle CPU (its last one if idle); true = no need_resched needed on the waker */
extern volatile uint32_t sched_gen;   /* bumped when a READY task has no CPU told about it (idle CPUs compare before taking the BKL) */
extern volatile uint32_t tick_work_pending;   /* the BSP tick found the BKL busy: the tick work is owed */
void tlb_note(uint64_t pml4);         /* PTEs of this address space were removed or downgraded */
void tlb_note_page(uint64_t pml4, uint64_t va); /* WP-310: single-page invlpg shootdown when only 1 page changed */
void tlb_sync(void);                  /* shootdown for everything noted, then free the deferred frames */
bool tlb_defer_free(uint64_t phys);   /* true: the frame will be freed by tlb_sync() */
void tlb_ipi_handler(void);           /* vector 0xF1, lock free */
void tlb_flush_if_pending(void);      /* serviced from the BKL spin loop */
void callfunc_ipi_handler(void);      /* WP-310: vector 0xF2, lock free cross-CPU function call */
void callfunc_service_if_pending(void);
void smp_call_on_cpu(int cpu, void (*fn)(void *), void *arg, bool wait);
void smp_call_all_others(void (*fn)(void *), void *arg, bool wait);
extern uint64_t st_fast_pipes, st_work_steals;
extern int ncpu_slots;
struct mm;
void mm_cpu_enter(struct mm *mm);
void mm_cpu_leave(struct mm *mm);

/* ---- WP-250: leaf spinlocks for the allocators (pmm, kmalloc, runqueues, rcu) ----
 * IRQ safe (saves RFLAGS, cli) and test-and-set. A holder never takes the BKL, never sleeps and takes no other
 * lock except a lock further down the order: BKL -> heap -> pmm. The spin loop services a pending TLB
 * shootdown, so a CPU waiting here can never keep the BKL holder's tlb_sync() from finishing. */

static inline bool spin_trylock_irqsave(spinlock_t *l, uint64_t *fl)
{
    uint64_t flags;
    __asm__ volatile("pushfq; popq %0; cli" : "=r"(flags) : : "memory");
    if (!__atomic_exchange_n(&l->v, 1, __ATOMIC_ACQUIRE)) {
        *fl = flags;
        return true;
    }
    __asm__ volatile("pushq %0; popfq" : : "r"(flags) : "memory", "cc");
    return false;
}

static inline uint64_t spin_lock_irqsave(spinlock_t *l)
{
    uint64_t fl;
    __asm__ volatile("pushfq; popq %0; cli" : "=r"(fl) : : "memory");
    while (__atomic_exchange_n(&l->v, 1, __ATOMIC_ACQUIRE)) {
        while (__atomic_load_n(&l->v, __ATOMIC_RELAXED)) {
            __asm__ volatile("pause" ::: "memory");
            if (this_cpu()->flush_pending)
                tlb_flush_if_pending();
            if (this_cpu()->cf_pending)
                callfunc_service_if_pending();
        }
    }
    return fl;
}

static inline void spin_unlock_irqrestore(spinlock_t *l, uint64_t fl)
{
    __atomic_store_n(&l->v, 0, __ATOMIC_RELEASE);
    __asm__ volatile("pushq %0; popfq" : : "r"(fl) : "memory", "cc");
}
