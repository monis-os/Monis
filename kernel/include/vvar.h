/* WP-247: the vvar page shared between the kernel and the vDSO (and the lock-free syscall fast path).
 * Self-contained on purpose: the vDSO is built as a standalone user shared object. One writer (the BSP
 * timer tick) updates it under a seqlock; every CPU and every process reads it without any lock. */
#pragma once

#define VVAR_F_TSC     1u      /* TSC interpolation is allowed (invariant TSC, cross-CPU skew < 2 us)   */
#define VVAR_F_RDTSCP  2u      /* IA32_TSC_AUX holds the CPU number, RDTSCP gives getcpu() for free     */
#define VVAR_SHIFT     24      /* ns = (tsc delta * mult) >> VVAR_SHIFT                                 */

struct vvar {
    volatile unsigned int seq;          /* odd while the writer is busy */
    unsigned int flags;
    unsigned long long tsc_base;        /* TSC at the last tick */
    unsigned long long ns_base;         /* CLOCK_MONOTONIC (ns) at tsc_base: the tick count * 1e6 */
    unsigned int mult;                  /* ns per TSC cycle << VVAR_SHIFT (nominal, from the TSC calibration) */
    unsigned int ncpu;
    long long wall_off_ns;              /* CLOCK_REALTIME = monotonic + wall_off_ns (changes with SNTP/settime) */
    unsigned long long coarse_mono_ns;  /* ms resolution, from the tick counter */
    unsigned long long pad[2];
};

static inline unsigned long long vvar_rdtsc(void)
{
    unsigned int lo, hi;
    __asm__ volatile("lfence\n\trdtsc" : "=a"(lo), "=d"(hi) :: "memory");
    return ((unsigned long long)hi << 32) | lo;
}

/* Clocks served without a syscall: 0 REALTIME, 1 MONOTONIC, 4 MONOTONIC_RAW, 5 REALTIME_COARSE,
 * 6 MONOTONIC_COARSE, 7 BOOTTIME. Returns 0 and fills sec/nsec, or -1 when the clock is not one of those. */
static inline int vvar_clock(const struct vvar *v, int clk, long long *sec, long long *nsec)
{
    int realtime;
    int coarse;
    switch (clk) {
    case 0: realtime = 1; coarse = 0; break;
    case 1: case 4: case 7: realtime = 0; coarse = 0; break;
    case 5: realtime = 1; coarse = 1; break;
    case 6: realtime = 0; coarse = 1; break;
    default: return -1;
    }
    unsigned long long ns;
    long long off;
    for (;;) {
        unsigned int s = v->seq;
        if (s & 1) {
            __asm__ volatile("pause" ::: "memory");
            continue;
        }
        __asm__ volatile("" ::: "memory");
        unsigned int fl = v->flags;
        if ((fl & VVAR_F_TSC) && !coarse) {
            unsigned long long tb = v->tsc_base, nb = v->ns_base;
            unsigned int m = v->mult;
            unsigned long long t = vvar_rdtsc();
            long long d = (long long)(t - tb);
            if (d < 0)
                d = 0;                  /* a CPU a hair behind the BSP: never step back */
            unsigned long long frac = (unsigned long long)(((unsigned __int128)(unsigned long long)d * m) >> VVAR_SHIFT);
            if (frac > 999999ULL)
                frac = 999999ULL;       /* sub-tick interpolation only: never beyond the next tick, so the kernel timers agree */
            ns = nb + frac;
        } else {
            ns = v->coarse_mono_ns;
        }
        off = v->wall_off_ns;
        __asm__ volatile("" ::: "memory");
        if (v->seq == s)
            break;
    }
    if (realtime)
        ns = (unsigned long long)((long long)ns + off);
    *sec = (long long)(ns / 1000000000ULL);
    *nsec = (long long)(ns % 1000000000ULL);
    return 0;
}
