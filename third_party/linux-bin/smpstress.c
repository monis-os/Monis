/* WP-246: SMP stage 2 stress test (static glibc):  gcc -static -O2 -pthread -o smpstress smpstress.c
 *
 * One process, six sub-tests, each checks its own result and prints one "SMPSTRESS <name>: ..." line:
 *   cpu    N CPU-bound processes in parallel vs one (reports the speedup)
 *   futex  8 threads x 100k increments of a shared counter under a pthread mutex, plus a condvar ping-pong
 *   pipe   pipe ping-pong between two processes (they land on different CPUs)
 *   mmap   8 threads mmap/mprotect/munmap storm with page touches and checksums, plus a TLB-revocation check:
 *          one thread touches a page, another revokes it (mprotect/munmap); the first must then fault
 *   fork   fork/exec/wait storm from several processes
 *   tls    per-thread FS (glibc TLS) and GS (arch_prctl) bases survive migration between CPUs
 * argv[1] = soak (WP-252): loops the sub-tests forever with random order and sizes, one "SOAK ..." progress line each.
 * Exit status 0 and a final "SMPSTRESS: ALL OK" line when everything passed.  argv[1], if given, selects one test. */
#define _GNU_SOURCE
#include <errno.h>
#include <pthread.h>
#include <sched.h>
#include <setjmp.h>
#include <signal.h>
#include <stdatomic.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <sys/syscall.h>
#include <sys/wait.h>
#include <time.h>
#include <sys/types.h>
#include <unistd.h>

static double now(void)
{
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (double)ts.tv_sec + (double)ts.tv_nsec / 1e9;
}

static atomic_ulong *cpus_seen;             /* shared mask of CPUs sched_getcpu() reported, all tests and children */
static void note_cpu(void)
{
    int c = sched_getcpu();
    if (c >= 0 && c < 64)
        atomic_fetch_or(cpus_seen, 1UL << c);
}

static int ncpu(void)
{
    long n = sysconf(_SC_NPROCESSORS_ONLN);
    return n < 1 ? 1 : (int)n;
}

static int failures;
static void fail(const char *name, const char *msg)
{
    printf("SMPSTRESS %s: FAIL %s\n", name, msg);
    fflush(stdout);
    failures++;
}

/* ---- (a) CPU-bound processes ---- */
static unsigned long burn(unsigned long iters)
{
    unsigned long x = 88172645463325252UL;
    for (unsigned long i = 0; i < iters; i++) {
        x ^= x << 13;
        x ^= x >> 7;
        x ^= x << 17;
    }
    return x;
}

static int sc = 100;                        /* WP-252: size scale in percent, the soak mode randomises it */
#define BURN_ITERS (100000000UL * (unsigned long)sc / 100)

static double run_burners(int n, unsigned long expect, int *bad)
{
    double t0 = now();
    pid_t pids[16];
    for (int i = 0; i < n; i++) {
        pid_t p = fork();
        if (p == 0) {
            unsigned long x = burn(BURN_ITERS);
            note_cpu();
            _exit(x == expect ? 0 : 3);
        }
        pids[i] = p;
    }
    for (int i = 0; i < n; i++) {
        int st = 0;
        waitpid(pids[i], &st, 0);
        if (!WIFEXITED(st) || WEXITSTATUS(st) != 0)
            (*bad)++;
    }
    return now() - t0;
}

static void test_cpu(void)
{
    int n = ncpu();
    if (n > 8)
        n = 8;
    unsigned long expect = burn(BURN_ITERS);
    int bad = 0;
    double t1 = run_burners(1, expect, &bad);
    double tn = run_burners(n, expect, &bad);
    double speedup = tn > 0 ? (double)n * t1 / tn : 0;
    printf("SMPSTRESS cpu: %d procs, 1 proc %.2f s, %d procs %.2f s, speedup %.2fx\n", n, t1, n, tn, speedup);
    if (bad)
        fail("cpu", "a worker computed a wrong result");
    else if (n >= 2 && speedup < 1.2)
        fail("cpu", "no parallel speedup");
}

/* ---- (b) futex / mutex contention ---- */
#define MT 8
#define MITER (100000 * sc / 100)
static pthread_mutex_t mtx = PTHREAD_MUTEX_INITIALIZER;
static unsigned long shared_counter;

static void *mutex_worker(void *arg)
{
    for (int i = 0; i < MITER; i++) {
        pthread_mutex_lock(&mtx);
        shared_counter++;
        pthread_mutex_unlock(&mtx);
        if ((i & 0x3FFF) == 0)
            note_cpu();
    }
    return NULL;
}

static pthread_cond_t cv = PTHREAD_COND_INITIALIZER;
static int turn;
#define PINGS (3000 * sc / 100)
static void *pp_worker(void *arg)
{
    int me = (int)(long)arg;
    pthread_mutex_lock(&mtx);
    for (int i = 0; i < PINGS; i++) {
        while (turn != me)
            pthread_cond_wait(&cv, &mtx);
        turn = 1 - me;
        pthread_cond_broadcast(&cv);
    }
    pthread_mutex_unlock(&mtx);
    return NULL;
}

static void test_futex(void)
{
    double t0 = now();
    pthread_t th[MT];
    shared_counter = 0;
    for (int i = 0; i < MT; i++)
        pthread_create(&th[i], NULL, mutex_worker, NULL);
    for (int i = 0; i < MT; i++)
        pthread_join(th[i], NULL);
    if (shared_counter != (unsigned long)MT * MITER) {
        char m[96];
        snprintf(m, sizeof m, "counter %lu, expected %lu", shared_counter, (unsigned long)MT * MITER);
        fail("futex", m);
        return;
    }
    turn = 0;
    pthread_t a, b;
    pthread_create(&a, NULL, pp_worker, (void *)0L);
    pthread_create(&b, NULL, pp_worker, (void *)1L);
    pthread_join(a, NULL);
    pthread_join(b, NULL);
    printf("SMPSTRESS futex: %d threads x %d increments ok, %d condvar round trips ok, %.2f s\n", MT, MITER, PINGS,
           now() - t0);
}

/* ---- (c) pipe ping-pong ---- */
#define PIPE_ROUNDS (3000 * sc / 100)
static void test_pipe(void)
{
    int ab[2], ba[2];
    if (pipe(ab) || pipe(ba)) {
        fail("pipe", "pipe() failed");
        return;
    }
    double t0 = now();
    pid_t p = fork();
    if (p == 0) {
        unsigned long v;
        for (int i = 0; i < PIPE_ROUNDS; i++) {
            if (read(ab[0], &v, sizeof v) != (ssize_t)sizeof v || v != (unsigned long)i)
                _exit(2);
            v = ~v;
            if (write(ba[1], &v, sizeof v) != (ssize_t)sizeof v)
                _exit(3);
        }
        _exit(0);
    }
    int bad = 0;
    for (int i = 0; i < PIPE_ROUNDS; i++) {
        unsigned long v = (unsigned long)i;
        if (write(ab[1], &v, sizeof v) != (ssize_t)sizeof v) {
            bad = 1;
            break;
        }
        if (read(ba[0], &v, sizeof v) != (ssize_t)sizeof v || v != ~(unsigned long)i) {
            bad = 2;
            break;
        }
        if ((i & 0x3FF) == 0)
            note_cpu();
    }
    int st = 0;
    waitpid(p, &st, 0);
    if (bad || !WIFEXITED(st) || WEXITSTATUS(st))
        fail("pipe", "ping-pong data mismatch");
    else
        printf("SMPSTRESS pipe: %d round trips ok, %.2f s\n", PIPE_ROUNDS, now() - t0);
    close(ab[0]); close(ab[1]); close(ba[0]); close(ba[1]);
}

/* ---- (d) mmap / mprotect / munmap storm + TLB revocation ---- */
#define PG 4096UL
#define STORM_THREADS 8
#define STORM_ITERS (40 * sc / 100)
static atomic_int storm_errors;
static unsigned char *shared_region;

static unsigned long fill(unsigned char *p, size_t pages, unsigned seed)
{
    unsigned long sum = 0;
    for (size_t k = 0; k < pages; k++)
        for (size_t j = 0; j < PG; j += 61) {
            unsigned char v = (unsigned char)(seed + k * 7 + j);
            p[k * PG + j] = v;
            sum += v;
        }
    return sum;
}

static unsigned long sumup(const unsigned char *p, size_t pages)
{
    unsigned long sum = 0;
    for (size_t k = 0; k < pages; k++)
        for (size_t j = 0; j < PG; j += 61)
            sum += p[k * PG + j];
    return sum;
}

static void *storm_worker(void *arg)
{
    int id = (int)(long)arg;
    for (int it = 0; it < STORM_ITERS; it++) {
        size_t pages = 4 + (size_t)((it + id) % 9);
        unsigned char *p = mmap(NULL, pages * PG, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
        if (p == MAP_FAILED) {
            atomic_fetch_add(&storm_errors, 1);
            continue;
        }
        unsigned long s = fill(p, pages, (unsigned)(id * 31 + it));
        if (mprotect(p, pages * PG, PROT_READ) != 0 || sumup(p, pages) != s)
            atomic_fetch_add(&storm_errors, 1);
        if (mprotect(p, pages * PG, PROT_READ | PROT_WRITE) != 0)
            atomic_fetch_add(&storm_errors, 1);
        s = fill(p, pages, (unsigned)(id + it * 3));
        if (sumup(p, pages) != s)
            atomic_fetch_add(&storm_errors, 1);
        /* punch a hole in the middle, then free the rest */
        if (pages > 4) {
            if (munmap(p + 2 * PG, PG) != 0)
                atomic_fetch_add(&storm_errors, 1);
            if (munmap(p, 2 * PG) != 0 || munmap(p + 3 * PG, (pages - 3) * PG) != 0)
                atomic_fetch_add(&storm_errors, 1);
        } else if (munmap(p, pages * PG) != 0) {
            atomic_fetch_add(&storm_errors, 1);
        }
        /* a shared region every thread writes its own stripe of, checked after yields */
        unsigned char *stripe = shared_region + (size_t)id * PG;
        unsigned char mark = (unsigned char)(id * 16 + (it & 15));
        memset(stripe, mark, PG);
        if ((it & 3) == 0)
            sched_yield();
        for (size_t j = 0; j < PG; j += 97)
            if (stripe[j] != mark)
                atomic_fetch_add(&storm_errors, 1);
        if ((it & 15) == 0)
            note_cpu();
    }
    return NULL;
}

/* TLB revocation: the toucher caches translations of a page, the revoker removes the access, and the
 * toucher then MUST fault. Run with the toucher and revoker on different CPUs (the scheduler decides). */
static __thread sigjmp_buf jb;
static void segv_handler(int sig)
{
    siglongjmp(jb, 1);
}

static volatile unsigned char *rv_page;
static atomic_int rv_state;
static int rv_rounds;
static atomic_int rv_stale;

static void spin_wait(int want)
{
    int spins = 0;
    while (atomic_load(&rv_state) != want) {
        if (++spins > 50)
            sched_yield();
    }
}

static void *toucher(void *arg)
{
    for (int r = 0; r < rv_rounds; r++) {
        spin_wait(1);
        for (int k = 0; k < 4; k++) {
            rv_page[k] = (unsigned char)(r + k);
            if (rv_page[k] != (unsigned char)(r + k))
                atomic_fetch_add(&rv_stale, 1000);
        }
        atomic_store(&rv_state, 2);
        spin_wait(3);
        int mode = r % 2;
        if (sigsetjmp(jb, 1) == 0) {
            if (mode == 0)
                rv_page[8] = 1;             /* page is read-only now: a write must fault */
            else
                (void)*rv_page;             /* unmapped or PROT_NONE: even a read must fault */
            atomic_fetch_add(&rv_stale, 1); /* no fault: a stale translation survived the revocation */
        }
        atomic_store(&rv_state, 0);
    }
    return NULL;
}

static void test_mmap(void)
{
    double t0 = now();
    struct sigaction sa;
    memset(&sa, 0, sizeof sa);
    sa.sa_handler = segv_handler;
    sa.sa_flags = SA_NODEFER;
    sigaction(SIGSEGV, &sa, NULL);

    shared_region = mmap(NULL, STORM_THREADS * PG, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
    pthread_t th[STORM_THREADS];
    for (int i = 0; i < STORM_THREADS; i++)
        pthread_create(&th[i], NULL, storm_worker, (void *)(long)i);
    for (int i = 0; i < STORM_THREADS; i++)
        pthread_join(th[i], NULL);
    int errs = atomic_load(&storm_errors);

    rv_rounds = 60;
    pthread_t tt;
    pthread_create(&tt, NULL, toucher, NULL);
    for (int r = 0; r < rv_rounds; r++) {
        volatile unsigned char *p = mmap(NULL, PG, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
        if (p == MAP_FAILED) {
            errs++;
            break;
        }
        p[0] = 1;
        rv_page = p;
        atomic_store(&rv_state, 1);
        spin_wait(2);
        int mode = r % 2;
        if (mode == 0)
            mprotect((void *)p, PG, PROT_READ);
        else
            munmap((void *)p, PG);
        atomic_store(&rv_state, 3);
        spin_wait(0);
        if (mode == 0)
            munmap((void *)p, PG);
        /* recycle: the next mmap likely reuses the frame; a stale translation would now scribble over it */
    }
    pthread_join(tt, NULL);
    errs += atomic_load(&rv_stale);
    if (errs) {
        char m[96];
        snprintf(m, sizeof m, "%d errors (stale TLB or corruption)", errs);
        fail("mmap", m);
    } else {
        printf("SMPSTRESS mmap: %d threads x %d iterations clean, %d revocations seen by another CPU, %.2f s\n",
               STORM_THREADS, STORM_ITERS, rv_rounds, now() - t0);
    }
}

/* ---- (e) fork / exec / wait storm ---- */
static void test_fork(void)
{
    double t0 = now();
    enum { W = 4 };
    const int N = 25 * sc / 100;
    pid_t workers[W];
    for (int w = 0; w < W; w++) {
        pid_t p = fork();
        if (p == 0) {
            for (int i = 0; i < N; i++) {
                pid_t c = fork();
                if (c == 0) {
                    execl("/linux/bin/busybox", "busybox", "true", (char *)NULL);
                    _exit(127);
                }
                int st = 0;
                if (c < 0 || waitpid(c, &st, 0) != c || !WIFEXITED(st) || WEXITSTATUS(st) != 0)
                    _exit(4);
            }
            _exit(0);
        }
        workers[w] = p;
    }
    int bad = 0;
    for (int w = 0; w < W; w++) {
        int st = 0;
        waitpid(workers[w], &st, 0);
        if (!WIFEXITED(st) || WEXITSTATUS(st) != 0)
            bad++;
    }
    if (bad)
        fail("fork", "a fork/exec/wait worker failed");
    else
        printf("SMPSTRESS fork: %d workers x %d fork+exec+wait ok, %.2f s\n", W, N, now() - t0);
}

/* ---- (f) FS / GS per thread under migration ---- */
static __thread unsigned long tls_val;
static unsigned long gs_area[16][8];
static atomic_int tls_errors;
#define TLS_THREADS 6
#define TLS_ITERS (120000 * sc / 100)

static void *tls_worker(void *arg)
{
    long id = (long)arg;
    unsigned long mark = 0xA5A5000000000000UL | ((unsigned long)id << 16);
    tls_val = mark ^ 0x1234;
    gs_area[id][0] = mark;
    gs_area[id][1] = ~mark;
    if (syscall(SYS_arch_prctl, 0x1001, (unsigned long)gs_area[id]) != 0) {   /* ARCH_SET_GS */
        atomic_fetch_add(&tls_errors, 1);
        return NULL;
    }
    unsigned long self = (unsigned long)pthread_self();
    for (int i = 0; i < TLS_ITERS; i++) {
        unsigned long g0, g1, fs0;
        __asm__ volatile("movq %%gs:0, %0" : "=r"(g0));
        __asm__ volatile("movq %%gs:8, %0" : "=r"(g1));
        __asm__ volatile("movq %%fs:0, %0" : "=r"(fs0));
        if (g0 != mark || g1 != ~mark || tls_val != (mark ^ 0x1234) || fs0 != self)
            atomic_fetch_add(&tls_errors, 1);
        if ((i % 97) == 0)
            sched_yield();
        if ((i % 2000) == 0) {
            usleep(300);
            note_cpu();
        }
    }
    unsigned long got = 0;
    if (syscall(SYS_arch_prctl, 0x1004, (unsigned long)&got) != 0 || got != (unsigned long)gs_area[id])   /* ARCH_GET_GS */
        atomic_fetch_add(&tls_errors, 1);
    return NULL;
}

static void test_tls(void)
{
    double t0 = now();
    pthread_t th[TLS_THREADS];
    for (long i = 0; i < TLS_THREADS; i++)
        pthread_create(&th[i], NULL, tls_worker, (void *)i);
    for (int i = 0; i < TLS_THREADS; i++)
        pthread_join(th[i], NULL);
    if (atomic_load(&tls_errors)) {
        char m[96];
        snprintf(m, sizeof m, "%d wrong FS/GS values", atomic_load(&tls_errors));
        fail("tls", m);
    } else {
        printf("SMPSTRESS tls: %d threads x %d checks of FS/GS bases ok, %.2f s\n", TLS_THREADS, TLS_ITERS, now() - t0);
    }
}

/* ---- (g) WP-247: the vDSO ---- */
#include <sys/auxv.h>
#include <sys/time.h>
static atomic_ullong vd_latest;
static atomic_int vd_bad;
#define VD_READS (250000 * sc / 100)
static void *vd_thread(void *arg)
{
    (void)arg;
    unsigned long long prev = 0;
    for (int i = 0; i < VD_READS; i++) {
        unsigned long long l = atomic_load(&vd_latest);     /* published by a read that finished earlier */
        struct timespec ts;
        clock_gettime(CLOCK_MONOTONIC, &ts);
        unsigned long long t = (unsigned long long)ts.tv_sec * 1000000000ULL + (unsigned long long)ts.tv_nsec;
        if (t < prev || t < l)
            atomic_fetch_add(&vd_bad, 1);
        prev = t;
        unsigned long long cur = l;
        while (t > cur && !atomic_compare_exchange_weak(&vd_latest, &cur, t))
            ;
        if ((i & 0xFFF) == 0)
            note_cpu();
    }
    return NULL;
}

static void test_vdso(void)
{
    unsigned long ehdr = getauxval(AT_SYSINFO_EHDR);
    if (!ehdr) {
        fail("vdso", "no AT_SYSINFO_EHDR");
        return;
    }
    /* vDSO (through glibc) against the raw syscall: close, never wildly apart */
    struct timespec a, b;
    clock_gettime(CLOCK_MONOTONIC, &a);
    syscall(SYS_clock_gettime, CLOCK_MONOTONIC, &b);
    long long da = (long long)(b.tv_sec - a.tv_sec) * 1000000000LL + (b.tv_nsec - a.tv_nsec);
    if (da < -5000000LL || da > 50000000LL) {
        char m[64];
        snprintf(m, sizeof m, "vdso and syscall monotonic differ by %lld ns", da);
        fail("vdso", m);
    }
    clock_gettime(CLOCK_REALTIME, &a);
    syscall(SYS_clock_gettime, CLOCK_REALTIME, &b);
    da = (long long)(b.tv_sec - a.tv_sec) * 1000000000LL + (b.tv_nsec - a.tv_nsec);
    if (da < -5000000LL || da > 50000000LL) {
        char m[64];
        snprintf(m, sizeof m, "vdso and syscall realtime differ by %lld ns", da);
        fail("vdso", m);
    }
    /* wall time against time() and gettimeofday() */
    struct timeval tv;
    gettimeofday(&tv, NULL);
    time_t tt = time(NULL);
    clock_gettime(CLOCK_REALTIME, &a);
    struct timespec c;
    clock_gettime(CLOCK_REALTIME_COARSE, &c);
    long ds = (long)(a.tv_sec - tt);
    long dv = (long)(a.tv_sec - tv.tv_sec);
    long dc = (long)(a.tv_sec - c.tv_sec);
    if (ds < -1 || ds > 1 || dv < -1 || dv > 1 || dc < -1 || dc > 1 || a.tv_sec < 1700000000L) {
        char m[96];
        snprintf(m, sizeof m, "wall time mismatch: clock %ld time %ld tod %ld coarse %ld", (long)a.tv_sec, (long)tt, (long)tv.tv_sec, (long)c.tv_sec);
        fail("vdso", m);
    }
    /* an unsupported clock still works through the syscall fallback */
    if (clock_gettime(CLOCK_PROCESS_CPUTIME_ID, &a) != 0)
        fail("vdso", "CLOCK_PROCESS_CPUTIME_ID failed");
    unsigned cpu = 99;
    if (sched_getcpu() < 0 || syscall(SYS_getcpu, &cpu, NULL, NULL) != 0 || (int)cpu >= ncpu())
        fail("vdso", "getcpu returned an invalid CPU");
    /* monotonic never goes backwards across CPUs: 4 threads x 250k reads (1M), each also checks the global latest */
    pthread_t th[4];
    atomic_store(&vd_latest, 0);
    atomic_store(&vd_bad, 0);
    for (int i = 0; i < 4; i++)
        pthread_create(&th[i], NULL, vd_thread, NULL);
    for (int i = 0; i < 4; i++)
        pthread_join(th[i], NULL);
    if (atomic_load(&vd_bad)) {
        char m[64];
        snprintf(m, sizeof m, "monotonic clock went backwards %d times", atomic_load(&vd_bad));
        fail("vdso", m);
        return;
    }
    printf("SMPSTRESS vdso: ok (1M monotonic reads on 4 threads, vdso at 0x%lx)\n", ehdr);
}

/* ---- WP-252 soak: random test, random size, forever (the host harness stops it) ---- */
static const char *soak_cur = "?";
static void soak_alarm(int sig)
{
    (void)sig;
    char m[96];
    int n = snprintf(m, sizeof m, "SOAK FAIL hang in %s (150 s without finishing)\n", soak_cur);
    if (write(1, m, (size_t)n) < 0)
        n = 0;
    _exit(2);
}

static void soak_bkl(void)
{
    FILE *f = fopen("/proc/perf", "r");
    if (!f)
        return;
    char l[256];
    while (fgets(l, sizeof l, f))
        if (!strncmp(l, "bkl:", 4) || !strncmp(l, "tlb:", 4) || !strncmp(l, "hold histogram", 14) || !strncmp(l, "tick:", 5))
            printf("SOAK bkl| %s", l);
    fclose(f);
}

static void soak(void)
{
    static const struct { const char *n; void (*f)(void); } T[] = {
        { "cpu", test_cpu }, { "futex", test_futex }, { "pipe", test_pipe }, { "mmap", test_mmap },
        { "fork", test_fork }, { "tls", test_tls }, { "vdso", test_vdso },
    };
    static const int scales[] = { 50, 75, 100, 150, 200 };
    unsigned long x = (unsigned long)time(NULL) * 2654435761UL ^ (unsigned long)getpid();
    int iter = 0;
    signal(SIGALRM, soak_alarm);
    printf("SOAK start: %d CPUs online\n", ncpu());
    for (;;) {
        x ^= x << 13; x ^= x >> 7; x ^= x << 17;
        int t = (int)(x % 7);
        sc = scales[(x >> 8) % 5];
        soak_cur = T[t].n;
        printf("SOAK iter %d begin %s scale %d%%\n", iter + 1, T[t].n, sc);
        double t0 = now();
        int before = failures;
        alarm(150);
        T[t].f();
        alarm(0);
        if (failures != before) {
            printf("SOAK FAIL iter %d test %s\n", iter + 1, T[t].n);
            soak_bkl();
            exit(1);
        }
        iter++;
        printf("SOAK iter %d ok %s %.1f s\n", iter, T[t].n, now() - t0);
        if (iter % 5 == 0)
            soak_bkl();
    }
}

int main(int argc, char **argv)
{
    setvbuf(stdout, NULL, _IOLBF, 0);
    const char *only = argc > 1 ? argv[1] : NULL;
    cpus_seen = mmap(NULL, PG, PROT_READ | PROT_WRITE, MAP_SHARED | MAP_ANONYMOUS, -1, 0);
    if (cpus_seen == MAP_FAILED) {
        static atomic_ulong local;
        cpus_seen = &local;
    }
    printf("SMPSTRESS: %d CPUs online\n", ncpu());
    note_cpu();
    if (only && !strcmp(only, "soak")) {
        soak();
        return 0;
    }
    if (!only || !strcmp(only, "cpu"))   test_cpu();
    if (!only || !strcmp(only, "futex")) test_futex();
    if (!only || !strcmp(only, "pipe"))  test_pipe();
    if (!only || !strcmp(only, "mmap"))  test_mmap();
    if (!only || !strcmp(only, "fork"))  test_fork();
    if (!only || !strcmp(only, "tls"))   test_tls();
    if (!only || !strcmp(only, "vdso"))  test_vdso();
    unsigned long m = atomic_load(cpus_seen);
    printf("SMPSTRESS: threads/processes ran on %d distinct CPUs (mask 0x%lx)\n", __builtin_popcountl(m), m);
    if (failures) {
        printf("SMPSTRESS: FAILED (%d)\n", failures);
        return 1;
    }
    printf("SMPSTRESS: ALL OK\n");
    return 0;
}
