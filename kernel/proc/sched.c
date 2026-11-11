/* Preemptive round-robin scheduler. The kernel itself is not preemptible: it runs with interrupts disabled
 * except in the idle loop and in user mode. WP-246: it also runs under the Big Kernel Lock (arch/bkl.c), so
 * the scheduler data below is still touched by one CPU at a time. schedule() keeps the lock held across a
 * task switch; each CPU has its own idle task. */
#include "sched.h"
#include "net.h"
#include "audio.h"
#include "mm.h"
#include "lib.h"
#include "drivers.h"
#include "gui.h"
#include "persist.h"
#include "usb.h"
#include "fs.h"
#include "prof.h"


struct task *task_list;
volatile uint32_t tick_work_pending;             /* WP-247: see smp.h */

static struct task idle_task;                    /* the boot CPU's idle task; the APs' are in cpu->idle */
/* WP-244: the scheduler globals that are per CPU live in struct cpu; the BSP is cpus[0]. */
#define need_resched (this_cpu()->need_resched)
#define slice_start  (this_cpu()->slice_start)
static uint64_t last_status;
static char sleep_chan;               /* wait channel for timed sleeps */
char poll_chan;                       /* wait channel of poll/select/epoll waiters (WP-203) */
static struct task *reap_pending;     /* a TASK_DEAD thread freed once we're off its kstack */

#define is_idle(t) ((t)->pid == 0)

void sched_init(void)
{
    memset(&idle_task, 0, sizeof idle_task);
    idle_task.pid = 0;
    strlcpy(idle_task.name, "kernel", sizeof idle_task.name);
    idle_task.state = TASK_RUNNING;
    idle_task.on_cpu = 0;
    idle_task.last_cpu = 0;
    memcpy(idle_task.fpu, fpu_default_state, sizeof idle_task.fpu);
    this_cpu()->idle = &idle_task;
    current = &idle_task;
    task_list = &idle_task;
}

void sched_request(void)
{
    need_resched = true;
}

static struct task *pick_next(void)
{
    struct cpu *c = this_cpu();
    struct task *start = current->next ? current->next : task_list;
    struct task *t = start, *best = NULL;
    do {
        if (!is_idle(t) && t->state == TASK_READY && (t->on_cpu < 0 || t->on_cpu == c->id)) {
            if (t->last_cpu == c->id || t->last_cpu < 0 || ncpus_online < 2)
                return t;                       /* cache warm here (or no history) */
            if (!best)
                best = t;                       /* fall back to the first runnable task of another CPU */
        }
        t = t->next ? t->next : task_list;
    } while (t != start);
    if (best) {
        c->tasks_stolen++;
        __atomic_fetch_add(&st_work_steals, 1, __ATOMIC_RELAXED);
        return best;
    }
    if (!is_idle(current) && current->state == TASK_RUNNING)
        return current;
    return c->idle;
}

void schedule(void)
{
    struct cpu *c = this_cpu();
    /* Free a TASK_DEAD thread from a previous call: we're guaranteed to no
     * longer be running on its kernel stack by the time schedule() is
     * called again (WP-195). */
    if (reap_pending) {
        struct task *dead = reap_pending;
        reap_pending = NULL;
        task_reap(dead);
    }

    need_resched = false;
    struct task *prev = current;
    struct task *next = pick_next();
    slice_start = timer_ticks();
    if (next == prev)
        return;
    c->sched_switches++;

    if (prev->state == TASK_DEAD)
        reap_pending = prev;
    else if (prev->state == TASK_RUNNING) {
        prev->state = TASK_READY;
        if (!is_idle(prev))
            __atomic_fetch_add(&sched_gen, 1, __ATOMIC_RELEASE);   /* preempted: an idle CPU may take it */
    }
    next->state = TASK_RUNNING;
    prev->on_cpu = -1;
    next->on_cpu = c->id;
    next->last_cpu = c->id;
    current = next;

    if (next->kstack)
        tss_set_rsp0((uint64_t)next->kstack + KSTACK_SIZE);
    /* Threads sharing a struct mm (CLONE_VM) never need a CR3 reload between
     * each other (WP-195). */
    if (next->mm != prev->mm) {
        mm_cpu_leave(prev->mm);
        mm_cpu_enter(next->mm);
        uint64_t cr3 = next->mm ? next->mm->pml4 : kernel_pml4;
        if (vmm_current() != cr3)
            write_cr3(cr3);
    }
    fpu_save(prev->fpu);
    fpu_restore(next->fpu);
    prev->fs_base = rdmsr(0xC0000100);   /* MSR_FS_BASE: user thread pointer */
    wrmsr(0xC0000100, next->fs_base);
    prev->gs_base = rdmsr(0xC0000102);   /* MSR_KERNEL_GS_BASE: the user GS base while in the kernel (swapgs) */
    wrmsr(0xC0000102, next->gs_base);
    /* The BKL stays held across the switch; only the nesting depth belongs to the task. */
    prev->bkl_depth = c->bkl_depth;
    c->bkl_depth = next->bkl_depth;
    context_switch(&prev->ksp, next->ksp);
    /* We may be on another CPU now: nothing cached from before the switch may be used below. */
}

/* A new task's first instruction (isr.asm task_first_run): it owes the lock one release. */
void sched_first_run(void)
{
    bkl_exit();
}

/* LAPIC timer on an AP: charge the running task and end its slice. */
void sched_tick_ap(void)
{
    if (!current || is_idle(current))
        return;
    current->cpu_ticks++;
    if (timer_ticks() - slice_start >= TIME_SLICE_MS)
        need_resched = true;
}

void sched_tick(struct regs *r)
{
    uint64_t now = timer_ticks();
    uint64_t tick0 = rdtsc();
    current->cpu_ticks++;
    for (struct task *t = task_list; t; t = t->next) {
        if (t->state == TASK_SLEEPING && t->wake_tick && t->wake_tick <= now) {
            t->wake_tick = 0;
            t->state = TASK_READY;
            if (!sched_kick(t))
                need_resched = true;
        } else if (ncpus_online > 1 && !is_idle(t) && t->state == TASK_READY && t->on_cpu < 0) {
            /* WP-310: proactive load spread - if a runnable task is waiting while an AP is idle, kick it */
            sched_kick(t);
        }
    }
    if (!is_idle(current) && now - slice_start >= TIME_SLICE_MS)
        need_resched = true;
    signal_itimer_tick(now);
    timerfd_tick(now);
    uint64_t p0 = rdtsc();
    gui_tick();
    uint64_t p1 = rdtsc();
    usb_poll();
    i2c_hid_poll();
    uint64_t p2 = rdtsc();
    net_poll();
    uint64_t p3 = rdtsc();
    audio_poll();
    uint64_t p4 = rdtsc();
    prof_tick_part(PT_GUI, p1 - p0);
    prof_tick_part(PT_USB, p2 - p1);
    prof_tick_part(PT_NET, p3 - p2);
    prof_tick_part(PT_AUDIO, p4 - p3);
    if (r)
        prof_sample(r);                 /* r is NULL for tick work run late from the idle loop (WP-247) */
    if (now - last_status >= 500) {
        last_status = now;
        tty_status_tick();
        smp_publish();                  /* WP-244: /proc/smp tick counters */
        sched_tasks_publish();          /* WP-283: /proc/tasks, for photographing a hang */
        hang_watch_tick(now);           /* WP-252 */
    }
    prof_tick_part(PT_TOTAL, rdtsc() - tick0);
}

/* Called on every return to user mode. */
void sched_user_return(struct regs *r)
{
    if (current->killed)
        task_exit(current->kill_code);
    if (this_cpu()->id == 0)
        usb_deferred();                 /* WP-233: xHCI hot plug and error recovery (BSP only) */
    if (need_resched)
        schedule();
    if (current->killed)
        task_exit(current->kill_code);
    if (current->personality == PERS_LINUX)
        signal_deliver_pending(r);      /* WP-200: no-op unless something is pending */
}

/* WP-252: one line per task: state, wait channel, CPU, last Linux syscall (/proc/tasks and the hang dump) */
int tasks_text(char *buf, size_t n)
{
    static const char *const st[] = { "RUN", "READY", "SLEEP", "ZOMBIE", "DEAD" };
    int w = ksnprintf(buf, n, "pid  tgid name             state  on_cpu last_cpu wait_chan        wake_tick  blocked_ms sys a1\n");
    for (struct task *t = task_list; t && w < (int)n - 128; t = t->next) {
        if (is_idle(t))
            continue;
        w += ksnprintf(buf + w, n - w, "%-4d %-4d %-16.16s %-6s %-6d %-8d %-16lx %-10lu %-10lu %lu %lx\n", t->pid, t->tgid, t->name,
                       t->state < 5 ? st[t->state] : "?", t->on_cpu, t->last_cpu, (unsigned long)(uintptr_t)t->wait_chan,
                       (unsigned long)t->wake_tick, (unsigned long)(t->blocked_cyc / 1000000), (unsigned long)t->last_sys,
                       (unsigned long)t->last_a1);
    }
    return w;
}

void sleep_on(void *chan)
{
    current->wait_chan = chan;
    current->state = TASK_SLEEPING;
    uint64_t b0 = rdtsc();
    schedule();
    current->blocked_cyc += rdtsc() - b0;
    current->wait_chan = NULL;
}

void wakeup(void *chan)
{
    for (struct task *t = task_list; t; t = t->next) {
        if (t->state == TASK_SLEEPING && (t->wait_chan == chan || t->wait_chan == &poll_chan)) {
            t->state = TASK_READY;
            if (!sched_kick(t))
                need_resched = true;
        }
    }
}

/* WP-283: /proc/tasks, one line per task: who is blocked where. Meant for photographing a hang.
 * Wait channels: poll = poll/select/epoll waiters, sleep = timed sleep, else the address of the
 * object slept on (a futex waiter, a socket, a pipe...). */
static const char *lx_sys_name(uint64_t n)
{
    switch (n) {
    case 0: return "read";       case 1: return "write";      case 7: return "poll";
    case 17: return "pread64";   case 20: return "writev";    case 35: return "nanosleep";
    case 43: return "accept";    case 44: return "sendto";    case 45: return "recvfrom";
    case 46: return "sendmsg";   case 47: return "recvmsg";   case 61: return "wait4";
    case 202: return "futex";    case 230: return "clock_nanosleep"; case 232: return "epoll_wait";
    case 271: return "ppoll";    case 281: return "epoll_pwait"; case 270: return "pselect6";
    case 23: return "select";    case 288: return "accept4";  case 247: return "waitid";
    }
    return "-";
}

static const char *fd_kind(struct task *t, uint64_t fd)
{
    if (!t->files || fd >= MAX_FDS)
        return "";
    struct file *f = t->files->fds[fd];
    if (!f)
        return "closed";
    if (f->pipe)
        return f->pipe_write ? "pipe-w" : "pipe-r";
    if (f->sock)
        return "inet";
    if (f->fops)
        return "special";
    return "file";
}

int sched_tasks_text(char *buf, size_t n)
{
    int w = ksnprintf(buf, n, "pid  tgid state cpu name             wait         syscall(a1 kind)\n");
    static const char *const st[] = { "run", "ready", "sleep", "zombie", "dead" };
    for (struct task *t = task_list; t && w < (int)n - 120; t = t->next) {
        if (is_idle(t))
            continue;
        char wc[24];
        if (t->state != TASK_SLEEPING)
            ksnprintf(wc, sizeof wc, "-");
        else if (t->wait_chan == &poll_chan)
            ksnprintf(wc, sizeof wc, "poll");
        else if (t->wait_chan == &sleep_chan)
            ksnprintf(wc, sizeof wc, "sleep");
        else
            ksnprintf(wc, sizeof wc, "%lx", (unsigned long)t->wait_chan);
        bool lx = t->personality == PERS_LINUX;
        int k = ksnprintf(buf + w, n - w, "%-4d %-4d %-5s %-3d %-16s %-12s %s%s%lx %s%s\n", t->pid, t->tgid,
                          st[t->state <= TASK_DEAD ? t->state : 0], t->state == TASK_RUNNING ? t->on_cpu : -1,
                          t->name, wc, lx ? lx_sys_name(t->last_sys) : "", lx ? " a1=" : "",
                          lx ? (unsigned long)t->last_a1 : 0, lx ? fd_kind(t, t->last_a1) : "",
                          t->wake_tick ? " timed" : "");
        if (k < 0)
            break;
        w += k;
    }
    return w < (int)n ? w : (int)n - 1;
}

void sched_tasks_publish(void)
{
    static char buf[24576];
    int w = sched_tasks_text(buf, sizeof buf);
    vfs_write_file("/proc/tasks", buf, (size_t)w);
}

void sleep_ms(uint64_t ms)
{
    uint64_t until = timer_ticks() + ms;
    while (timer_ticks() < until && !current->killed) {
        current->wake_tick = until;
        sleep_on(&sleep_chan);
    }
    current->wake_tick = 0;
}

struct task *task_find(int pid)
{
    for (struct task *t = task_list; t; t = t->next)
        if (t->pid == pid)
            return t;
    return NULL;
}

int task_count(void)
{
    int n = 0;
    for (struct task *t = task_list; t; t = t->next)
        if (!is_idle(t) && t->state != TASK_ZOMBIE)
            n++;
    return n;
}

/* Every CPU ends up here (the BSP from kmain, an AP from ap_main) holding the BKL. The lock is dropped for
 * `sti; hlt` and taken again before anything looks at scheduler state, so a wakeup on another CPU either
 * happened before our schedule() (we see the task) or after idle_flag was published (we get the IPI). */
void idle_loop(void)
{
    for (;;) {
        struct cpu *c = this_cpu();
        if (c->id == 0) {
            persist_tick();
            usb_deferred();             /* WP-233: xHCI hot plug and error recovery (BSP only) */
        }
        schedule();                     /* may run other tasks and come back here, possibly on the same CPU */
        c = this_cpu();
        uint64_t i0 = rdtsc(), q0 = c->id == 0 ? prof_irq_total() : 0;
        c->idle_flag = 1;
        c->idle_gen = __atomic_load_n(&sched_gen, __ATOMIC_ACQUIRE);   /* nothing runnable as of this generation */
        bkl_exit();
        for (;;) {
            sti();
            hlt();
            cli();
            /* WP-247: a CPU that woke from hlt without a reason (its own timer tick, a device interrupt the
             * BSP handled and finished, a spurious wake) goes back to sleep without touching the BKL. The
             * reasons to take it: a kick, a flagged reschedule, a READY task nobody was told about
             * (sched_gen moved), and on the BSP the idle chores (autosave due, xHCI work, owed tick work). */
            if (__atomic_load_n(&c->kicked, __ATOMIC_ACQUIRE) || need_resched ||
                __atomic_load_n(&sched_gen, __ATOMIC_ACQUIRE) != c->idle_gen)
                break;
            if (c->id == 0 && (tick_work_pending || persist_tick_due() || xhci_work_pending()))
                break;
        }
        bkl_enter(BKL_CTX_IDLE);
        c = this_cpu();
        c->idle_flag = 0;
        c->kicked = 0;
        if (c->id == 0 && tick_work_pending) {      /* WP-247: owed BSP tick work */
            __atomic_store_n(&tick_work_pending, 0, __ATOMIC_RELEASE);
            sched_tick(NULL);
        }
        if (c->id == 0) {
            uint64_t iw = rdtsc() - i0, iq = prof_irq_total() - q0;
            prof_idle(iw > iq ? iw - iq : 0);
        }
    }
}
