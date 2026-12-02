/* Interrupt descriptor table and the common interrupt dispatcher. */
#include "arch.h"
#include "lib.h"
#include "sched.h"
#include "mm.h"
#include "fs.h"
#include "smp.h"
#include "prof.h"

struct idt_gate {
    uint16_t off_lo;
    uint16_t selector;
    uint8_t ist;
    uint8_t type;
    uint16_t off_mid;
    uint32_t off_hi;
    uint32_t zero;
} PACKED;

struct idt_ptr {
    uint16_t limit;
    uint64_t base;
} PACKED;

extern uint64_t isr_stub_table[256];
void syscall_dispatch(struct regs *r);

static struct idt_gate idt[256];
static irq_handler_t irq_handlers[16];

static const char *const exc_names[32] = {
    "Divide error", "Debug", "Non-maskable interrupt", "Breakpoint",
    "Overflow", "Bound range exceeded", "Invalid opcode", "Device not available",
    "Double fault", "Coprocessor segment overrun", "Invalid TSS", "Segment not present",
    "Stack-segment fault", "General protection fault", "Page fault", "Reserved",
    "x87 floating-point error", "Alignment check", "Machine check", "SIMD floating-point error",
    "Virtualization exception", "Control protection", "Reserved", "Reserved",
    "Reserved", "Reserved", "Reserved", "Reserved",
    "Hypervisor injection", "VMM communication", "Security exception", "Reserved",
};

const char *exception_name(uint64_t v)
{
    return v < 32 ? exc_names[v] : "Interrupt";
}

static void set_gate(int v, uint64_t handler, uint8_t type, uint8_t ist)
{
    idt[v].off_lo = handler & 0xFFFF;
    idt[v].selector = KERNEL_CS;
    idt[v].ist = ist;
    idt[v].type = type;
    idt[v].off_mid = (handler >> 16) & 0xFFFF;
    idt[v].off_hi = (uint32_t)(handler >> 32);
    idt[v].zero = 0;
}

void idt_init(void)
{
    for (int i = 0; i < 256; i++)
        set_gate(i, isr_stub_table[i], 0x8E, 0);      /* interrupt gate: IF cleared on entry */
    set_gate(2, isr_stub_table[2], 0x8E, 2);          /* NMI on its own stack          */
    set_gate(8, isr_stub_table[8], 0x8E, 1);          /* double fault on its own stack */
    set_gate(0x80, isr_stub_table[0x80], 0xEE, 0);    /* system calls, DPL 3           */

    idt_load();
}

/* The IDT is shared by every CPU; each one just loads it (WP-244). */
void idt_load(void)
{
    struct idt_ptr p = { sizeof idt - 1, (uint64_t)idt };
    __asm__ volatile("lidt %0" :: "m"(p));
}

void irq_register(int irq, irq_handler_t handler)
{
    irq_handlers[irq] = handler;
}

/* A user program crashed: report it like a Unix shell would. PERS_MONIS
 * programs have no handlers, so they are simply killed as before (WP-200);
 * PERS_LINUX programs get a real SIGSEGV/SIGILL/SIGFPE/SIGTRAP that a
 * handler may catch (e.g. siglongjmp out of it). */
static void user_fault(struct regs *r)
{
    struct task *t = current;

    int sig = 11;                                     /* SIGSEGV (also #GP and anything else) */
    int code = 0;
    uint64_t addr = 0;
    if (r->int_no == 0 || r->int_no == 16 || r->int_no == 19) {
        sig = 8;                                      /* SIGFPE  */
        code = 1;                                     /* FPE_INTDIV, close enough for #DE */
    } else if (r->int_no == 6) {
        sig = 4;                                      /* SIGILL  */
        code = 1;                                     /* ILL_ILLOPC */
        addr = r->rip;
    } else if (r->int_no == 3 || r->int_no == 1) {
        sig = 5;                                      /* SIGTRAP */
        code = 1;                                     /* TRAP_BRKPT */
        addr = r->rip;
    } else if (r->int_no == 14) {
        addr = read_cr2();
        code = (r->err & 1) ? 2 : 1;                   /* SEGV_ACCERR : SEGV_MAPERR */
    }

    /* Caught Linux faults (e.g. JVM HotSpot implicit null checks & safepoint polls)
     * are normal runtime events; only log uncaught crashes to avoid serial I/O stalls. */
    bool caught = (t->personality == PERS_LINUX && t->sighand &&
                   sig >= 1 && sig <= NSIG && t->sighand->action[sig].handler > 1);
    if (!caught) {
        kprintf("\x1b[1;31m%s[%d]: %s", t->name, t->pid, exception_name(r->int_no));
        if (r->int_no == 14)
            kprintf(" at %p (%s, %s)", (void *)addr,
                    (r->err & 2) ? "write" : "read",
                    (r->err & 1) ? "protection violation" : "page not mapped");
        kprintf(", rip=%p", (void *)r->rip);
        if (t->mm) {   /* which mapping was the code in? (shared libraries: name + file offset) */
            struct vma *v = vma_find(t, r->rip);
            if (v)
                kprintf(" [%s+%p]", v->ino ? v->ino->name : "anon", (void *)(r->rip - v->start + v->off));
        }
        kprintf("\x1b[0m\n");
    }

    if (t->personality == PERS_LINUX) {
        struct minimal_siginfo si = { .code = code, .addr = addr };
        signal_send_thread(t, sig, &si);
        return;
    }
    task_exit(128 + sig);
}

static void isr_dispatch_locked(struct regs *r)
{
    uint64_t v = r->int_no;
    bool from_user = (r->cs & 3) == 3;

    if (v < 32) {
        /* Copy-on-write: a write fault (err bit 1) on a present page (err bit 0)
         * whose PTE carries PTE_COW is resolved here and execution resumes at the
         * faulting instruction - whether the fault came from user mode or from the
         * kernel writing into a user buffer on its behalf (e.g. a syscall that
         * didn't pre-resolve it through uok()/vmm_user_ok). Everything else keeps
         * today's behaviour. */
        if (v == 14 && current && current->pid > 0) {
            uint64_t fault_va = read_cr2();
            bool write = r->err & 2;
            bool present = r->err & 1;
            if (fault_va < USER_TOP) {
                uint64_t f0 = rdtsc(), fb0 = current->blocked_cyc;
                if (present && write && vmm_resolve_cow(current->mm->pml4, fault_va)) {
                    prof_fault(rdtsc() - f0);
                    return;
                }
                /* WP-246: a fault that is already resolved. Either another CPU upgraded the PTE (COW resolved,
                 * mprotect widened) after this CPU cached the old permissions, or another CPU of the same
                 * address space faulted the very same page in while this CPU waited for the BKL. The CPU
                 * dropped any stale entry on the fault, so simply retrying the access is correct. */
                if (current->mm) {
                    uint64_t pe = vmm_query(current->mm->pml4, fault_va);
                    if ((pe & PTE_P) && (!(r->err & 2) || (pe & PTE_W)) && (!(r->err & 16) || !(pe & PTE_NX)) &&
                        (!(r->err & 4) || (pe & PTE_U))) {
                        invlpg(fault_va);
                        return;
                    }
                }
                /* Demand paging (WP-193): a not-present fault (or a present
                 * write fault whose VMA prot was widened after mapping) inside
                 * a VMA is resolved here, whether taken in user mode or in
                 * kernel mode while a syscall copies to/from a user buffer
                 * that wasn't pre-faulted through vmm_user_ok(). */
                bool exec = !present && (r->err & (1ULL << 4));   /* I/D bit: instruction fetch */
                if (vmm_fault(current, fault_va, write, exec)) {
                    uint64_t fc = rdtsc() - f0, fbk = current->blocked_cyc - fb0;
                    prof_fault(fc > fbk ? fc - fbk : 0);
                    return;
                }
            }
        }
        if (from_user && current->pid > 0) {
            user_fault(r);
            goto out;
        }
        panic_regs(r, "%s in kernel mode", exception_name(v));
    } else if (v < 48) {
        int irq = (int)(v - 32);
        if (!smp_ioapic_active() && (irq == 7 || irq == 15)) {
            /* Spurious IRQ? Only real ones are set in the in-service register. */
            uint16_t port = irq == 7 ? 0x20 : 0xA0;
            outb(port, 0x0B);
            if (!(inb(port) & 0x80)) {
                if (irq == 15)
                    outb(0x20, 0x20);                 /* the master still saw the cascade */
                goto out;
            }
        }
        uint64_t q0 = rdtsc();
        if (irq_handlers[irq])
            irq_handlers[irq](r);
        if (irq != 0)
            pic_eoi(irq);                             /* IRQ 0 was acknowledged before the BKL wait */
        prof_irq(irq, rdtsc() - q0);
    } else if (v == 0x80) {
        uint64_t s0 = rdtsc(), sb0 = current->blocked_cyc;
        uint64_t nr = r->rax;
        bool lx = current->personality == PERS_LINUX;
        syscall_dispatch(r);
        uint64_t sc = rdtsc() - s0, sbk = current->blocked_cyc - sb0;
        prof_syscall(lx, nr, sc > sbk ? sc - sbk : 0);
    } else if (v == LAPIC_TIMER_VECTOR) {
        lapic_timer_irq();
        sched_tick_ap();                              /* WP-246: time slices on the APs */
        lapic_eoi();
    }                                                 /* 0xFF: LAPIC spurious, needs no EOI */
out:
    if (from_user)
        sched_user_return(r);
}

void pit_tick_early(void);

/* WP-246: the real entry point. A few vectors run without the Big Kernel Lock and touch only per-CPU data and
 * atomics; everything else takes the BKL (a no-op deepening if this CPU holds it already, e.g. an exception
 * or an interrupt inside a syscall) and runs the single-CPU kernel code unchanged. */
void isr_dispatch(struct regs *r)
{
    uint64_t v = r->int_no;
    if (v == 2 || v == 8 || v == 18)
        panic_regs(r, "%s", exception_name(v));        /* NMI outside a panic stop, double fault, machine check */
    if (v == RESCHED_VECTOR) {
        this_cpu()->resched_ipis++;
        lapic_eoi();                                   /* the idle loop looks for work when hlt returns */
        return;
    }
    if (v == TLBFLUSH_VECTOR) {
        tlb_ipi_handler();
        lapic_eoi();
        return;
    }
    if (v == CALLFUNC_VECTOR) {
        callfunc_ipi_handler();
        lapic_eoi();
        return;
    }
    if (v == LAPIC_SPURIOUS_VECTOR)
        return;
    if (v == LAPIC_TIMER_VECTOR && !(r->cs & 3) && current && current->pid == 0) {
        lapic_timer_irq();                             /* idle AP: nothing to account, wake from hlt */
        lapic_eoi();
        return;
    }
    if (v == LAPIC_TIMER_VECTOR && (r->cs & 3) == 3 && current && current->pid != 0) {
        /* An AP tick in user mode: charge the task and look at the slice without the BKL (per-CPU data and
         * a statistics counter only). Only an expired slice or a requested reschedule enters the kernel. */
        struct cpu *c = this_cpu();
        lapic_timer_irq();
        current->cpu_ticks++;
        lapic_eoi();
        if (!c->need_resched && timer_ticks() - c->slice_start < TIME_SLICE_MS)
            return;
        bkl_enter(BKL_CTX_VECTOR(v));
        c->need_resched = true;
        sched_user_return(r);
        bkl_exit();
        return;
    }
    if (v == 0x80 && current && current->pid > 0 && vdso_fast_syscall(r))
        return;                                        /* WP-247/303: lock-free fast syscalls never wait for the BKL */
    if (v == 14 && (r->cs & 3) == 3 && current && current->pid > 0 && current->mm) {
        uint64_t fault_va = read_cr2();
        if (fault_va < USER_TOP && vmm_fault_fast(current, fault_va, r->err))
            return;                                    /* WP-300: user page fault resolved without the BKL */
    }
    if (v == 32)
        pit_tick_early();                              /* the clock and the PIC must not wait for the BKL */

    uint64_t ctx;
    if (v == 0x80)
        ctx = BKL_CTX_SYSCALL(current && current->personality == PERS_LINUX, r->rax);
    else
        ctx = BKL_CTX_VECTOR(v);
    if (v == 32) {
        /* WP-247: the BSP tick never spins on the BKL. Busy lock: owe the tick work and go on; the next BSP entry
         * that gets the lock (or the next tick) runs it once. Only after TICK_DEFER_MAX_MS, or when the tick
         * interrupted the idle loop (nothing else to do there), it waits as before. */
        if (!bkl_trylock(ctx)) {
            uint64_t now = timer_ticks();
            if (!tick_work_pending) {
                tick_pend_since = now;
                __atomic_store_n(&tick_work_pending, 1, __ATOMIC_RELEASE);
            }
            if ((r->cs & 3) == 3 && now - tick_pend_since < TICK_DEFER_MAX_MS) {
                st_tick_deferred++;
                return;
            }
            st_tick_forced++;
            bkl_enter(ctx);
        }
    } else {
        bkl_enter(ctx);
    }
    if (tick_work_pending && v != 32 && this_cpu()->id == 0 && this_cpu()->bkl_depth == 1) {
        __atomic_store_n(&tick_work_pending, 0, __ATOMIC_RELEASE);
        sched_tick(r);                                 /* the owed tick work, once */
    }
    isr_dispatch_locked(r);
    bkl_exit();
}
