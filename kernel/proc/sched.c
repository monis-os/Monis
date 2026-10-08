/* Preemptive round-robin scheduler. The kernel itself is not preemptible:
 * it runs with interrupts disabled except in the idle loop and in user mode. */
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

static struct task idle_task;
/* WP-244: the scheduler globals that are per CPU live in struct cpu; the BSP is cpus[0]. */
#define need_resched (this_cpu()->need_resched)
#define slice_start  (this_cpu()->slice_start)
static uint64_t last_status;
static char sleep_chan;               /* wait channel for timed sleeps */
char poll_chan;                       /* wait channel of poll/select/epoll waiters (WP-203) */
static struct task *reap_pending;     /* a TASK_DEAD thread freed once we're off its kstack */

void sched_init(void)
{
    memset(&idle_task, 0, sizeof idle_task);
    idle_task.pid = 0;
    strlcpy(idle_task.name, "kernel", sizeof idle_task.name);
    idle_task.state = TASK_RUNNING;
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
    struct task *start = current->next ? current->next : task_list;
    struct task *t = start;
    do {
        if (t != &idle_task && t->state == TASK_READY)
            return t;
        t = t->next ? t->next : task_list;
    } while (t != start);
    if (current != &idle_task && current->state == TASK_RUNNING)
        return current;
    return &idle_task;
}

void schedule(void)
{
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

    if (prev->state == TASK_DEAD)
        reap_pending = prev;
    else if (prev->state == TASK_RUNNING)
        prev->state = TASK_READY;
    next->state = TASK_RUNNING;
    current = next;

    if (next->kstack)
        tss_set_rsp0((uint64_t)next->kstack + KSTACK_SIZE);
    /* Threads sharing a struct mm (CLONE_VM) never need a CR3 reload between
     * each other (WP-195). */
    if (next->mm != prev->mm) {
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
    context_switch(&prev->ksp, next->ksp);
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
            need_resched = true;
        }
    }
    if (current != &idle_task && now - slice_start >= TIME_SLICE_MS)
        need_resched = true;
    signal_itimer_tick(now);
    timerfd_tick(now);
    uint64_t p0 = rdtsc();
    gui_tick();
    uint64_t p1 = rdtsc();
    usb_poll();
    uint64_t p2 = rdtsc();
    net_poll();
    uint64_t p3 = rdtsc();
    audio_poll();
    uint64_t p4 = rdtsc();
    prof_tick_part(PT_GUI, p1 - p0);
    prof_tick_part(PT_USB, p2 - p1);
    prof_tick_part(PT_NET, p3 - p2);
    prof_tick_part(PT_AUDIO, p4 - p3);
    prof_sample(r);
    if (now - last_status >= 500) {
        last_status = now;
        tty_status_tick();
        smp_publish();                  /* WP-244: /proc/smp tick counters */
    }
    prof_tick_part(PT_TOTAL, rdtsc() - tick0);
}

/* Called on every return to user mode. */
void sched_user_return(struct regs *r)
{
    if (current->killed)
        task_exit(current->kill_code);
    usb_deferred();                     /* WP-233: xHCI hot plug and error recovery (no-op without work) */
    if (need_resched)
        schedule();
    if (current->killed)
        task_exit(current->kill_code);
    if (current->personality == PERS_LINUX)
        signal_deliver_pending(r);      /* WP-200: no-op unless something is pending */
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
            need_resched = true;
        }
    }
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
        if (t != &idle_task && t->state != TASK_ZOMBIE)
            n++;
    return n;
}

void idle_loop(void)
{
    for (;;) {
        persist_tick();
        usb_deferred();                 /* WP-233: xHCI hot plug and error recovery */
        uint64_t i0 = rdtsc(), q0 = prof_irq_total();
        sti();
        hlt();
        cli();
        uint64_t iw = rdtsc() - i0, iq = prof_irq_total() - q0;
        prof_idle(iw > iq ? iw - iq : 0);
        schedule();
    }
}
