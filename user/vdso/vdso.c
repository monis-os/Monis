/* WP-247: the Monis vDSO. Built as a tiny shared object, embedded in the kernel and mapped (together with the
 * vvar page right behind it) into every Linux process; glibc finds it through AT_SYSINFO_EHDR and calls the
 * __vdso_* symbols instead of entering the kernel for the clock. */
#include "vvar.h"

struct vts { long long sec, nsec; };
struct vtv { long long sec, usec; };

struct vvar vvar_page __attribute__((section(".vvar"), aligned(4096), visibility("hidden")));

static inline long sys2(long nr, long a, long b)
{
    long r;
    __asm__ volatile("syscall" : "=a"(r) : "0"(nr), "D"(a), "S"(b) : "rcx", "r11", "memory");
    return r;
}

int __vdso_clock_gettime(int clk, struct vts *ts)
{
    long long s, n;
    if (vvar_clock(&vvar_page, clk, &s, &n) < 0)
        return (int)sys2(228, clk, (long)ts);
    ts->sec = s;
    ts->nsec = n;
    return 0;
}

int __vdso_gettimeofday(struct vtv *tv, void *tz)
{
    long long s, n;
    if (tv) {
        vvar_clock(&vvar_page, 0, &s, &n);
        tv->sec = s;
        tv->usec = n / 1000;
    }
    if (tz) {
        int *z = (int *)tz;
        z[0] = 0;
        z[1] = 0;
    }
    return 0;
}

long __vdso_time(long *t)
{
    long long s, n;
    vvar_clock(&vvar_page, 5, &s, &n);
    if (t)
        *t = (long)s;
    return (long)s;
}

long __vdso_getcpu(unsigned *cpu, unsigned *node, void *unused)
{
    if (vvar_page.flags & VVAR_F_RDTSCP) {
        unsigned lo, hi, aux;
        __asm__ volatile("rdtscp" : "=a"(lo), "=d"(hi), "=c"(aux));
        if (cpu)
            *cpu = aux;
        if (node)
            *node = 0;
        return 0;
    }
    long r;
    __asm__ volatile("syscall" : "=a"(r) : "0"(309L), "D"(cpu), "S"(node), "d"(unused) : "rcx", "r11", "memory");
    return r;
}
