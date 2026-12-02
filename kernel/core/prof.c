/* WP-242: profiler. The kernel runs with interrupts off, so a timer-tick RIP sampler only sees user
 * code and the idle loop. Kernel time is therefore accounted exactly instead: cycles per syscall
 * number, page faults, IRQ handlers, the parts of the timer tick, idle, and named sections
 * (page cache fill, USB reads). The sampler still records kernel RIPs whenever one is observed
 * (idle loop, interrupt windows); /bin/prof symbolises them against /etc/ksyms. */
#include <stdarg.h>
#include "prof.h"
#include "sched.h"
#include "lib.h"
#include "fs.h"
#include "mm.h"
#include "smp.h"
#include "multiboot2.h"

struct pstat { uint64_t n, cyc, extra, max; };

#define NLX 450
#define NNAT 64
#define NFR 64
#define KTAB 2048
#define NTASK 48

struct pdata {
    uint64_t t0, t_end;                   /* rdtsc at (re)start; at stop (0 = running) */
    struct pstat lx[NLX], nat[NNAT];
    struct pstat fault, irq[16], tick[PT_N], named[PN_N], blit;
    uint64_t blit_bytes, idle, irq_total;
    uint64_t frames, frame_ring[NFR], frame_area_ring[NFR];
    uint64_t s_user, s_kern, s_idle, s_total;
    struct { uint64_t key; uint32_t cnt; } ktab[KTAB];
    struct { int pid; char name[16]; uint32_t user, kern, idle; } tasks[NTASK];
};

static struct pdata P, F;                 /* live, frozen (prof stop) */
static bool sampling, frozen;
static uint64_t mhz = 1000;

#define NEV 28
static struct { uint64_t ms; char text[56]; } ev[NEV];
static unsigned ev_n;
static uint64_t ev_t0;               /* TSC at prof_init: milestones use real time, the 1 kHz tick loses ticks in long syscalls */

extern int kvsnprintf(char *buf, size_t cap, const char *fmt, va_list ap);

void prof_init(void)
{
    mhz = cpu.tsc_mhz ? cpu.tsc_mhz : 1000;
    P.t0 = rdtsc();
    ev_t0 = P.t0;
}

void prof_event(const char *fmt, ...)
{
    va_list ap;
    va_start(ap, fmt);
    unsigned k = ev_n++ % NEV;
    ev[k].ms = (rdtsc() - ev_t0) / mhz / 1000;
    kvsnprintf(ev[k].text, sizeof ev[k].text, fmt, ap);
    va_end(ap);
    kprintf("PEV: %lu ms %s\n", (unsigned long)ev[k].ms, ev[k].text);
}

static void acc(struct pstat *s, uint64_t cyc)
{
    __atomic_fetch_add(&s->n, 1, __ATOMIC_RELAXED);
    __atomic_fetch_add(&s->cyc, cyc, __ATOMIC_RELAXED);
    uint64_t m = __atomic_load_n(&s->max, __ATOMIC_RELAXED);
    if (cyc > m)
        __atomic_store_n(&s->max, cyc, __ATOMIC_RELAXED);
}

void prof_syscall(bool lx, uint64_t nr, uint64_t cyc)
{
    if (lx) {
        if (nr < NLX)
            acc(&P.lx[nr], cyc);
    } else if (nr < NNAT) {
        acc(&P.nat[nr], cyc);
    }
}
void prof_fault(uint64_t cyc) { acc(&P.fault, cyc); }
void prof_irq(int irq, uint64_t cyc)
{
    if (irq >= 0 && irq < 16)
        acc(&P.irq[irq], cyc);
    __atomic_fetch_add(&P.irq_total, cyc, __ATOMIC_RELAXED);
}
uint64_t prof_irq_total(void) { return __atomic_load_n(&P.irq_total, __ATOMIC_RELAXED); }
void prof_idle(uint64_t cyc) { __atomic_fetch_add(&P.idle, cyc, __ATOMIC_RELAXED); }
void prof_tick_part(int part, uint64_t cyc) { acc(&P.tick[part], cyc); }
void prof_named(int w, uint64_t cyc, uint64_t amount)
{
    acc(&P.named[w], cyc);
    __atomic_fetch_add(&P.named[w].extra, amount, __ATOMIC_RELAXED);
}

void prof_blit(uint64_t cyc, uint64_t bytes)
{
    acc(&P.blit, cyc);
    P.blit_bytes += bytes;
}

void prof_frame(uint64_t cyc, int area)
{
    unsigned k = (unsigned)(P.frames % NFR);
    P.frame_ring[k] = cyc;
    P.frame_area_ring[k] = (uint64_t)area;
    P.frames++;
}

void prof_sample(struct regs *r)
{
    if (!sampling)
        return;
    bool user = (r->cs & 3) == 3;
    P.s_total++;
    int slot = -1;
    for (int i = 0; i < NTASK; i++) {
        if (!P.tasks[i].name[0]) {
            P.tasks[i].pid = current->pid;
            strlcpy(P.tasks[i].name, current->name, sizeof P.tasks[i].name);
            slot = i;
            break;
        }
        if (P.tasks[i].pid == current->pid) {
            slot = i;
            break;
        }
    }
    if (user) {
        P.s_user++;
        if (slot >= 0) P.tasks[slot].user++;
        return;
    }
    if (current->pid == 0) {
        P.s_idle++;
        if (slot >= 0) P.tasks[slot].idle++;
    } else {
        P.s_kern++;
        if (slot >= 0) P.tasks[slot].kern++;
    }
    uint64_t key = (r->rip >> 4) + 1;
    uint32_t h = (uint32_t)((key * 0x9E3779B97F4A7C15ULL) >> 40) & (KTAB - 1);
    for (int k = 0; k < KTAB; k++) {
        uint32_t i = (h + (uint32_t)k) & (KTAB - 1);
        if (P.ktab[i].key == key) { P.ktab[i].cnt++; return; }
        if (!P.ktab[i].key) { P.ktab[i].key = key; P.ktab[i].cnt = 1; return; }
    }
}

static const char *lxname(unsigned n)
{
    static const struct { unsigned n; const char *s; } t[] = {
        {0,"read"},{1,"write"},{2,"open"},{3,"close"},{4,"stat"},{5,"fstat"},{6,"lstat"},{7,"poll"},{8,"lseek"},
        {9,"mmap"},{10,"mprotect"},{11,"munmap"},{12,"brk"},{13,"rt_sigaction"},{14,"rt_sigprocmask"},{16,"ioctl"},
        {17,"pread64"},{19,"readv"},{20,"writev"},{21,"access"},{22,"pipe"},{23,"select"},{24,"sched_yield"},
        {25,"mremap"},{28,"madvise"},{32,"dup"},{33,"dup2"},{35,"nanosleep"},{39,"getpid"},{41,"socket"},
        {42,"connect"},{44,"sendto"},{45,"recvfrom"},{46,"sendmsg"},{47,"recvmsg"},{56,"clone"},{57,"fork"},
        {59,"execve"},{60,"exit"},{61,"wait4"},{62,"kill"},{72,"fcntl"},{78,"getdents"},{79,"getcwd"},
        {82,"rename"},{83,"mkdir"},{87,"unlink"},{89,"readlink"},{202,"futex"},{217,"getdents64"},
        {228,"clock_gettime"},{230,"clock_nanosleep"},{231,"exit_group"},{232,"epoll_wait"},{233,"epoll_ctl"},
        {257,"openat"},{262,"newfstatat"},{271,"ppoll"},{281,"epoll_pwait"},{293,"pipe2"},{318,"getrandom"},
        {334,"rseq"},{435,"clone3"},{439,"faccessat2"},
    };
    for (unsigned i = 0; i < sizeof t / sizeof t[0]; i++)
        if (t[i].n == n)
            return t[i].s;
    return "?";
}

static uint64_t us(uint64_t cyc) { return cyc / mhz; }

struct top { uint64_t cyc; unsigned nr; bool lx; };

#define W(...) do { if (n < (int)cap - 1) n += ksnprintf(b + n, cap - (size_t)n, __VA_ARGS__); } while (0)

static int gen_perf(char *b, size_t cap, const struct pdata *d)
{
    uint64_t total = (d->t_end ? d->t_end : rdtsc()) - d->t0;
    if (!total) total = 1;
    uint64_t wall_ms = us(total) / 1000;
    if (!wall_ms) wall_ms = 1;
    int n = 0;
    uint64_t sys = d->fault.cyc;
    for (int i = 0; i < NLX; i++) sys += d->lx[i].cyc;
    for (int i = 0; i < NNAT; i++) sys += d->nat[i].cyc;
    uint64_t idle = d->idle, irq = d->irq_total;
    uint64_t user = total > idle + irq + sys ? total - idle - irq - sys : 0;
    W("Monis perf: window %lu ms, tsc %lu MHz\n", (unsigned long)wall_ms, (unsigned long)mhz);
    W("cpu: user %lu.%lu%% syscall+fault %lu.%lu%% irq %lu.%lu%% idle %lu.%lu%%\n",
      (unsigned long)(user * 100 / total), (unsigned long)(user * 1000 / total % 10),
      (unsigned long)(sys * 100 / total), (unsigned long)(sys * 1000 / total % 10),
      (unsigned long)(irq * 100 / total), (unsigned long)(irq * 1000 / total % 10),
      (unsigned long)(idle * 100 / total), (unsigned long)(idle * 1000 / total % 10));
    static const char *const pn[PT_N] = { "usb_poll", "net_poll", "audio_poll", "gui_tick", "tick total" };
    W("per-tick cost, avg/max in us (calls):\n");
    for (int i = 0; i < PT_N; i++) {
        const struct pstat *s = &d->tick[i];
        uint64_t avg_ns = s->n ? s->cyc * 1000 / mhz / s->n : 0;
        W("  %-10s %lu.%03lu / %lu.%03lu (%lu)\n", pn[i], (unsigned long)(avg_ns / 1000), (unsigned long)(avg_ns % 1000),
          (unsigned long)(s->max / mhz), (unsigned long)(s->max * 1000 / mhz % 1000), (unsigned long)s->n);
    }
    uint64_t fr = d->frames < NFR ? d->frames : NFR, sum = 0, mx = 0, area = 0, mxa = 0;
    for (uint64_t i = 0; i < fr; i++) {
        sum += d->frame_ring[i];
        area += d->frame_area_ring[i];
        if (d->frame_ring[i] > mx) { mx = d->frame_ring[i]; mxa = d->frame_area_ring[i]; }
    }
    W("compositor: %lu frames in window; last %lu: avg %lu us, max %lu us (area %lu px), avg area %lu px\n",
      (unsigned long)d->frames, (unsigned long)fr, (unsigned long)(fr ? us(sum) / fr : 0), (unsigned long)us(mx),
      (unsigned long)mxa, (unsigned long)(fr ? area / fr : 0));
    W("  blit to fb: %lu calls, %lu KiB, %lu us = %lu MB/s\n", (unsigned long)d->blit.n,
      (unsigned long)(d->blit_bytes >> 10), (unsigned long)us(d->blit.cyc),
      (unsigned long)(d->blit.cyc ? d->blit_bytes * mhz / d->blit.cyc : 0));
    W("page faults: %lu, %lu us total (avg %lu us, max %lu us)\n", (unsigned long)d->fault.n, (unsigned long)us(d->fault.cyc),
      (unsigned long)(d->fault.n ? us(d->fault.cyc) / d->fault.n : 0), (unsigned long)us(d->fault.max));
    static const char *const nn[PN_N] = { "pagecache fill (pages)", "usb read cmds (KiB)", "execve", "kmalloc", "pmm_alloc" };
    for (int i = 0; i < PN_N; i++)
        W("%s: %lu x, %lu us, %lu\n", nn[i], (unsigned long)d->named[i].n, (unsigned long)us(d->named[i].cyc),
          (unsigned long)d->named[i].extra);
    struct top tp[8];
    int nt = 0;
    for (int pass = 0; pass < 8; pass++) {
        struct top best = { 0, 0, false };
        for (int i = 0; i < NLX + NNAT; i++) {
            bool lx = i < NLX;
            unsigned nr = lx ? (unsigned)i : (unsigned)(i - NLX);
            const struct pstat *s = lx ? &d->lx[nr] : &d->nat[nr];
            bool taken = false;
            for (int k = 0; k < nt; k++)
                if (tp[k].nr == nr && tp[k].lx == lx) taken = true;
            if (!taken && s->cyc > best.cyc) { best.cyc = s->cyc; best.nr = nr; best.lx = lx; }
        }
        if (!best.cyc) break;
        tp[nt++] = best;
    }
    W("top syscalls by cpu time (us, calls, max us):\n");
    for (int k = 0; k < nt; k++) {
        const struct pstat *s = tp[k].lx ? &d->lx[tp[k].nr] : &d->nat[tp[k].nr];
        if (tp[k].lx)
            W("  %-14s %9lu %7lu max %lu\n", lxname(tp[k].nr), (unsigned long)us(s->cyc), (unsigned long)s->n, (unsigned long)us(s->max));
        else
            W("  monis#%-7u %9lu %7lu max %lu\n", tp[k].nr, (unsigned long)us(s->cyc), (unsigned long)s->n, (unsigned long)us(s->max));
    }
    if (n < (int)cap - 1200)
        n += bkl_stats_text(b + n, cap - (size_t)n);      /* WP-246: BKL contention, the input of stage 3 */
    W("milestones (ms since boot):\n");
    unsigned cnt = ev_n < NEV ? ev_n : NEV, first = ev_n < NEV ? 0 : ev_n % NEV;
    for (unsigned i = 0; i < cnt; i++) {
        unsigned k = (first + i) % NEV;
        W("  %6lu %s\n", (unsigned long)ev[k].ms, ev[k].text);
    }
    return n;
}

static int gen_profile(char *b, size_t cap, const struct pdata *d)
{
    int n = gen_perf(b, cap - 2000, d);
    W("S total %lu user %lu kern %lu idle %lu\n", (unsigned long)d->s_total, (unsigned long)d->s_user,
      (unsigned long)d->s_kern, (unsigned long)d->s_idle);
    for (int i = 0; i < NTASK && d->tasks[i].name[0]; i++)
        W("T %d %s %u %u %u\n", d->tasks[i].pid, d->tasks[i].name, d->tasks[i].user, d->tasks[i].kern, d->tasks[i].idle);
    static uint32_t used[KTAB / 32];
    memset(used, 0, sizeof used);
    for (int pass = 0; pass < 40; pass++) {
        int bi = -1;
        uint32_t bc = 0;
        for (int i = 0; i < KTAB; i++)
            if (d->ktab[i].key && d->ktab[i].cnt > bc && !(used[i >> 5] & (1u << (i & 31)))) { bc = d->ktab[i].cnt; bi = i; }
        if (bi < 0) break;
        used[bi >> 5] |= 1u << (bi & 31);
        W("K %lx %u\n", (unsigned long)((d->ktab[bi].key - 1) << 4), bc);
    }
    return n;
}

#define BUFSZ 8192

static int auto_state;                    /* 0 = armed, 1 = capturing a Firefox launch, 2 = done or manual session */

static void prof_start(void)
{
    memset(&P, 0, sizeof P);
    P.t0 = rdtsc();
    frozen = false;
    sampling = true;
}

static void prof_stop_report(void)
{
    sampling = false;
    memcpy(&F, &P, sizeof P);
    F.t_end = rdtsc();
    frozen = true;
    /* the report also goes to the serial log (one kprintf per line), for automated runs */
    char *rep = kmalloc(BUFSZ);
    if (rep) {
        int rn = gen_perf(rep, BUFSZ, &F);
        for (int i = 0; i < rn;) {
            int j = i;
            while (j < rn && rep[j] != '\n')
                j++;
            rep[j] = 0;
            kprintf("PROF: %s\n", rep + i);
            i = j + 1;
        }
        kfree(rep);
    }
}

/* The Firefox launch is captured automatically: profiling starts at the first exec of firefox and is
 * frozen when its first window appears, so `prof` afterwards prints the launch breakdown. */

/* ---- WP-252: Firefox launch watchdog. The launcher exec arms it, the first "Mozilla" window disarms it; if no window
 * shows up within ffwatch=<ms> (default 300 s) the kernel prints everything needed to find a stuck wait: per-CPU
 * state, /proc/smp, BKL stats, the perf window, every task with its wait channel, the page-cache windows in flight,
 * the USB device lock and the last 40 kernel log lines. Wait channels are addresses: resolve with `nm monis.elf`. */
static long hang_atoi(const char *s)
{
    long v = 0;
    while (*s >= '0' && *s <= '9')
        v = v * 10 + (*s++ - '0');
    return v;
}
extern volatile uint32_t sched_gen;
static bool hang_armed;
static uint64_t hang_t0, hang_limit_ms;
#define HANG_BUF 24576

static void hang_print(const char *tag, const char *text)
{
    for (const char *p = text; *p;) {
        const char *e = strchr(p, '\n');
        size_t l = e ? (size_t)(e - p) : strlen(p);
        kprintf("HANGDUMP %s: %.*s\n", tag, (int)l, p);
        if (!e)
            break;
        p = e + 1;
    }
}

static void hang_dump(uint64_t waited_ms)
{
    static char *b;
    if (!b)
        b = kmalloc(HANG_BUF);
    if (!b)
        return;
    kprintf("HANGDUMP begin: no Firefox window after %lu ms (tick %lu, sched_gen %u)\n", (unsigned long)waited_ms,
            (unsigned long)timer_ticks(), sched_gen);
    for (int i = 0; i < ncpus_online; i++) {
        struct cpu *c = &cpus[i];
        kprintf("HANGDUMP cpu%d: cur pid %d (%s) state %d idle_flag %u kicked %u need_resched %d bkl_depth %u lapic_ticks %lu\n", i,
                c->cur ? c->cur->pid : -1, c->cur ? c->cur->name : "?", c->cur ? (int)c->cur->state : -1, c->idle_flag, c->kicked,
                (int)c->need_resched, c->bkl_depth, (unsigned long)c->lapic_ticks);
    }
    smp_proc_text(b, HANG_BUF);
    hang_print("smp", b);
    bkl_stats_text(b, HANG_BUF);
    hang_print("bkl", b);
    gen_perf(b, HANG_BUF, &P);
    hang_print("perf", b);
    tasks_text(b, HANG_BUF);
    hang_print("task", b);
    size_t n = klog_size(), off = n > 6000 ? n - 6000 : 0;
    size_t got = klog_read(b, off, n - off < HANG_BUF - 1 ? n - off : HANG_BUF - 1);
    b[got] = 0;
    int nl = 0;
    char *start = b + got;
    while (start > b && nl < 41) {
        start--;
        if (*start == '\n')
            nl++;
    }
    hang_print("klog", start + (nl >= 41 ? 1 : 0));
    kprintf("HANGDUMP end\n");
}

void hang_watch_tick(uint64_t now)
{
    if (hang_armed && now - hang_t0 > hang_limit_ms) {
        hang_armed = false;
        hang_dump(now - hang_t0);
    }
}

void prof_exec(const char *name, int pid)
{
    prof_event("exec %s pid %d", name, pid);
    if (!hang_armed && !strcmp(name, "firefox")) {
        char v[16];
        hang_limit_ms = cmdline_get("ffwatch", v, sizeof v) ? (uint64_t)hang_atoi(v) : 300000;
        hang_t0 = timer_ticks();
        hang_armed = true;
        if (cmdline_has("ffcold"))
            pagecache_shrink();                 /* WP-252: every test launch starts with a cold page cache (reads the stick again) */
    }
    if (auto_state == 0 && !strncmp(name, "firefox", 7)) {
        prof_start();
        auto_state = 1;
    }
}

void prof_window(const char *title, int pid)
{
    prof_event("window '%.20s' pid %d", title, pid);
    if (hang_armed && !strncmp(title, "Mozilla", 7)) {
        hang_armed = false;
        kprintf("FFLAUNCH: window after %lu ms\n", (unsigned long)(timer_ticks() - hang_t0));
    }
    if (auto_state == 1 && !strncmp(title, "Mozilla", 7)) {
        auto_state = 2;
        prof_stop_report();
    }
}
bool prof_proc_refresh(const char *path)
{
    if (!strncmp(path, "/proc/tune.", 11)) {
        extern bool gui_tune_dmgone, fb_tune_old;
        extern bool heap_tune_old;
        bool *flag = !strcmp(path + 11, "dmgone") ? &gui_tune_dmgone : !strcmp(path + 11, "fbold") ? &fb_tune_old :
                     !strcmp(path + 11, "kmold") ? &heap_tune_old : NULL;
        if (!flag)
            return false;
        *flag = !*flag;
        char t[40];
        int tn = ksnprintf(t, sizeof t, "%s = %d\n", path + 11, *flag);
        vfs_write_file(path, t, (size_t)tn);
        return true;
    }
    if (!strcmp(path, "/proc/tasks")) {
        static char *tb;
        if (!tb)
            tb = kmalloc(65536);
        if (!tb)
            return false;
        int tn = tasks_text(tb, 65536);
        vfs_write_file(path, tb, (size_t)tn);
        return true;
    }
    if (!strcmp(path, "/proc/displays")) {
        extern void display_manager_publish_proc(void);
        display_manager_publish_proc();
        return true;
    }
    if (!strcmp(path, "/proc/nv")) {
        extern void nvidia_proc_refresh(void);
        nvidia_proc_refresh();
        return true;
    }
    if (!strcmp(path, "/proc/dri")) {
        extern void drm_proc_refresh(void);
        drm_proc_refresh();
        return true;
    }
    if (!strcmp(path, "/proc/cast")) {
        extern void cast_publish_proc(void);
        cast_publish_proc();
        return true;
    }
    if (strncmp(path, "/proc/perf", 10) && strncmp(path, "/proc/profile", 13))
        return false;
    static char *buf;
    if (!buf)
        buf = kmalloc(BUFSZ);
    if (!buf)
        return false;
    int n;
    if (!strcmp(path, "/proc/profile.start")) {
        auto_state = 2;                          /* a manual session: no automatic Firefox capture */
        prof_start();
        n = ksnprintf(buf, BUFSZ, "profiling started\n");
    } else if (!strcmp(path, "/proc/profile.stop")) {
        prof_stop_report();
        n = ksnprintf(buf, BUFSZ, "profiling stopped\n");
    } else if (!strcmp(path, "/proc/profile.reset")) {
        n = 0;
    } else if (!strcmp(path, "/proc/profile")) {
        n = gen_profile(buf, BUFSZ, frozen ? &F : &P);
    } else if (!strcmp(path, "/proc/perf")) {
        n = gen_perf(buf, BUFSZ, &P);
    } else {
        return false;
    }
    vfs_write_file(path, buf, (size_t)n);
    return true;
}
