/* WP-244: user GS/FS base test. The kernel now keeps the user's GS base in MSR KERNEL_GS_BASE
 * (swapgs on every kernel entry/exit), so this checks arch_prctl SET/GET_GS and SET_FS, direct
 * %gs:/%fs: loads, survival across syscalls, timer interrupts and context switches, and that two
 * processes with different GS bases do not see each other's. Static, no libc:
 *   gcc -static -nostdlib -O2 -o gstest gstest.c */
static long sc(long n, long a, long b, long c)
{
    long r;
    __asm__ volatile("syscall" : "=a"(r) : "a"(n), "D"(a), "S"(b), "d"(c) : "rcx", "r11", "memory");
    return r;
}

#define SYS_write 1
#define SYS_sched_yield 24
#define SYS_nanosleep 35
#define SYS_fork 57
#define SYS_exit 60
#define SYS_wait4 61
#define SYS_arch_prctl 158
#define SYS_exit_group 231

static unsigned long areaA[64], areaB[64], tlsA[64];

static void say(const char *s)
{
    long n = 0;
    while (s[n])
        n++;
    sc(SYS_write, 1, (long)s, n);
}

static int check_gs(unsigned long *area, unsigned long mark)
{
    unsigned long v0, v1, got = 0;
    __asm__ volatile("movq %%gs:0, %0" : "=r"(v0));
    __asm__ volatile("movq %%gs:8, %0" : "=r"(v1));
    if (v0 != mark || v1 != ~mark)
        return 1;
    if (sc(SYS_arch_prctl, 0x1004, (long)&got, 0) != 0 || got != (unsigned long)area)
        return 2;
    return 0;
}

static int check_fs(void)
{
    unsigned long v;
    __asm__ volatile("movq %%fs:16, %0" : "=r"(v));
    return v == 0xF5F5F5F5F5F5F5F5UL ? 0 : 3;
}

static int worker(unsigned long *area, unsigned long mark, int rounds)
{
    area[0] = mark;
    area[1] = ~mark;
    if (sc(SYS_arch_prctl, 0x1001, (long)area, 0) != 0)
        return 10;
    for (int i = 0; i < rounds; i++) {
        int r = check_gs(area, mark);
        if (r)
            return 20 + r;
        if (check_fs())
            return 30;
        if (i & 1) {
            long ts[2] = { 0, 2000000 };            /* 2 ms: forces timer interrupts and switches */
            sc(SYS_nanosleep, (long)ts, 0, 0);
        } else {
            sc(SYS_sched_yield, 0, 0, 0);
        }
    }
    return 0;
}

__attribute__((force_align_arg_pointer)) void _start(void)
{
    tlsA[2] = 0xF5F5F5F5F5F5F5F5UL;
    if (sc(SYS_arch_prctl, 0x1002, (long)tlsA, 0) != 0) {       /* ARCH_SET_FS */
        say("gstest: FAIL arch_prctl(SET_FS)\n");
        sc(SYS_exit_group, 1, 0, 0);
    }
    long pid = sc(SYS_fork, 0, 0, 0);
    if (pid == 0) {
        int r = worker(areaB, 0xB0B0B0B0B0B0B0B0UL, 60);
        sc(SYS_exit_group, r, 0, 0);
    }
    int r = worker(areaA, 0xA0A0A0A0A0A0A0A0UL, 60);
    int st = 0;
    sc(SYS_wait4, pid, (long)&st, 0);
    if (r || ((st >> 8) & 0xFF)) {
        say("gstest: FAIL\n");
        sc(SYS_exit_group, r ? r : (st >> 8) & 0xFF, 0, 0);
    }
    say("gstest: OK\n");
    sc(SYS_exit_group, 0, 0, 0);
}
