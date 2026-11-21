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

/* WP-311: Per-CPU runqueues & O(1) scheduling */
void rq_init(int cpu_id)
{
    if (cpu_id < 0 || cpu_id >= MAX_CPUS)
        return;
    struct runqueue *rq = &cpus[cpu_id].rq;
    rq->lock.v = 0;
    rq->head = NULL;
    rq->tail = NULL;
    rq->count = 0;
    rq->enqueues = 0;
    rq->dequeues = 0;
    rq->steals_out = 0;
    rq->steals_in = 0;
}

static void rq_enqueue_locked(struct runqueue *rq, struct task *t, int cpu_id)
{
    if (!t || t->on_rq)
        return;
    t->rq_cpu = cpu_id;
    t->on_rq = 1;
    t->rq_next = NULL;
    t->rq_prev = rq->tail;
    if (rq->tail)
        rq->tail->rq_next = t;
    else
        rq->head = t;
    rq->tail = t;
    rq->count++;
    rq->enqueues++;
}

static struct task *rq_dequeue_locked(struct runqueue *rq)
{
    struct task *t = rq->head;
    if (!t)
        return NULL;
    rq->head = t->rq_next;
    if (rq->head)
        rq->head->rq_prev = NULL;
    else
        rq->tail = NULL;
    t->rq_next = NULL;
    t->rq_prev = NULL;
    t->on_rq = 0;
    t->rq_cpu = -1;
    if (rq->count > 0)
        rq->count--;
    rq->dequeues++;
    return t;
}

static void rq_remove_locked(struct runqueue *rq, struct task *t)
{
    if (!t || !t->on_rq)
        return;
    if (t->rq_prev)
        t->rq_prev->rq_next = t->rq_next;
    else
        rq->head = t->rq_next;
    if (t->rq_next)
        t->rq_next->rq_prev = t->rq_prev;
    else
        rq->tail = t->rq_prev;
    t->rq_next = NULL;
    t->rq_prev = NULL;
    t->on_rq = 0;
    t->rq_cpu = -1;
    if (rq->count > 0)
        rq->count--;
}

void rq_enqueue(int cpu_id, struct task *t)
{
    if (!t || is_idle(t) || t->on_rq)
        return;
    if (cpu_id < 0 || cpu_id >= ncpu_slots || !cpus[cpu_id].online)
        cpu_id = 0;
    struct runqueue *rq = &cpus[cpu_id].rq;
    uint64_t fl = spin_lock_irqsave(&rq->lock);
    rq_enqueue_locked(rq, t, cpu_id);
    spin_unlock_irqrestore(&rq->lock, fl);
}

void rq_remove(struct task *t)
{
    if (!t || !t->on_rq)
        return;
    int cpu_id = t->rq_cpu;
    if (cpu_id < 0 || cpu_id >= MAX_CPUS) {
        t->on_rq = 0;
        return;
    }
    struct runqueue *rq = &cpus[cpu_id].rq;
    uint64_t fl = spin_lock_irqsave(&rq->lock);
    rq_remove_locked(rq, t);
    spin_unlock_irqrestore(&rq->lock, fl);
}

struct task *rq_steal(int dst_cpu)
{
    if (ncpus_online < 2)
        return NULL;

    int best_cpu = -1;
    uint32_t max_count = 1; /* steal only if victim has >= 2 tasks */
    for (int i = 0; i < ncpu_slots; i++) {
        if (i == dst_cpu || !cpus[i].online)
            continue;
        uint32_t cnt = cpus[i].rq.count;
        if (cnt > max_count) {
            max_count = cnt;
            best_cpu = i;
        }
    }
    if (best_cpu < 0)
        return NULL;

    struct runqueue *src_rq = &cpus[best_cpu].rq;
    uint64_t fl;
    if (!spin_trylock_irqsave(&src_rq->lock, &fl))
        return NULL;

    struct task *stolen = NULL;
    for (struct task *curr = src_rq->tail; curr; curr = curr->rq_prev) {
        if ((curr->cpu_affinity & (1ULL << dst_cpu)) && (curr->on_cpu < 0)) {
            stolen = curr;
            break;
        }
    }
    if (stolen) {
        rq_remove_locked(src_rq, stolen);
        src_rq->steals_out++;
        cpus[dst_cpu].rq.steals_in++;
        cpus[dst_cpu].tasks_stolen++;
        __atomic_fetch_add(&st_work_steals, 1, __ATOMIC_RELAXED);
        stolen->last_cpu = dst_cpu;
    }
    spin_unlock_irqrestore(&src_rq->lock, fl);
    return stolen;
}

void sched_wake_task(struct task *t)
{
    if (!t || is_idle(t) || t->state == TASK_RUNNING || t->state == TASK_ZOMBIE || t->state == TASK_DEAD)
        return;
    t->state = TASK_READY;
    int target = (t->last_cpu >= 0 && t->last_cpu < ncpu_slots && cpus[t->last_cpu].online) ?
                 t->last_cpu : this_cpu()->id;
    if (!(t->cpu_affinity & (1ULL << target))) {
        for (int i = 0; i < ncpu_slots; i++) {
            if ((t->cpu_affinity & (1ULL << i)) && cpus[i].online) {
                target = i;
                break;
            }
        }
    }
    rq_enqueue(target, t);
    if (!sched_kick(t))
        sched_request();
}

int sched_setaffinity(int pid, size_t cpusetsize, const uint64_t *mask)
{
    if (!mask || cpusetsize == 0)
        return -EINVAL;
    struct task *t = (pid == 0) ? current : task_find(pid);
    if (!t)
        return -ESRCH;
    uint64_t new_mask = *mask;
    uint64_t online_mask = 0;
    for (int i = 0; i < ncpu_slots; i++)
        if (cpus[i].online)
            online_mask |= (1ULL << i);
    if (!(new_mask & online_mask))
        return -EINVAL;
    t->cpu_affinity = new_mask;

    if (t->state == TASK_READY && t->rq_cpu >= 0 && !(new_mask & (1ULL << t->rq_cpu))) {
        rq_remove(t);
        int target = -1;
        for (int i = 0; i < ncpu_slots; i++)
            if ((new_mask & (1ULL << i)) && cpus[i].online) {
                target = i;
                break;
            }
        if (target >= 0) {
            rq_enqueue(target, t);
            sched_kick(t);
        }
    }
    return 0;
}

int sched_getaffinity(int pid, size_t cpusetsize, uint64_t *mask)
{
    if (!mask || cpusetsize < sizeof(uint64_t))
        return -EINVAL;
    struct task *t = (pid == 0) ? current : task_find(pid);
    if (!t)
        return -ESRCH;
    uint64_t online_mask = 0;
    for (int i = 0; i < ncpu_slots; i++)
        if (cpus[i].online)
            online_mask |= (1ULL << i);
    *mask = t->cpu_affinity & online_mask;
    return sizeof(uint64_t);
}

void sched_init(void)
{
    memset(&idle_task, 0, sizeof idle_task);
    idle_task.pid = 0;
    strlcpy(idle_task.name, "kernel", sizeof idle_task.name);
    idle_task.state = TASK_RUNNING;
    idle_task.on_cpu = 0;
    idle_task.last_cpu = 0;
    idle_task.cpu_affinity = ~0ULL;
    memcpy(task_fpu(&idle_task), fpu_default_state, FPU_STATE_SIZE);
    this_cpu()->idle = &idle_task;
    current = &idle_task;
    task_list = &idle_task;

    for (int i = 0; i < MAX_CPUS; i++)
        rq_init(i);

    rcu_init();
}

void sched_request(void)
{
    need_resched = true;
}

static struct task *pick_next(void)
{
    struct cpu *c = this_cpu();
    struct runqueue *rq = &c->rq;

    /* 1. O(1) dequeue from local CPU runqueue */
    uint64_t fl = spin_lock_irqsave(&rq->lock);
    struct task *t = rq_dequeue_locked(rq);
    spin_unlock_irqrestore(&rq->lock, fl);
    if (t)
        return t;

    /* 2. Scalable work stealing from remote CPU */
    t = rq_steal(c->id);
    if (t)
        return t;

    /* 3. Idle */
    return c->idle;
}

void schedule(void)
{
    struct cpu *c = this_cpu();
    rcu_quiescent_state(c->id);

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

    if (prev->state == TASK_RUNNING) {
        prev->state = TASK_READY;
        if (!is_idle(prev)) {
            __atomic_fetch_add(&sched_gen, 1, __ATOMIC_RELEASE);   /* preempted: an idle CPU may take it */
            rq_enqueue(c->id, prev);
        }
    }

    struct task *next = pick_next();
    slice_start = timer_ticks();
    if (next == prev) {
        next->state = TASK_RUNNING;
        return;
    }
    c->sched_switches++;

    if (prev->state == TASK_DEAD)
        reap_pending = prev;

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
    fpu_save(task_fpu(prev));
    fpu_restore(task_fpu(next));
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
    rcu_read_lock();
    for (struct task *t = task_list; t; t = rcu_dereference(t->next)) {
        if (t->state == TASK_SLEEPING && t->wake_tick && t->wake_tick <= now) {
            t->wake_tick = 0;
            sched_wake_task(t);
        } else if (ncpus_online > 1 && !is_idle(t) && t->state == TASK_READY && t->on_cpu < 0) {
            /* proactive load spread - if a runnable task is waiting while an AP is idle, kick it */
            sched_kick(t);
        }
    }
    rcu_read_unlock();
    if (!is_idle(current) && now - slice_start >= TIME_SLICE_MS)
        need_resched = true;
    signal_itimer_tick(now);
    timerfd_tick(now);
    if (!kcompositor_task) {
        uint64_t p0 = rdtsc();
        gui_tick();
        uint64_t p1 = rdtsc();
        prof_tick_part(PT_GUI, p1 - p0);
    }
    uint64_t p1_sub = rdtsc();
    usb_poll();
    i2c_hid_poll();
    uint64_t p2 = rdtsc();
    net_poll();
    uint64_t p3 = rdtsc();
    audio_poll();
    uint64_t p4 = rdtsc();
    prof_tick_part(PT_USB, p2 - p1_sub);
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
        kthreads_publish();
    }
    prof_tick_part(PT_TOTAL, rdtsc() - tick0);
}

/* Called on every return to user mode. */
void sched_user_return(struct regs *r)
{
    rcu_quiescent_state(this_cpu()->id);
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
    rcu_read_lock();
    for (struct task *t = task_list; t && w < (int)n - 128; t = rcu_dereference(t->next)) {
        if (is_idle(t))
            continue;
        w += ksnprintf(buf + w, n - w, "%-4d %-4d %-16.16s %-6s %-6d %-8d %-16lx %-10lu %-10lu %lu %lx\n", t->pid, t->tgid, t->name,
                       t->state < 5 ? st[t->state] : "?", t->on_cpu, t->last_cpu, (unsigned long)(uintptr_t)t->wait_chan,
                       (unsigned long)t->wake_tick, (unsigned long)(t->blocked_cyc / 1000000), (unsigned long)t->last_sys,
                       (unsigned long)t->last_a1);
    }
    rcu_read_unlock();
    return w;
}

void sleep_on(void *chan)
{
    rq_remove(current);
    current->wait_chan = chan;
    current->state = TASK_SLEEPING;
    uint64_t b0 = rdtsc();
    schedule();
    current->blocked_cyc += rdtsc() - b0;
    current->wait_chan = NULL;
}

void wakeup(void *chan)
{
    rcu_read_lock();
    for (struct task *t = task_list; t; t = rcu_dereference(t->next)) {
        if (t->state == TASK_SLEEPING && (t->wait_chan == chan || t->wait_chan == &poll_chan)) {
            sched_wake_task(t);
        }
    }
    rcu_read_unlock();
}

void wakeup_exact(void *chan)
{
    rcu_read_lock();
    for (struct task *t = task_list; t; t = rcu_dereference(t->next)) {
        if (t->state == TASK_SLEEPING && t->wait_chan == chan) {
            sched_wake_task(t);
        }
    }
    rcu_read_unlock();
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
    rcu_read_lock();
    for (struct task *t = task_list; t && w < (int)n - 120; t = rcu_dereference(t->next)) {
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
    rcu_read_unlock();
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
    rcu_read_lock();
    for (struct task *t = task_list; t; t = rcu_dereference(t->next)) {
        if (t->pid == pid) {
            rcu_read_unlock();
            return t;
        }
    }
    rcu_read_unlock();
    return NULL;
}

int task_count(void)
{
    int n = 0;
    rcu_read_lock();
    for (struct task *t = task_list; t; t = rcu_dereference(t->next))
        if (!is_idle(t) && t->state != TASK_ZOMBIE && t->state != TASK_DEAD)
            n++;
    rcu_read_unlock();
    return n;
}

/* WP-313: list running kernel threads */
int kthreads_proc_text(char *buf, size_t n)
{
    int w = ksnprintf(buf, n, "pid  cpu state  name\n");
    static const char *const st[] = { "run", "ready", "sleep", "zomb", "dead" };
    rcu_read_lock();
    for (struct task *t = task_list; t && w < (int)n - 64; t = rcu_dereference(t->next)) {
        if (!t->mm && !is_idle(t)) {
            w += ksnprintf(buf + w, n - w, "%-4d %-3d %-6s %s\n",
                           t->pid, t->on_cpu,
                           t->state <= TASK_DEAD ? st[t->state] : "?",
                           t->name);
        }
    }
    rcu_read_unlock();
    return w;
}

void kthreads_publish(void)
{
    static char ktbuf[1024];
    int ktw = kthreads_proc_text(ktbuf, sizeof ktbuf);
    vfs_write_file("/proc/kthreads", ktbuf, (size_t)ktw);
}

/* Every CPU ends up here (the BSP from kmain, an AP from ap_main) holding the BKL. The lock is dropped for
 * `sti; hlt` and taken again before anything looks at scheduler state, so a wakeup on another CPU either
 * happened before our schedule() (we see the task) or after idle_flag was published (we get the IPI). */
void idle_loop(void)
{
    for (;;) {
        struct cpu *c = this_cpu();
        rcu_quiescent_state(c->id);
        if (c->id == 0) {
            persist_tick();
            usb_deferred();             /* WP-233: xHCI hot plug and error recovery (BSP only) */
        }
        schedule();                     /* may run other tasks and come back here, possibly on the same CPU */
        c = this_cpu();
        rcu_quiescent_state(c->id);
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
