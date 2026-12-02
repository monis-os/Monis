/* WP-247: the vDSO, the vvar page and the lock-free time syscalls.
 *
 * Every Linux process gets two pages at VDSO_BASE: the vDSO ELF image (R+X, from build/vdso.so) and the vvar page
 * (R). Both are backed by one global shared memory object, so a fork/exec costs two VMAs and no copying. The BSP
 * timer tick (pit_tick_early, before the Big Kernel Lock wait) is the only writer of the vvar fields; readers use
 * a seqlock. The same data feeds the fast path of clock_gettime/gettimeofday/time/getcpu in isr_dispatch, which
 * runs before the BKL is taken, so a program that still enters the kernel for the clock does not queue behind it.
 *
 * The TSC is used for sub-tick interpolation only when CPUID reports an invariant TSC and the AP bring-up measured
 * a cross-CPU skew below 2 us. Otherwise the clocks come from the 1 kHz tick counter (millisecond resolution, the
 * behaviour the syscalls always had) and still need no syscall. The interpolation is slewed against the tick count
 * at every tick (rate change at most 2 %), so it never steps backwards and never drifts from the sleep timers. */
#include "sched.h"
#include "mm.h"
#include "fs.h"
#include "futex.h"
#include "lib.h"
#include "hw.h"
#include "drivers.h"
#include "arch.h"
#include "smp.h"
#include "vvar.h"
#include "multiboot2.h"

extern const uint8_t vdso_image_start[], vdso_image_end[];
extern int64_t rtc_wall_offset_ms(void);

#define VDSO_BASE 0x7FFFFFFF8000ULL

static struct shm vdso_shm;
static uint64_t vdso_frames[2];
static struct vvar *vv;
static uint64_t mult_nominal;
bool vdso_ready;
static bool tsc_invariant;
uint64_t vdso_fast_calls;

static void vv_begin(void)
{
    __atomic_store_n(&vv->seq, vv->seq + 1, __ATOMIC_RELEASE);
    __atomic_thread_fence(__ATOMIC_SEQ_CST);
}

static void vv_end(void)
{
    __atomic_thread_fence(__ATOMIC_SEQ_CST);
    __atomic_store_n(&vv->seq, vv->seq + 1, __ATOMIC_RELEASE);
}

/* The BSP timer interrupt, lock free: `now` is the tick count (ms since boot). */
void vdso_tick(uint64_t now)
{
    if (!vdso_ready)
        return;
    uint64_t target = now * 1000000ULL;
    uint64_t tsc = rdtsc();
    vv_begin();
    vv->ns_base = target;               /* the clock is the tick count; the TSC only fills in the part of a tick */
    vv->tsc_base = tsc;
    vv->coarse_mono_ns = target;
    vv_end();
}

/* The wall clock was set (SNTP, settimeofday): a single aligned store, no seqlock round needed. */
void vdso_wall_changed(void)
{
    if (vdso_ready)
        __atomic_store_n(&vv->wall_off_ns, rtc_wall_offset_ms() * 1000000LL, __ATOMIC_RELEASE);
}

void vdso_init(void)
{
    uint32_t a, b, c, d;
    cpuid(0x80000000, 0, &a, &b, &c, &d);
    uint32_t maxext = a;
    tsc_invariant = false;
    if (maxext >= 0x80000007) {
        cpuid(0x80000007, 0, &a, &b, &c, &d);
        tsc_invariant = (d & (1u << 8)) != 0;
    }
    if (cmdline_has("forcetsc"))
        tsc_invariant = true;               /* test option: TCG never reports an invariant TSC */
    bool rdtscp = false;
    if (maxext >= 0x80000001) {
        cpuid(0x80000001, 0, &a, &b, &c, &d);
        rdtscp = (d & (1u << 27)) != 0;
    }
    uint64_t f0 = pmm_alloc_zero(), f1 = pmm_alloc_zero();
    if (!f0 || !f1 || !cpu.tsc_mhz) {
        boot_warn("vDSO: out of memory or no TSC calibration, disabled");
        return;
    }
    size_t n = (size_t)(vdso_image_end - vdso_image_start);
    memcpy(P2V(f0), vdso_image_start, n > PAGE_SIZE ? PAGE_SIZE : n);
    vv = (struct vvar *)P2V(f1);
    vdso_frames[0] = f0;
    vdso_frames[1] = f1;
    vdso_shm.refs = 1;
    vdso_shm.size = 2 * PAGE_SIZE;
    vdso_shm.ncap = 2;
    vdso_shm.frames = vdso_frames;

    bool skew_ok = smp_tsc_skew_ok();
    mult_nominal = ((uint64_t)1000 << VVAR_SHIFT) / cpu.tsc_mhz;
    vv->mult = (uint32_t)mult_nominal;
    vv->ncpu = (uint32_t)ncpus_online;
    uint64_t now = timer_ticks();
    vv->ns_base = now * 1000000ULL;
    vv->tsc_base = rdtsc();
    vv->coarse_mono_ns = now * 1000000ULL;
    vv->wall_off_ns = rtc_wall_offset_ms() * 1000000LL;
    vv->flags = ((tsc_invariant && skew_ok && !cmdline_has("notscclock")) ? VVAR_F_TSC : 0) | (rdtscp ? VVAR_F_RDTSCP : 0);
    __atomic_thread_fence(__ATOMIC_SEQ_CST);
    vdso_ready = true;
    boot_ok("vDSO: clocks %s (invariant TSC %s, cross-CPU skew %s), getcpu via %s",
            (vv->flags & VVAR_F_TSC) ? "interpolate with the TSC" : "from the tick counter",
            tsc_invariant ? "yes" : "no", skew_ok ? "ok" : "too large or unknown", rdtscp ? "rdtscp" : "syscall");
}

bool vdso_rdtscp(void)
{
    return vdso_ready && (vv->flags & VVAR_F_RDTSCP);
}

bool vdso_tsc_clock(void)
{
    return vdso_ready && (vv->flags & VVAR_F_TSC);
}

/* Maps the vDSO and vvar pages into a new image (exec). The address is above the stack, so nothing else uses it. */
int vdso_map(struct task *scratch)
{
    if (!vdso_ready)
        return 0;
    struct vma *a = vma_insert(scratch, VDSO_BASE, VDSO_BASE + PAGE_SIZE, VMA_PROT_READ | VMA_PROT_EXEC, VMA_SHARED, NULL, 0);
    if (!a)
        return -ENOMEM;
    a->shm = &vdso_shm;
    shm_ref(&vdso_shm);
    struct vma *b = vma_insert(scratch, VDSO_BASE + PAGE_SIZE, VDSO_BASE + 2 * PAGE_SIZE, VMA_PROT_READ, VMA_SHARED, NULL, PAGE_SIZE);
    if (!b)
        return -ENOMEM;
    b->shm = &vdso_shm;
    shm_ref(&vdso_shm);
    return 0;
}

uint64_t vdso_base(void)
{
    return vdso_ready ? VDSO_BASE : 0;
}

/* Is [va, va+len) of the current address space present, user and writable right now? (lock-free page table walk;
 * page-table pages are only freed when the whole space dies, so the walk is safe without the BKL) */
static bool user_w_ok(uint64_t va, uint64_t len)
{
    if (va >= USER_TOP || len > USER_TOP - va)
        return false;
    struct task *t = current;
    if (!t->mm)
        return false;
    for (uint64_t p = ALIGN_DOWN(va, PAGE_SIZE); p < va + len; p += PAGE_SIZE) {
        uint64_t e = vmm_query(t->mm->pml4, p);
        if (!(e & PTE_P) || !(e & PTE_W) || !(e & PTE_U))
            return false;
    }
    return true;
}

/* Linux and native LumOS fast syscalls without the Big Kernel Lock (WP-247, WP-303).
 * Returns true when the call was completed (r->rax set). */
bool vdso_fast_syscall(struct regs *r)
{
    struct cpu *c = this_cpu();
    struct task *t = current;
    if (!t || c->need_resched || t->killed || t->sig_pending || (t->sighand && t->sighand->pending))
        return false;                   /* let the normal path run the scheduler and signal delivery */

    uint64_t nr = r->rax;
    if (t->personality == PERS_MONIS) {
        ssize_t pret = 0;
        if (nr == SYS_GETPID) {
            r->rax = (uint64_t)t->pid;
        } else if (nr == SYS_GETPPID) {
            r->rax = (uint64_t)t->ppid;
        } else if (nr == SYS_UPTIME) {
            r->rax = timer_ticks();
        } else if ((nr == SYS_READ || nr == SYS_WRITE) &&
                   pipe_rw_fast(t, (int)r->rdi, r->rsi, (size_t)r->rdx, nr == SYS_WRITE, &pret)) {
            r->rax = (uint64_t)pret;
        } else {
            return false;
        }
        __atomic_fetch_add(&vdso_fast_calls, 1, __ATOMIC_RELAXED);
        return true;
    }
    if (t->personality != PERS_LINUX)
        return false;                   /* WP-310: PERS_WINDOWS numbers belong to wcl_syscall(), never the Linux table */

    switch (nr) {
    case 0:                             /* read(fd, buf, n) on buffered pipe */
    case 1: {                           /* write(fd, buf, n) on buffered pipe */
        ssize_t pret = 0;
        if (!pipe_rw_fast(t, (int)r->rdi, r->rsi, (size_t)r->rdx, nr == 1, &pret))
            return false;
        r->rax = (uint64_t)pret;
        break;
    }
    case 12: {                          /* brk(0): query current program break */
        if (r->rdi != 0 || !t->mm)
            return false;
        uint64_t fl = mm_lock(t->mm);
        uint64_t b = t->mm->brk;
        mm_unlock(t->mm, fl);
        if (!b)
            return false;
        r->rax = b;
        break;
    }
    case 24:                            /* sched_yield(): lock-free no-op when local CPU has no queued task */
        if (__atomic_load_n(&c->rq.count, __ATOMIC_RELAXED) > 0)
            return false;
        r->rax = 0;
        break;
    case 39:                            /* getpid() */
        r->rax = (uint64_t)t->tgid;
        break;
    case 186:                           /* gettid() */
        r->rax = (uint64_t)t->pid;
        break;
    case 110:                           /* getppid() */
        r->rax = (uint64_t)t->ppid;
        break;
    case 102:                           /* getuid() */
    case 104:                           /* getgid() */
    case 107:                           /* geteuid() */
    case 108:                           /* getegid() */
        r->rax = 0;
        break;
    case 202: {                         /* futex() uncontended fast path */
        int64_t fret = 0;
        if (!futex_fast_try(r->rdi, (int)r->rsi, (uint32_t)r->rdx, &fret))
            return false;
        r->rax = (uint64_t)fret;
        break;
    }
    case 228: {                         /* clock_gettime(clk, ts) */
        long long s, n;
        if (!vdso_ready || !user_w_ok(r->rsi, 16) || vvar_clock(vv, (int)r->rdi, &s, &n) < 0)
            return false;
        ((long long *)r->rsi)[0] = s;
        ((long long *)r->rsi)[1] = n;
        r->rax = 0;
        break;
    }
    case 96: {                          /* gettimeofday(tv, tz) */
        long long s, n;
        if (!vdso_ready || (r->rdi && !user_w_ok(r->rdi, 16)) || (r->rsi && !user_w_ok(r->rsi, 8)))
            return false;
        if (r->rdi) {
            vvar_clock(vv, 0, &s, &n);
            ((long long *)r->rdi)[0] = s;
            ((long long *)r->rdi)[1] = n / 1000;
        }
        if (r->rsi)
            *(uint64_t *)r->rsi = 0;
        r->rax = 0;
        break;
    }
    case 201: {                         /* time(t) */
        long long s, n;
        if (!vdso_ready || (r->rdi && !user_w_ok(r->rdi, 8)))
            return false;
        vvar_clock(vv, 5, &s, &n);
        if (r->rdi)
            *(long long *)r->rdi = s;
        r->rax = (uint64_t)s;
        break;
    }
    case 309: {                         /* getcpu(cpu, node, cache) */
        if ((r->rdi && !user_w_ok(r->rdi, 4)) || (r->rsi && !user_w_ok(r->rsi, 4)))
            return false;
        if (r->rdi)
            *(uint32_t *)r->rdi = (uint32_t)c->id;
        if (r->rsi)
            *(uint32_t *)r->rsi = 0;
        r->rax = 0;
        break;
    }
    default:
        return false;
    }
    __atomic_fetch_add(&vdso_fast_calls, 1, __ATOMIC_RELAXED);
    return true;
}
