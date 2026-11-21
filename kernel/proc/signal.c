/* POSIX/Linux signals for PERS_LINUX tasks (WP-200, M2 Stage 4). PERS_MONIS
 * tasks never reach any function here - proc_kill/tgkill/tkill and idt.c's
 * fault path keep using task->killed/kill_code exactly as before for them. */
#include "sched.h"
#include "mm.h"
#include "lib.h"
#include "../linux/linux_abi.h"
#include "monis/abi.h"

#define SIGBIT(sig) (1ULL << ((sig) - 1))

enum { A_TERM, A_CORE, A_IGN };

static int default_action(int sig)
{
    switch (sig) {
    case LINUX_SIGCHLD: case LINUX_SIGCONT:
    case LINUX_SIGSTOP:  /* stop is unimplemented; documented as ignore for now (WP-200) */
    case LINUX_SIGTSTP: case LINUX_SIGTTIN: case LINUX_SIGTTOU:
        return A_IGN;
    case LINUX_SIGQUIT: case LINUX_SIGILL: case LINUX_SIGABRT: case LINUX_SIGFPE:
    case LINUX_SIGSEGV: case LINUX_SIGBUS: case LINUX_SIGTRAP:
        return A_CORE;
    default:
        return A_TERM;
    }
}

struct sighand *sighand_new(void)
{
    struct sighand *sh = kzalloc(sizeof *sh);
    if (sh)
        sh->users = 1;
    return sh;
}

void sighand_ref(struct sighand *sh)
{
    if (sh)
        sh->users++;
}

void sighand_unref(struct sighand *sh)
{
    if (sh && --sh->users == 0)
        kfree(sh);
}

/* True if generating `sig` right now would be a no-op under `sh`'s current
 * disposition for it - such signals are dropped at generation time, exactly
 * like real Linux, so they never spuriously wake a sleeper or interrupt a
 * syscall. SIGKILL/SIGSTOP are never dropped. */
static bool would_drop(struct sighand *sh, int sig)
{
    if (sig == LINUX_SIGKILL || sig == LINUX_SIGSTOP)
        return false;
    uint64_t h = sh->action[sig].handler;
    if (h == LINUX_SIG_IGN)
        return true;
    return h == LINUX_SIG_DFL && default_action(sig) == A_IGN;
}

static void store_info(struct minimal_siginfo *dst, const struct minimal_siginfo *si)
{
    if (si)
        *dst = *si;
    else
        memset(dst, 0, sizeof *dst);
}

void signal_send_thread(struct task *t, int sig, const struct minimal_siginfo *si)
{
    if (sig < 1 || sig > NSIG || !t || !t->sighand)
        return;
    if (would_drop(t->sighand, sig))
        return;
    t->sig_pending |= SIGBIT(sig);
    store_info(&t->sig_info[sig], si);
    if (t->state == TASK_SLEEPING)
        sched_wake_task(t);
    sched_request();
}

/* kill(pid, sig): process-directed, delivered to whichever thread of the
 * group next returns to user mode (the pending bit lives on the shared
 * sighand, not on any one thread). */
void signal_send_process(int tgid, int sig, const struct minimal_siginfo *si)
{
    if (sig < 1 || sig > NSIG)
        return;
    struct sighand *sh = NULL;
    for (struct task *t = task_list; t; t = t->next) {
        if (t->tgid == tgid && t->sighand && t->state != TASK_ZOMBIE && t->state != TASK_DEAD) {
            sh = t->sighand;
            break;
        }
    }
    if (!sh || would_drop(sh, sig))
        return;
    sh->pending |= SIGBIT(sig);
    store_info(&sh->info[sig], si);
    for (struct task *t = task_list; t; t = t->next) {
        if (t->tgid == tgid && t->sighand == sh) {
            if (t->state == TASK_SLEEPING)
                sched_wake_task(t);
        }
    }
    sched_request();
}

void signal_send_group(int pgid, int sig, const struct minimal_siginfo *si)
{
    for (struct task *t = task_list; t; t = t->next)
        if (t->pgid == pgid && t->pid > 1 && t->state != TASK_ZOMBIE && t->personality == PERS_LINUX)
            signal_send_process(t->tgid, sig, si);
}

bool signal_deliverable(struct task *t)
{
    if (!t->sighand)
        return false;
    uint64_t deliverable = (t->sig_pending | t->sighand->pending) & ~t->sig_blocked;
    return deliverable != 0;
}

/* Picks (and consumes) the lowest-numbered unblocked pending signal: this
 * thread's own pending set first, then the process-shared one. */
static int pick_signal(struct task *t, struct minimal_siginfo *out, struct k_sigaction **ka_out)
{
    uint64_t blocked = t->sig_blocked;
    uint64_t td = t->sig_pending & ~blocked;
    uint64_t pd = t->sighand->pending & ~blocked;
    for (int sig = 1; sig <= NSIG; sig++) {
        uint64_t bit = SIGBIT(sig);
        if (td & bit) {
            *out = t->sig_info[sig];
            t->sig_pending &= ~bit;
            *ka_out = &t->sighand->action[sig];
            return sig;
        }
        if (pd & bit) {
            *out = t->sighand->info[sig];
            t->sighand->pending &= ~bit;
            *ka_out = &t->sighand->action[sig];
            return sig;
        }
    }
    return 0;
}

static void linux_siginfo_fill(struct linux_siginfo *info, int sig, const struct minimal_siginfo *si)
{
    memset(info, 0, sizeof *info);
    info->si_signo = sig;
    info->si_code = si->code;
    if (sig == LINUX_SIGCHLD) {
        info->sigchld.si_pid = si->pid;
        info->sigchld.si_status = si->status;
    } else if (sig == LINUX_SIGSEGV || sig == LINUX_SIGBUS || sig == LINUX_SIGILL || sig == LINUX_SIGFPE) {
        info->sigfault.si_addr = si->addr;
    }
}

/* Builds a Linux x86_64 rt_sigframe on the user (or altstack) stack and
 * diverts `r` to run the handler; rt_sigreturn (below) undoes this.
 *
 * `in_syscall`: this signal is interrupting a syscall that is still blocked
 * in the kernel (signal_check_interrupt_ret(), not the ordinary return-to-
 * user path). With SA_RESTART, real Linux transparently restarts such a
 * syscall by rewinding rip 2 bytes - back onto the `syscall`/`int 0x80`
 * opcode itself (both exactly 2 bytes) - before entering the handler, so
 * that rt_sigreturn's resume address re-executes the whole syscall with its
 * original arguments (still sitting in rdi/rsi/rdx/r10/r8/r9/rax, since nothing
 * here has touched them yet). Without SA_RESTART, rip stays at the real
 * post-syscall return address and rax is `ret_if_interrupted` - the value the
 * blocked syscall is about to return - snapshotted now because that's the
 * only value rt_sigreturn will ever restore into rax. */
static void deliver_to_handler(struct task *t, struct regs *r, int sig, struct k_sigaction *ka,
                                const struct minimal_siginfo *si, bool in_syscall,
                                bool allow_restart, int64_t ret_if_interrupted)
{
    bool restart = in_syscall && allow_restart && (ka->flags & LINUX_SA_RESTART);
    if (in_syscall && !restart)
        r->rax = (uint64_t)ret_if_interrupted;
    uint64_t sp;
    bool use_altstack = (ka->flags & LINUX_SA_ONSTACK) && t->sigaltstack_size &&
                         !(t->sigaltstack_flags & LINUX_SS_DISABLE) && !t->on_sigaltstack;
    sp = use_altstack ? t->sigaltstack_sp + t->sigaltstack_size : r->rsp - 128 /* red zone */;
    sp -= sizeof(struct linux_rt_sigframe);
    sp = ALIGN_DOWN(sp, 16) - 8;   /* rsp 16-aligned minus 8 at handler entry */

    if (!vmm_user_ok(t->mm->pml4, sp, sizeof(struct linux_rt_sigframe), true)) {
        task_exit_signaled(LINUX_SIGSEGV, true);
        return;
    }
    struct linux_rt_sigframe *f = (struct linux_rt_sigframe *)sp;
    memset(f, 0, sizeof *f);
    f->pretcode = ka->restorer;
    linux_siginfo_fill(&f->info, sig, si);

    struct linux_ucontext *uc = &f->uc;
    uc->uc_flags = 0;
    uc->uc_link = 0;
    uc->uc_stack.ss_sp = t->sigaltstack_sp;
    uc->uc_stack.ss_flags = t->on_sigaltstack ? LINUX_SS_ONSTACK :
                             (t->sigaltstack_size ? 0 : LINUX_SS_DISABLE);
    uc->uc_stack.ss_size = t->sigaltstack_size;
    uc->uc_sigmask = t->sig_blocked;

    struct linux_sigcontext *mc = &uc->uc_mcontext;
    mc->r8 = r->r8;   mc->r9 = r->r9;   mc->r10 = r->r10; mc->r11 = r->r11;
    mc->r12 = r->r12; mc->r13 = r->r13; mc->r14 = r->r14; mc->r15 = r->r15;
    mc->rdi = r->rdi; mc->rsi = r->rsi; mc->rbp = r->rbp; mc->rbx = r->rbx;
    mc->rdx = r->rdx; mc->rax = r->rax; mc->rcx = r->rcx; mc->rsp = r->rsp;
    mc->rip = r->rip; mc->eflags = r->rflags;
    mc->cs = (uint16_t)r->cs; mc->ss_pad = (uint16_t)r->ss;
    mc->err = r->err; mc->trapno = r->int_no; mc->oldmask = t->sig_blocked;
    mc->cr2 = si->addr;
    fpu_save(task_fpu(t));
    memcpy(f->fpstate, task_fpu(t), FPU_STATE_SIZE);
    mc->fpstate = (uint64_t)f->fpstate;

    if (use_altstack)
        t->on_sigaltstack = true;
    if (restart)
        mc->rip = r->rip - 2;   /* rewind onto the syscall opcode; mc->rax keeps the syscall number */

    uint64_t newblocked = t->sig_blocked | ka->mask;
    if (!(ka->flags & LINUX_SA_NODEFER))
        newblocked |= SIGBIT(sig);
    newblocked &= ~(SIGBIT(LINUX_SIGKILL) | SIGBIT(LINUX_SIGSTOP));
    t->sig_blocked = newblocked;

    if (ka->flags & LINUX_SA_RESETHAND) {
        ka->handler = LINUX_SIG_DFL;
        ka->flags &= ~(uint64_t)LINUX_SA_RESETHAND;
    }

    r->rdi = (uint64_t)sig;
    r->rsi = (uint64_t)&f->info;
    r->rdx = (uint64_t)&f->uc;
    r->rip = ka->handler;
    r->rsp = sp;
    r->cs = USER_CS;
    r->ss = USER_DS;
    r->rflags &= ~(1ULL << 8);   /* TF off entering the handler */
}

static void deliver_pending_common(struct regs *r, bool in_syscall, bool allow_restart, int64_t ret_if_interrupted)
{
    struct task *t = current;
    if (!t->sighand)
        return;
    for (;;) {
        struct minimal_siginfo si;
        struct k_sigaction *ka;
        int sig = pick_signal(t, &si, &ka);
        if (!sig)
            return;
        if (ka->handler == LINUX_SIG_IGN)
            continue;                              /* shouldn't happen (dropped at generation); be safe */
        if (ka->handler == LINUX_SIG_DFL) {
            int act = default_action(sig);
            if (act == A_IGN)
                continue;
            task_exit_signaled(sig, act == A_CORE); /* NORETURN */
        }
        deliver_to_handler(t, r, sig, ka, &si, in_syscall, allow_restart, ret_if_interrupted);
        return;
    }
}

/* Called on every return to user mode for a PERS_LINUX task (sched.c). */
void signal_deliver_pending(struct regs *r)
{
    deliver_pending_common(r, false, false, 0);
}

/* For blocking syscalls: delivers (or terminates on) the next pending signal
 * right now rather than waiting for the eventual return-to-user. The caller
 * always simply returns `ret_if_interrupted` (or its own equivalent, e.g. a
 * partial byte count) once this returns true - what actually happens on
 * resume (a plain -EINTR/short count, or a transparent SA_RESTART restart of
 * the whole syscall) is entirely decided inside deliver_to_handler() via the
 * rt_sigframe it built, not by anything the caller does differently.
 *
 * `allow_restart` = false forces -EINTR/`ret_if_interrupted` even if the
 * signal's handler has SA_RESTART: real Linux never auto-restarts pause(2),
 * nanosleep(2) (which reports the remaining time instead) or futex(2)
 * FUTEX_WAIT (signal(7)), unlike read/write/wait4 on the default variant.
 *
 * Returns false if nothing was pending (caller keeps blocking as normal). */
bool signal_check_interrupt_ret2(int64_t ret_if_interrupted, bool allow_restart)
{
    struct task *t = current;
    if (t->personality != PERS_LINUX || !signal_deliverable(t))
        return false;
    deliver_pending_common(t->tf, true, allow_restart, ret_if_interrupted);  /* NORETURN if the action terminates */
    return true;
}

bool signal_check_interrupt_ret(int64_t ret_if_interrupted)
{
    return signal_check_interrupt_ret2(ret_if_interrupted, true);
}

bool signal_check_interrupt(void)
{
    return signal_check_interrupt_ret2(-EINTR, true);
}

int sys_rt_sigaction(int sig, uint64_t act, uint64_t oact, uint64_t sigsetsize)
{
    if (sig < 1 || sig > NSIG || sigsetsize != 8)
        return -EINVAL;
    if (sig == LINUX_SIGKILL || sig == LINUX_SIGSTOP)
        return -EINVAL;
    struct sighand *sh = current->sighand;
    if (oact && vmm_user_ok(current->mm->pml4, oact, sizeof(struct linux_sigaction), true)) {
        struct linux_sigaction old = {
            sh->action[sig].handler, sh->action[sig].flags,
            sh->action[sig].restorer, sh->action[sig].mask,
        };
        memcpy((void *)oact, &old, sizeof old);
    }
    if (act) {
        if (!vmm_user_ok(current->mm->pml4, act, sizeof(struct linux_sigaction), false))
            return -EFAULT;
        struct linux_sigaction na = *(struct linux_sigaction *)act;
        sh->action[sig].handler = na.sa_handler;
        sh->action[sig].flags = na.sa_flags;
        sh->action[sig].restorer = na.sa_restorer;
        sh->action[sig].mask = na.sa_mask;
        if (na.sa_handler == LINUX_SIG_IGN) {
            /* Installing SIG_IGN drops any already-pending instance, matching
             * generation-time dropping above. */
            current->sig_pending &= ~SIGBIT(sig);
            sh->pending &= ~SIGBIT(sig);
        }
    }
    return 0;
}

int sys_rt_sigprocmask(int how, uint64_t set, uint64_t oset, uint64_t sigsetsize)
{
    if (sigsetsize != 8)
        return -EINVAL;
    if (oset && vmm_user_ok(current->mm->pml4, oset, 8, true))
        *(uint64_t *)oset = current->sig_blocked;
    if (!set)
        return 0;
    if (!vmm_user_ok(current->mm->pml4, set, 8, false))
        return -EFAULT;
    uint64_t s = *(uint64_t *)set;
    switch (how) {
    case LINUX_SIG_BLOCK:   current->sig_blocked |= s; break;
    case LINUX_SIG_UNBLOCK: current->sig_blocked &= ~s; break;
    case LINUX_SIG_SETMASK: current->sig_blocked = s; break;
    default: return -EINVAL;
    }
    current->sig_blocked &= ~(SIGBIT(LINUX_SIGKILL) | SIGBIT(LINUX_SIGSTOP));
    return 0;
}

int sys_rt_sigpending(uint64_t set, uint64_t sigsetsize)
{
    if (sigsetsize != 8)
        return -EINVAL;
    if (!vmm_user_ok(current->mm->pml4, set, 8, true))
        return -EFAULT;
    *(uint64_t *)set = current->sig_pending | current->sighand->pending;
    return 0;
}

/* rt_sigsuspend(2): replace the mask, sleep until a signal is delivered
 * (handled or default-acted), then restore the mask - always returns -EINTR
 * to the caller once (real Linux semantics: this call never "succeeds"). */
int sys_rt_sigsuspend(uint64_t set, uint64_t sigsetsize)
{
    if (sigsetsize != 8 || !vmm_user_ok(current->mm->pml4, set, 8, false))
        return sigsetsize != 8 ? -EINVAL : -EFAULT;
    uint64_t saved = current->sig_blocked;
    current->sig_blocked = (*(uint64_t *)set) & ~(SIGBIT(LINUX_SIGKILL) | SIGBIT(LINUX_SIGSTOP));
    while (!signal_deliverable(current)) {
        current->wait_chan = current;
        current->state = TASK_SLEEPING;
        schedule();
        current->wait_chan = NULL;
    }
    /* sigsuspend(2) never auto-restarts, even for an SA_RESTART handler
     * (there is nothing sensible to "restart" - the whole point of the call
     * is to be interrupted): stages the handler frame (or terminates), and
     * is NORETURN on the terminating path. */
    signal_check_interrupt_ret2(-EINTR, false);
    current->sig_blocked = saved;
    return -EINTR;
}

/* rt_sigtimedwait(2): basic - waits (with an optional timeout) for one of the
 * signals in `set` to be pending, consumes it without invoking its handler,
 * and reports it through `info`. */
int sys_rt_sigtimedwait(uint64_t set, uint64_t info, uint64_t timeout, uint64_t sigsetsize)
{
    if (sigsetsize != 8 || !vmm_user_ok(current->mm->pml4, set, 8, false))
        return sigsetsize != 8 ? -EINVAL : -EFAULT;
    uint64_t wanted = *(uint64_t *)set;
    uint64_t deadline = 0;
    bool has_to = false;
    if (timeout) {
        if (!vmm_user_ok(current->mm->pml4, timeout, sizeof(struct linux_timespec), false))
            return -EFAULT;
        struct linux_timespec ts = *(struct linux_timespec *)timeout;
        deadline = timer_ticks() + (uint64_t)ts.tv_sec * 1000 + (uint64_t)ts.tv_nsec / 1000000;
        has_to = true;
    }
    for (;;) {
        uint64_t hit = (current->sig_pending | current->sighand->pending) & wanted;
        if (hit) {
            int sig = 1;
            while (!((hit >> (sig - 1)) & 1))
                sig++;
            struct minimal_siginfo si = (current->sig_pending & SIGBIT(sig)) ?
                                         current->sig_info[sig] : current->sighand->info[sig];
            current->sig_pending &= ~SIGBIT(sig);
            current->sighand->pending &= ~SIGBIT(sig);
            if (info && vmm_user_ok(current->mm->pml4, info, sizeof(struct linux_siginfo), true))
                linux_siginfo_fill((struct linux_siginfo *)info, sig, &si);
            return sig;
        }
        if (has_to && timer_ticks() >= deadline)
            return -EAGAIN;
        if (current->killed)
            return -EINTR;
        current->wake_tick = has_to ? (deadline ? deadline : 1) : 0;
        sleep_on(current);
        current->wake_tick = 0;
    }
}

int sys_sigaltstack(uint64_t ss, uint64_t oss)
{
    if (oss && vmm_user_ok(current->mm->pml4, oss, sizeof(struct linux_stack_t), true)) {
        struct linux_stack_t old = {
            current->sigaltstack_sp,
            (int32_t)(current->on_sigaltstack ? LINUX_SS_ONSTACK : current->sigaltstack_flags),
            current->sigaltstack_size,
        };
        memcpy((void *)oss, &old, sizeof old);
    }
    if (!ss)
        return 0;
    if (current->on_sigaltstack)
        return -EPERM;
    if (!vmm_user_ok(current->mm->pml4, ss, sizeof(struct linux_stack_t), false))
        return -EFAULT;
    struct linux_stack_t s = *(struct linux_stack_t *)ss;
    if (s.ss_flags == LINUX_SS_DISABLE) {
        current->sigaltstack_size = 0;
        current->sigaltstack_flags = LINUX_SS_DISABLE;
        return 0;
    }
    if (s.ss_flags != 0)
        return -EINVAL;
    if (s.ss_size < 2048 /* MINSIGSTKSZ, generous */)
        return -ENOMEM;
    current->sigaltstack_sp = s.ss_sp;
    current->sigaltstack_size = s.ss_size;
    current->sigaltstack_flags = 0;
    return 0;
}

/* rt_sigreturn(2): rebuilds `r` from the rt_sigframe the handler is
 * returning out of. The frame's low qword (pretcode) is what the handler's
 * own 'ret' popped into rip=sa_restorer, landing rsp just past it - i.e. at
 * &frame->info, which offsetof() below recovers from the post-'ret' rsp. */
int64_t sys_rt_sigreturn(struct regs *r)
{
    struct task *t = current;
    struct linux_rt_sigframe *f = (struct linux_rt_sigframe *)
        (r->rsp - __builtin_offsetof(struct linux_rt_sigframe, info));
    if (!vmm_user_ok(t->mm->pml4, (uint64_t)f, sizeof *f, false))
        task_exit_signaled(LINUX_SIGSEGV, true);

    struct linux_sigcontext *mc = &f->uc.uc_mcontext;
    /* Validate cs/ss so forged/corrupted frame contents can't elevate
     * privilege through iretq; everything else is free-form user state. */
    if (mc->cs != USER_CS || mc->ss_pad != USER_DS)
        task_exit_signaled(LINUX_SIGSEGV, true);

    r->r8 = mc->r8;   r->r9 = mc->r9;   r->r10 = mc->r10; r->r11 = mc->r11;
    r->r12 = mc->r12; r->r13 = mc->r13; r->r14 = mc->r14; r->r15 = mc->r15;
    r->rdi = mc->rdi; r->rsi = mc->rsi; r->rbp = mc->rbp; r->rbx = mc->rbx;
    r->rdx = mc->rdx; r->rax = mc->rax; r->rcx = mc->rcx; r->rsp = mc->rsp;
    r->rip = mc->rip;
    r->rflags = (mc->eflags & 0x3C7FD7ULL) | 0x202ULL;   /* keep safe bits; force IF=1 */
    r->cs = USER_CS;
    r->ss = USER_DS;

    t->sig_blocked = f->uc.uc_sigmask & ~(SIGBIT(LINUX_SIGKILL) | SIGBIT(LINUX_SIGSTOP));
    t->on_sigaltstack = false;
    memcpy(task_fpu(t), f->fpstate, FPU_STATE_SIZE);
    if (cpu.xsave) {
        /* Sanitize XSAVE header so malformed user frames cannot #GP on xrstor64 */
        uint64_t *xh = (uint64_t *)(task_fpu(t) + 512);
        xh[0] &= 7ULL;
        xh[1] = 0;
        memset(task_fpu(t) + 528, 0, 48);
    }
    fpu_restore(task_fpu(t));
    return (int64_t)r->rax;
}

int sys_alarm(unsigned sec)
{
    uint64_t now = timer_ticks();
    uint64_t old = current->itimer_real_deadline;
    unsigned remaining = (old && old > now) ? (unsigned)((old - now + 999) / 1000) : 0;
    current->itimer_real_deadline = sec ? now + (uint64_t)sec * 1000 : 0;
    current->itimer_real_interval_ms = 0;
    return (int)remaining;
}

int sys_setitimer(int which, uint64_t newv, uint64_t oldv)
{
    if (which != LINUX_ITIMER_REAL)
        return -EINVAL;
    uint64_t now = timer_ticks();
    if (oldv && vmm_user_ok(current->mm->pml4, oldv, sizeof(struct linux_itimerval), true)) {
        uint64_t old = current->itimer_real_deadline;
        int64_t rem_ms = (old && old > now) ? (int64_t)(old - now) : 0;
        struct linux_itimerval o = {
            { 0, (int64_t)current->itimer_real_interval_ms * 1000 },
            { rem_ms / 1000, (rem_ms % 1000) * 1000 },
        };
        memcpy((void *)oldv, &o, sizeof o);
    }
    if (!newv)
        return 0;
    if (!vmm_user_ok(current->mm->pml4, newv, sizeof(struct linux_itimerval), false))
        return -EFAULT;
    struct linux_itimerval v = *(struct linux_itimerval *)newv;
    uint64_t value_ms = (uint64_t)v.it_value.tv_sec * 1000 + (uint64_t)v.it_value.tv_usec / 1000;
    current->itimer_real_interval_ms = (uint64_t)v.it_interval.tv_sec * 1000 +
                                        (uint64_t)v.it_interval.tv_usec / 1000;
    current->itimer_real_deadline = value_ms ? now + value_ms : 0;
    return 0;
}

int sys_getitimer(int which, uint64_t curv)
{
    if (which != LINUX_ITIMER_REAL)
        return -EINVAL;
    if (!vmm_user_ok(current->mm->pml4, curv, sizeof(struct linux_itimerval), true))
        return -EFAULT;
    uint64_t now = timer_ticks(), old = current->itimer_real_deadline;
    int64_t rem_ms = (old && old > now) ? (int64_t)(old - now) : 0;
    struct linux_itimerval o = {
        { 0, (int64_t)current->itimer_real_interval_ms * 1000 },
        { rem_ms / 1000, (rem_ms % 1000) * 1000 },
    };
    memcpy((void *)curv, &o, sizeof o);
    return 0;
}

/* Called from sched_tick() for every PERS_LINUX task once per timer tick. */
void signal_itimer_tick(uint64_t now_ms)
{
    for (struct task *t = task_list; t; t = t->next) {
        if (t->personality != PERS_LINUX || !t->itimer_real_deadline)
            continue;
        if (now_ms >= t->itimer_real_deadline) {
            t->itimer_real_deadline = t->itimer_real_interval_ms ?
                                       now_ms + t->itimer_real_interval_ms : 0;
            signal_send_thread(t, LINUX_SIGALRM, NULL);
        }
    }
}
