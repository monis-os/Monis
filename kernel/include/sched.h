#pragma once
#include "types.h"
#include "arch.h"
#include "smp.h"
#include "rcu.h"

#define KSTACK_SIZE      (16 * 1024)
#define MAX_FDS          256
#define TIME_SLICE_MS    10
#define USER_STACK_TOP   0x00007FFFFFFF0000ULL
#define USER_STACK_SIZE  (256 * 1024ULL)          /* eagerly pre-faulted top of the stack VMA */
#define USER_STACK_VMA_SIZE (8ULL * 1024 * 1024)  /* full VMA_STACK reservation (WP-193) */

enum task_state { TASK_RUNNING, TASK_READY, TASK_SLEEPING, TASK_ZOMBIE, TASK_DEAD };
/* TASK_DEAD: a non-leader thread that called exit(2) (WP-195). Never visible
 * to wait4 (proc_waitpid only considers pid==tgid); it self-reaps via
 * schedule()'s reap_pending once it is safely off its own kernel stack. */

#define PERS_MONIS   0   /* native Monis ABI: int 0x80, kernel/include/monis/abi.h */
#define PERS_LINUX   1   /* Linux-compatible ABI, dispatched to linux_syscall()    */
#define PERS_WINDOWS 2   /* Windows PE32+ x64 ABI, dispatched to wcl_syscall()     */

struct file;
struct inode;
struct tty;
struct vma;
struct mm;

/* ---- signals (WP-200, Stage 4) ---- */
#define NSIG 64

struct k_sigaction {
    uint64_t handler;      /* 0 = SIG_DFL, 1 = SIG_IGN, else a user address */
    uint64_t flags;
    uint64_t restorer;
    uint64_t mask;
};

/* Just enough of siginfo_t to rebuild the Linux ABI struct at delivery time. */
struct minimal_siginfo {
    int code;
    int pid;                 /* SIGCHLD: the child's pid */
    int status;               /* SIGCHLD: wait-status word of the child */
    uint64_t addr;            /* SIGSEGV/SIGBUS/SIGILL/SIGFPE: faulting address */
};

/* Handlers + process-directed pending signals, shared by a thread group
 * (CLONE_SIGHAND is required together with CLONE_THREAD - see proc_clone). */
struct sighand {
    struct k_sigaction action[NSIG + 1];    /* index 1..NSIG used */
    struct minimal_siginfo info[NSIG + 1];
    uint64_t pending;
    int users;
};

/* Shared-by-refcount fd table (CLONE_FILES) and cwd/umask (CLONE_FS), WP-195. */
struct files {
    struct file *fds[MAX_FDS];
    uint8_t cloexec[MAX_FDS / 8]; /* bit i set => fds[i] closes on execve (Linux personality) */
    int users;
    spinlock_t lock;              /* WP-310: protects fds[] for lock-free fd lookups */
};

static inline bool fd_get_cloexec(const struct files *f, uint64_t fd) { return (f->cloexec[fd >> 3] >> (fd & 7)) & 1; }
static inline void fd_set_cloexec(struct files *f, uint64_t fd, bool on)
{
    if (on) f->cloexec[fd >> 3] |= (uint8_t)(1u << (fd & 7));
    else    f->cloexec[fd >> 3] &= (uint8_t)~(1u << (fd & 7));
}
extern char poll_chan;           /* pollers sleep here; wakeup(any) also wakes them (WP-203) */

struct fs_info {
    struct inode *cwd;
    uint32_t umask;              /* Linux personality umask(); Monis tasks don't use it */
    int users;
};

int tasks_text(char *buf, size_t n);          /* WP-252: /proc/tasks, hang dump */

struct task {
    uint8_t fpu_raw[FPU_STATE_SIZE + 64];            /* 64-byte aligned XSAVE/FXSAVE area via task_fpu() */
    int pid, ppid, pgid;
    int tgid;                    /* pid of the thread-group leader; == pid outside clone(CLONE_THREAD) */
    enum task_state state;
    char name[32];
    struct mm *mm;               /* address space, shared by the thread group; NULL = kernel-only */
    uint8_t *kstack;            /* KSTACK_SIZE bytes, NULL for the idle task */
    uint64_t ksp;               /* saved kernel rsp while switched out */
    struct regs *tf;            /* user trap frame at the top of kstack */
    struct files *files;         /* fd table, refcounted (CLONE_FILES); NULL for the idle task */
    struct fs_info *fs;          /* cwd/umask, refcounted (CLONE_FS); NULL for the idle task */
    struct tty *tty;                /* controlling terminal */
    void *wait_chan;
    uint64_t wake_tick;
    uint64_t last_sys, last_a1, last_a2, last_a3;   /* last Linux syscall (debug: dumped by ps) */
    uint64_t gs_base;           /* GS base (user; RLBox/wasm "segue"), swapped on context switch */
    uint64_t fs_base;           /* FS segment base (user TLS), swapped on context switch */
    uint64_t clear_child_tid;   /* set_tid_address()/CLONE_CHILD_CLEARTID; 0 = none (WP-195) */
    int personality;            /* PERS_MONIS / PERS_LINUX, from the ELF PT_NOTE; kept by fork */
    int exit_code;
    bool killed;
    int kill_code;
    bool exit_signaled;          /* WP-200: exit_code holds sig|0x80(core), not a raw status */
    uint64_t cpu_ticks;
    uint64_t blocked_cyc;        /* WP-242: TSC cycles spent sleeping (profiler accounting) */
    uint64_t start_tick;

    /* ---- signals (WP-200, Stage 4), PERS_LINUX only ---- */
    struct sighand *sighand;     /* refcounted, shared by CLONE_SIGHAND (== CLONE_THREAD here) */
    uint64_t sig_blocked;        /* this thread's blocked mask */
    uint64_t sig_pending;        /* this thread's own pending signals (tgkill/tkill/faults) */
    struct minimal_siginfo sig_info[NSIG + 1];
    uint64_t sigaltstack_sp;
    uint64_t sigaltstack_size;
    uint32_t sigaltstack_flags;  /* LINUX_SS_DISABLE, or 0 */
    bool on_sigaltstack;
    uint64_t itimer_real_deadline; /* ITIMER_REAL, absolute ms tick; 0 = disarmed */
    uint64_t itimer_real_interval_ms;
    char exe[256];               /* path of the executable (readlink /proc/self/exe) */

    int on_cpu;                  /* WP-246: CPU running this task, -1 when none */
    int last_cpu;                /* CPU it ran on last (scheduler affinity hint), -1 = none yet */
    uint32_t bkl_depth;          /* BKL nesting while switched out; the running value lives in struct cpu */

    /* WP-311: Per-CPU runqueues & O(1) scheduling */
    struct task *rq_next;
    struct task *rq_prev;
    int rq_cpu;                  /* CPU runqueue it is enqueued on, -1 when none */
    uint32_t on_rq;              /* 1 when enqueued in a runqueue */
    uint64_t cpu_affinity;       /* bitmask of allowed CPUs (~0ULL = any) */

    /* WP-312: Read-Copy-Update (RCU) */
    struct rcu_head rcu;

    struct task *next;
};

static inline uint8_t *task_fpu(struct task *t)
{
    return (uint8_t *)(((uintptr_t)t->fpu_raw + 63ULL) & ~63ULL);
}

/* files.c: shared-by-refcount fd table (struct files, CLONE_FILES) and
 * cwd/umask (struct fs_info, CLONE_FS). fork() always copies (files_fork/
 * fs_fork); clone(CLONE_FILES|CLONE_FS) instead bumps the refcount (files_ref/
 * fs_ref) so both tasks share the same struct (WP-195). */
struct files *files_new(void);
struct files *files_fork(struct files *src);
void files_ref(struct files *f);
void files_unref(struct files *f);      /* closes every fd and frees it once users hits 0 */

struct fs_info *fs_new(struct inode *cwd);
struct fs_info *fs_fork(struct fs_info *src);
void fs_ref(struct fs_info *f);
void fs_unref(struct fs_info *f);

/* WP-244: `current` is per CPU (struct cpu.cur, reached through GS). */
#define current (this_cpu()->cur)
extern struct task *task_list;

/* sched.c */
void sched_init(void);
void schedule(void);
void sched_tick(struct regs *r);
void sched_tick_ap(void);        /* LAPIC timer on an AP (WP-246) */
void sched_user_return(struct regs *r);
void sched_request(void);
void sleep_on(void *chan);
int sched_tasks_text(char *buf, size_t n);   /* WP-283: /proc/tasks text */
void sched_tasks_publish(void);
void wakeup(void *chan);
void wakeup_exact(void *chan);
void sleep_ms(uint64_t ms);
struct task *task_find(int pid);
int task_count(void);
NORETURN void idle_loop(void);

/* WP-311: Per-CPU runqueues & O(1) scheduling */
void rq_init(int cpu_id);
void rq_enqueue(int cpu_id, struct task *t);
void rq_remove(struct task *t);
struct task *rq_steal(int dst_cpu);
void sched_wake_task(struct task *t);
int  sched_setaffinity(int pid, size_t cpusetsize, const uint64_t *mask);
int  sched_getaffinity(int pid, size_t cpusetsize, uint64_t *mask);

/* WP-313: Preemptible kernel threads */
struct task *kthread_create(int (*threadfn)(void *data), void *data, const char *name);
void kthread_first_run(void);
int  kthreads_proc_text(char *buf, size_t n);
void kthreads_publish(void);

/* proc.c */
int proc_spawn(const char *path, char *const argv[], int argc, struct tty *tty, int ppid);
int proc_fork(void);
int proc_clone(uint64_t flags, uint64_t newsp, uint64_t parent_tidptr, uint64_t child_tidptr, uint64_t tls);
#define LX_ENV_MAX 256
void lx_lock_release(int owner);   /* linux_syscall.c: drop a process's fcntl record locks */
int proc_exec(const char *path, char *const kargv[], int argc, char *const envp[], int envc);
NORETURN void task_exit(int code);
int proc_waitpid(int pid, int *ustatus, int options);
int proc_kill(int pid, int code);          /* targets every thread in pid's thread group */
int proc_tgkill(int tgid, int tid, int code);
int proc_tkill(int tid, int code);
NORETURN void proc_exit_group(int code);
int proc_kill_group(int pgid, int code);
int64_t proc_sbrk(int64_t incr);
int fd_alloc(struct task *t, struct file *f);
void task_reap(struct task *t);      /* unlinks + frees a TASK_DEAD thread (sched.c, WP-195) */
NORETURN void task_exit_signaled(int sig, bool core);  /* signal.c: real WIFSIGNALED status */

/* signal.c (WP-200, Stage 4): PERS_LINUX signals only - PERS_MONIS tasks keep
 * the plain task->killed/kill_code path above untouched. */
struct sighand *sighand_new(void);
void sighand_ref(struct sighand *sh);
void sighand_unref(struct sighand *sh);
void signal_send_thread(struct task *t, int sig, const struct minimal_siginfo *si);
void signal_send_process(int tgid, int sig, const struct minimal_siginfo *si);
void signal_send_group(int pgid, int sig, const struct minimal_siginfo *si);
bool signal_deliverable(struct task *t);
void signal_deliver_pending(struct regs *r);
bool signal_check_interrupt(void);   /* true: a handler was staged or the task terminated (NORETURN) */
bool signal_check_interrupt_ret(int64_t ret_if_interrupted);  /* same, but rax = this on a caught signal */
bool signal_check_interrupt_ret2(int64_t ret_if_interrupted, bool allow_restart);  /* allow_restart=false: never SA_RESTART */
int sys_rt_sigaction(int sig, uint64_t act, uint64_t oact, uint64_t sigsetsize);
int sys_rt_sigprocmask(int how, uint64_t set, uint64_t oset, uint64_t sigsetsize);
int sys_rt_sigpending(uint64_t set, uint64_t sigsetsize);
int sys_rt_sigsuspend(uint64_t set, uint64_t sigsetsize);
int sys_rt_sigtimedwait(uint64_t set, uint64_t info, uint64_t timeout, uint64_t sigsetsize);
int sys_sigaltstack(uint64_t ss, uint64_t oss);
int64_t sys_rt_sigreturn(struct regs *r);
int sys_alarm(unsigned sec);
int sys_setitimer(int which, uint64_t newv, uint64_t oldv);
int sys_getitimer(int which, uint64_t curv);
void signal_itimer_tick(uint64_t now_ms);   /* sched.c's sched_tick, every task */
