/* WP-246: SMP stage 2. The Big Kernel Lock, TLB shootdown and the reschedule kick.
 *
 * Invariant: at most one CPU executes kernel code at a time. Whoever does holds the BKL, so every
 * "interrupts are off, nobody else is running" assumption of the single-CPU kernel stays true. User code
 * runs on all CPUs in parallel. The lock is a fair ticket spinlock with an owner CPU id; the nesting depth
 * is per task (task->bkl_depth, mirrored in struct cpu while the task runs) because schedule() keeps the
 * lock held across a task switch.
 *
 * Code that runs WITHOUT the lock and therefore touches nothing but its own per-CPU data and atomics:
 * the TLB shootdown IPI (0xF1), the reschedule IPI (0xF0), the panic NMI, the idle AP's LAPIC timer tick
 * and the spin loop of bkl_enter itself. */
#include "smp.h"
#include "sched.h"
#include "mm.h"
#include "lib.h"
#include "hw.h"
#include "drivers.h"
#include "arch.h"
#include "multiboot2.h"

extern int ncpu_slots;                 /* smp.c: cpus[0..n) have been used */
extern bool in_panic;

static volatile uint32_t bkl_next;
static volatile uint32_t bkl_serving;
static volatile int bkl_owner = -1;
static volatile uint64_t bkl_owner_ctx;
static uint64_t bkl_t_acq;
static int bkl_cur_site;

/* ---- statistics (written only by the lock holder) ---- */
#define NSITES 256
struct bkl_site { uint64_t ctx, count, spin, hold; };
static struct bkl_site sites[NSITES];
static uint64_t st_acq, st_contended, st_spin, st_spin_max, st_hold, st_hold_max;
static uint64_t st_shootdowns, st_shoot_cycles, st_shoot_ipis, st_shoot_invlpg, st_kicks, st_deferred_frames, st_try_fail;
static uint64_t st_callfunc_ipis;
uint64_t st_fast_pipes, st_work_steals;
static uint64_t st_hist[7];
uint64_t st_tick_deferred, st_tick_forced, tick_pend_since;      /* WP-247: BSP ticks that found the BKL busy / had to wait after all */

static int site_for(uint64_t ctx)
{
    unsigned h = (unsigned)((ctx ^ (ctx >> 17) ^ (ctx >> 41)) * 2654435761u) % NSITES;
    for (int k = 0; k < NSITES; k++) {
        struct bkl_site *s = &sites[(h + (unsigned)k) % NSITES];
        if (s->count == 0 || s->ctx == ctx) {
            s->ctx = ctx;
            return (int)((h + (unsigned)k) % NSITES);
        }
    }
    return 0;      /* table full: lump into slot 0 */
}

/* ---- tiny lock for raw diagnostics from lock-free paths ---- */
static volatile int raw_lock;
static void raw_print(const char *s)
{
    while (__atomic_exchange_n(&raw_lock, 1, __ATOMIC_ACQUIRE))
        cpu_relax();
    serial_write(s, strlen(s));
    __atomic_store_n(&raw_lock, 0, __ATOMIC_RELEASE);
}

static volatile int wd_hold;           /* WP-270: >0 while the owner waits on hardware with a timeout (USB bulk wait) */

void bkl_watch_hold(int delta)
{
    __atomic_fetch_add(&wd_hold, delta, __ATOMIC_RELAXED);
}

static uint64_t watch_ms = 2000;       /* bklwatch=<ms> overrides; always on */

void bkl_options(void)
{
    char v[12];
    if (cmdline_get("bklwatch", v, sizeof v)) {
        uint64_t n = 0;
        for (const char *s = v; *s >= '0' && *s <= '9'; s++)
            n = n * 10 + (uint64_t)(*s - '0');
        if (n >= 100)
            watch_ms = n;
    }
}

static uint64_t watchdog_cycles(void)
{
    return cpu.tsc_mhz ? (uint64_t)cpu.tsc_mhz * 1000ULL * watch_ms : 0;
}

static void ctx_text(uint64_t ctx, char *out, size_t n)
{
    switch (ctx >> 56) {
    case 1: ksnprintf(out, n, "%s syscall %lu", ((ctx >> 48) & 0xFF) ? "linux" : "monis", (unsigned long)(ctx & 0xFFFFFFFFULL)); break;
    case 2: ksnprintf(out, n, "vector 0x%lx", (unsigned long)(ctx & 0xFFFF)); break;
    case 3: ksnprintf(out, n, "idle wake"); break;
    case 4: ksnprintf(out, n, "boot"); break;
    case 5: ksnprintf(out, n, "resume after usb wait"); break;
    case 6: ksnprintf(out, n, "kthread"); break;
    default: ksnprintf(out, n, "?"); break;
    }
}

static NORETURN void bkl_watchdog(struct cpu *c, uint64_t waited)
{
    char buf[384], ctx[48];
    int owner = bkl_owner;
    ctx_text(bkl_owner_ctx, ctx, sizeof ctx);
    struct task *ot = (owner >= 0 && owner < ncpu_slots) ? cpus[owner].cur : NULL;
    ksnprintf(buf, sizeof buf,
              "\nBKL WATCHDOG: CPU %d spun %lu ms; owner CPU %d, entered via %s, owner task %d (%s) a1=%lx a2=%lx a3=%lx mm_lock=%d\n",
              c->id, (unsigned long)(waited / ((uint64_t)cpu.tsc_mhz * 1000)), owner, ctx,
              ot ? ot->pid : -1, ot ? ot->name : "?",
              ot ? (unsigned long)ot->last_a1 : 0UL,
              ot ? (unsigned long)ot->last_a2 : 0UL,
              ot ? (unsigned long)ot->last_a3 : 0UL,
              (ot && ot->mm) ? (int)ot->mm->lock_owner : -1);
    raw_print(buf);
    for (int i = 0; i < ncpu_slots; i++) {
        if (!cpus[i].online)
            continue;
        struct task *ct = cpus[i].cur;
        ksnprintf(buf, sizeof buf, "  CPU %d: pid=%d (%s) bkl_d=%u flush=%u idle=%u\n",
                  i, ct ? ct->pid : -1, ct ? ct->name : "?",
                  cpus[i].bkl_depth, cpus[i].flush_pending, cpus[i].idle_flag);
        raw_print(buf);
    }
    panic("BKL watchdog: CPU %d waited more than %lu ms; held by CPU %d (%s)", c->id, (unsigned long)watch_ms, owner, ctx);
}

bool bkl_held(void)
{
    return bkl_owner == this_cpu()->id;
}

/* The lock was just granted to this CPU: owner, statistics (t0 = start of the wait, t1 = grant). */
static void bkl_acquired(struct cpu *c, uint64_t ctx, uint64_t t0, uint64_t t1, bool contended)
{
    bkl_owner = c->id;
    bkl_owner_ctx = ctx;
    bkl_t_acq = t1;
    c->bkl_depth = 1;

    uint64_t spin = t1 - t0;
    st_acq++;
    if (contended)
        st_contended++;
    st_spin += spin;
    if (spin > st_spin_max)
        st_spin_max = spin;
    int si = site_for(ctx);
    sites[si].count++;
    sites[si].spin += spin;
    bkl_cur_site = si;
}

void bkl_enter(uint64_t ctx)
{
    struct cpu *c = this_cpu();
    if (bkl_owner == c->id) {
        c->bkl_depth++;
        return;
    }
    uint64_t fl;
    __asm__ volatile("pushfq; pop %0; cli" : "=r"(fl) :: "memory");
    uint64_t t0 = rdtsc();
    uint64_t limit = watchdog_cycles();
    uint32_t my = __atomic_fetch_add(&bkl_next, 1, __ATOMIC_ACQUIRE);
    bool contended = __atomic_load_n(&bkl_serving, __ATOMIC_ACQUIRE) != my;
    if (!contended) {
        bkl_acquired(c, ctx, t0, rdtsc(), false);
        if (fl & 0x200)
            __asm__ volatile("sti" ::: "memory");
        return;
    }
    if (fl & 0x200)
        __asm__ volatile("sti" ::: "memory");
    uint32_t spins = 0;
    uint64_t tw = t0;
    while (__atomic_load_n(&bkl_serving, __ATOMIC_ACQUIRE) != my) {
        cpu_relax();
        if (c->flush_pending)
            tlb_flush_if_pending();
        if (c->cf_pending)
            callfunc_service_if_pending();
        if (limit && (++spins & 0x3FF) == 0 && !in_panic) {
            if (__atomic_load_n(&wd_hold, __ATOMIC_RELAXED))
                tw = rdtsc();                   /* WP-270: the owner is in a bounded hardware wait: restart the clock */
            else if (rdtsc() - tw > limit)
                bkl_watchdog(c, rdtsc() - t0);
        }
    }
    __asm__ volatile("cli" ::: "memory");
    bkl_acquired(c, ctx, t0, rdtsc(), contended);
    if (fl & 0x200)
        __asm__ volatile("sti" ::: "memory");
}

/* WP-247: let go of the lock completely (all nesting levels) while this CPU only polls hardware, and take it back
 * afterwards. Returns the saved nesting depth, or 0 when this CPU did not hold the lock (nothing to give back).
 * Callers must touch no BKL-protected state between bkl_drop() and bkl_retake(), and must revalidate anything
 * they read before the drop. */
uint32_t bkl_drop(void)
{
    struct cpu *c = this_cpu();
    if (bkl_owner != c->id)
        return 0;
    uint32_t d = c->bkl_depth;
    c->bkl_depth = 1;
    bkl_exit();
    return d;
}

void bkl_retake(uint32_t depth)
{
    if (!depth)
        return;
    bkl_enter(BKL_CTX_RESUME);
    this_cpu()->bkl_depth = depth;
}

void bkl_pause(void)
{
    uint32_t d = bkl_drop();
    for (int i = 0; i < 200; i++) {
        cpu_relax();
        tlb_flush_if_pending();
    }
    irq_window();
    bkl_retake(d);
}

/* WP-247: take the lock only if nobody holds or waits for it (the BSP tick must never spin). */
bool bkl_trylock(uint64_t ctx)
{
    struct cpu *c = this_cpu();
    if (bkl_owner == c->id) {
        c->bkl_depth++;
        return true;
    }
    uint32_t s = __atomic_load_n(&bkl_serving, __ATOMIC_ACQUIRE);
    uint32_t expect = s;
    uint64_t t0 = rdtsc();
    if (!__atomic_compare_exchange_n(&bkl_next, &expect, s + 1, false, __ATOMIC_ACQUIRE, __ATOMIC_RELAXED)) {
        st_try_fail++;
        return false;
    }
    bkl_acquired(c, ctx, t0, rdtsc(), false);
    return true;
}

void bkl_exit(void)
{
    struct cpu *c = this_cpu();
    if (bkl_owner != c->id)
        panic("bkl_exit on CPU %d without the lock (owner %d)", c->id, bkl_owner);
    if (--c->bkl_depth)
        return;
    tlb_sync();
    uint64_t hold = rdtsc() - bkl_t_acq;
    st_hold += hold;
    if (hold > st_hold_max)
        st_hold_max = hold;
    {   /* WP-247: hold-time histogram: <10us <100us <1ms <10ms <100ms <1s >=1s */
        uint64_t us = hold / (cpu.tsc_mhz ? cpu.tsc_mhz : 1);
        int b = us < 10 ? 0 : us < 100 ? 1 : us < 1000 ? 2 : us < 10000 ? 3 : us < 100000 ? 4 : us < 1000000 ? 5 : 6;
        st_hist[b]++;
    }
    sites[bkl_cur_site].hold += hold;
    uint64_t fl;
    __asm__ volatile("pushfq; pop %0; cli" : "=r"(fl) :: "memory");
    bkl_owner = -1;
    __atomic_store_n(&bkl_serving, bkl_serving + 1, __ATOMIC_RELEASE);
    if (fl & 0x200)
        __asm__ volatile("sti" ::: "memory");
}

int bkl_stats_text(char *buf, size_t n)
{
    uint64_t mhz = cpu.tsc_mhz ? cpu.tsc_mhz : 1;
    int w = ksnprintf(buf, n,
        "bkl: acquisitions %lu, contended %lu, spin %lu us total, max spin %lu us, hold %lu us total, max hold %lu us\n"
        "tlb: shootdowns %lu (%lu ipis, %lu invlpg, %lu us), deferred frees %lu; resched kicks %lu; callfunc ipis %lu\n",
        (unsigned long)st_acq, (unsigned long)st_contended, (unsigned long)(st_spin / mhz),
        (unsigned long)(st_spin_max / mhz), (unsigned long)(st_hold / mhz), (unsigned long)(st_hold_max / mhz),
        (unsigned long)st_shootdowns, (unsigned long)st_shoot_ipis, (unsigned long)st_shoot_invlpg,
        (unsigned long)(st_shoot_cycles / mhz),
        (unsigned long)st_deferred_frames, (unsigned long)st_kicks, (unsigned long)st_callfunc_ipis);
    w += ksnprintf(buf + w, n - w,
        "hold histogram: <10us %lu, <100us %lu, <1ms %lu, <10ms %lu, <100ms %lu, <1s %lu, >=1s %lu\n"
        "tick: deferred %lu, forced to wait %lu; trylock failures %lu; vdso fast syscalls %lu; fast page faults %lu; fast pipes %lu; work steals %lu\n",
        (unsigned long)st_hist[0], (unsigned long)st_hist[1], (unsigned long)st_hist[2], (unsigned long)st_hist[3],
        (unsigned long)st_hist[4], (unsigned long)st_hist[5], (unsigned long)st_hist[6],
        (unsigned long)st_tick_deferred, (unsigned long)st_tick_forced, (unsigned long)st_try_fail,
        (unsigned long)vdso_fast_calls, (unsigned long)st_fast_faults, (unsigned long)st_fast_pipes,
        (unsigned long)st_work_steals);
    /* top 5 entry points by total spin time (the waiters) and by hold time (the holders) */
    for (int pass = 0; pass < 2; pass++) {
        w += ksnprintf(buf + w, n - w, pass ? "top holders (hold us / count):\n" : "top waiters (spin us / count):\n");
        bool used[NSITES] = { 0 };
        for (int k = 0; k < 5; k++) {
            int best = -1;
            uint64_t bv = 0;
            for (int i = 0; i < NSITES; i++) {
                uint64_t v = pass ? sites[i].hold : sites[i].spin;
                if (!used[i] && sites[i].count && v > bv) {
                    bv = v;
                    best = i;
                }
            }
            if (best < 0)
                break;
            used[best] = true;
            char ctx[48];
            ctx_text(sites[best].ctx, ctx, sizeof ctx);
            w += ksnprintf(buf + w, n - w, "  %-22s %10lu us %10lu\n", ctx, (unsigned long)(bv / mhz),
                           (unsigned long)sites[best].count);
        }
    }
    return w;
}

/* ---- TLB shootdown & Cross-CPU Function Call (WP-246 / WP-310) ---- */
#define DEFER_MAX 1024
static uint64_t tlb_pending;                 /* CPUs that may hold stale translations (BKL protected) */
static uint64_t tlb_pending_va;              /* 0 = none, (va|1) = single-page invlpg, TLB_FLUSH_ALL = CR3 reload */
static uint64_t deferred[DEFER_MAX];
static int ndeferred;

void mm_cpu_enter(struct mm *mm)
{
    if (mm)
        __atomic_fetch_or(&mm->cpu_mask, 1ULL << this_cpu()->id, __ATOMIC_ACQ_REL);
}

void mm_cpu_leave(struct mm *mm)
{
    if (mm)
        __atomic_fetch_and(&mm->cpu_mask, ~(1ULL << this_cpu()->id), __ATOMIC_ACQ_REL);
}

static uint64_t tlb_other_cpus_for(uint64_t pml4)
{
    if (ncpus_online < 2)
        return 0;
    pml4 &= PTE_ADDR;
    int me = this_cpu()->id;
    uint64_t mask = 0;
    for (int i = 0; i < ncpu_slots; i++) {
        if (i == me || !cpus[i].online)
            continue;
        struct task *t = cpus[i].cur;
        if (t && t->mm && t->mm->pml4 == pml4)
            mask |= 1ULL << i;
    }
    return mask;
}

void tlb_note(uint64_t pml4)
{
    uint64_t mask = tlb_other_cpus_for(pml4);
    if (!mask)
        return;
    tlb_pending_va = TLB_FLUSH_ALL;
    tlb_pending |= mask;
}

void tlb_note_page(uint64_t pml4, uint64_t va)
{
    uint64_t mask = tlb_other_cpus_for(pml4);
    if (!mask)
        return;
    uint64_t page_tag = (va & ~0xFFFULL) | 1ULL;
    if (tlb_pending == 0)
        tlb_pending_va = page_tag;
    else if (tlb_pending_va != page_tag)
        tlb_pending_va = TLB_FLUSH_ALL;
    tlb_pending |= mask;
}

void tlb_flush_if_pending(void)
{
    struct cpu *c = this_cpu();
    if (c->flush_pending) {
        uint64_t fva = __atomic_load_n(&c->flush_va, __ATOMIC_ACQUIRE);
        if (fva != TLB_FLUSH_ALL && (fva & 1ULL)) {
            invlpg(fva & ~0xFFFULL);
            __atomic_fetch_add(&st_shoot_invlpg, 1, __ATOMIC_RELAXED);
        } else {
            write_cr3(read_cr3());
        }
        __atomic_store_n(&c->flush_pending, 0, __ATOMIC_RELEASE);
    }
}

void tlb_ipi_handler(void)
{
    tlb_flush_if_pending();
}

void callfunc_service_if_pending(void)
{
    struct cpu *c = this_cpu();
    if (__atomic_load_n(&c->cf_pending, __ATOMIC_ACQUIRE)) {
        void (*fn)(void *) = c->cf_fn;
        void *arg = c->cf_arg;
        if (fn)
            fn(arg);
        __atomic_store_n(&c->cf_pending, 0, __ATOMIC_RELEASE);
    }
}

void callfunc_ipi_handler(void)
{
    this_cpu()->callfunc_ipis++;
    callfunc_service_if_pending();
}

void smp_call_on_cpu(int cpu, void (*fn)(void *), void *arg, bool wait)
{
    if (cpu < 0 || cpu >= ncpu_slots || !cpus[cpu].online)
        return;
    if (cpu == this_cpu()->id) {
        if (fn)
            fn(arg);
        return;
    }
    if (!bkl_held())
        return;                                  /* one caller at a time: the per-CPU cf slot and the ICR are BKL protected */
    uint64_t t0 = rdtsc(), limit = watchdog_cycles();
    uint32_t spins = 0;
    while (__atomic_load_n(&cpus[cpu].cf_pending, __ATOMIC_ACQUIRE)) {
        cpu_relax();
        tlb_flush_if_pending();
        callfunc_service_if_pending();
        if (limit && (++spins & 0x3FF) == 0 && rdtsc() - t0 > limit && !in_panic)
            break;
    }
    cpus[cpu].cf_fn = fn;
    cpus[cpu].cf_arg = arg;
    __atomic_store_n(&cpus[cpu].cf_pending, 1, __ATOMIC_SEQ_CST);
    smp_ipi(cpu, CALLFUNC_VECTOR);
    __atomic_fetch_add(&st_callfunc_ipis, 1, __ATOMIC_RELAXED);
    if (wait) {
        t0 = rdtsc();
        spins = 0;
        while (__atomic_load_n(&cpus[cpu].cf_pending, __ATOMIC_ACQUIRE)) {
            cpu_relax();
            tlb_flush_if_pending();
            callfunc_service_if_pending();
            if (limit && (++spins & 0x3FF) == 0 && rdtsc() - t0 > limit && !in_panic)
                break;
        }
    }
}

void smp_call_all_others(void (*fn)(void *), void *arg, bool wait)
{
    int me = this_cpu()->id;
    for (int i = 0; i < ncpu_slots; i++) {
        if (i != me && cpus[i].online)
            smp_call_on_cpu(i, fn, arg, wait);
    }
}

bool tlb_defer_free(uint64_t phys)
{
    if (!bkl_held() || !tlb_pending)
        return false;
    if (ndeferred == DEFER_MAX) {
        tlb_sync();
        return false;
    }
    deferred[ndeferred++] = phys;
    st_deferred_frames++;
    return true;
}

extern void pmm_free_now(uint64_t phys);

void tlb_sync(void)
{
    uint64_t mask = tlb_pending;
    if (mask) {
        uint64_t t0 = rdtsc();
        uint64_t fva = tlb_pending_va ? tlb_pending_va : TLB_FLUSH_ALL;
        tlb_pending = 0;
        tlb_pending_va = 0;
        for (int i = 0; i < ncpu_slots; i++)
            if (mask & (1ULL << i)) {
                __atomic_store_n(&cpus[i].flush_va, fva, __ATOMIC_RELEASE);
                __atomic_store_n(&cpus[i].flush_pending, 1, __ATOMIC_SEQ_CST);
            }
        for (int i = 0; i < ncpu_slots; i++)
            if (mask & (1ULL << i)) {
                smp_ipi(i, TLBFLUSH_VECTOR);
                st_shoot_ipis++;
            }
        uint64_t limit = watchdog_cycles();
        for (int i = 0; i < ncpu_slots; i++) {
            if (!(mask & (1ULL << i)))
                continue;
            uint32_t spins = 0;
            while (__atomic_load_n(&cpus[i].flush_pending, __ATOMIC_ACQUIRE)) {
                cpu_relax();
                tlb_flush_if_pending();
                callfunc_service_if_pending();
                if (limit && (++spins & 0x3FF) == 0 && rdtsc() - t0 > limit && !in_panic) {
                    char buf[96];
                    ksnprintf(buf, sizeof buf, "\nTLB SHOOTDOWN: CPU %d did not acknowledge\n", i);
                    raw_print(buf);
                    panic("TLB shootdown: CPU %d never acknowledged the flush", i);
                }
            }
        }
        st_shootdowns++;
        st_shoot_cycles += rdtsc() - t0;
    }
    for (int i = 0; i < ndeferred; i++)
        pmm_free_now(deferred[i]);
    ndeferred = 0;
}

/* ---- reschedule kick ---- */
volatile uint32_t sched_gen;

/* WP-247: a task became READY. Wake at most ONE idle CPU: the task's last CPU if that one is idle (warm caches),
 * else the first idle one; none at all when the waking CPU is about to run the scheduler anyway (it is going to
 * sleep or idle, or already has a reschedule pending: simple wake-affine). Returns true when the waker needs no
 * reschedule of its own for this wakeup. When nobody was told, sched_gen is bumped so that an idle CPU that
 * wakes on its own tick notices the task without taking the BKL for nothing. */
bool sched_kick(struct task *t)
{
    struct cpu *c = this_cpu();
    if (ncpus_online < 2) {
        __atomic_fetch_add(&sched_gen, 1, __ATOMIC_RELEASE);
        return false;
    }
    if (c->need_resched || !c->cur || c->cur->pid == 0 || c->cur->state != TASK_RUNNING) {
        __atomic_fetch_add(&sched_gen, 1, __ATOMIC_RELEASE);     /* the waker schedules; others may steal what it leaves */
        return true;
    }
    int me = c->id, target = -1;
    int lc = t ? t->last_cpu : -1;
    if (lc >= 0 && lc != me && lc < ncpu_slots && cpus[lc].online && cpus[lc].idle_flag) {
        target = lc;
    } else {
        for (int i = 0; i < ncpu_slots; i++)
            if (i != me && cpus[i].online && cpus[i].idle_flag) {
                target = i;
                break;
            }
    }
    if (target < 0) {
        __atomic_fetch_add(&sched_gen, 1, __ATOMIC_RELEASE);
        return false;                            /* every CPU is busy: the waker flags a reschedule itself */
    }
    if (t && t->last_cpu < 0)
        t->last_cpu = target;                    /* WP-303: bind new task to the kicked idle CPU so waker does not steal it */
    cpus[target].idle_flag = 0;                  /* the next wakeup goes to another idle CPU */
    __atomic_store_n(&cpus[target].kicked, 1, __ATOMIC_RELEASE);
    st_kicks++;
    smp_ipi(target, RESCHED_VECTOR);
    return true;
}
