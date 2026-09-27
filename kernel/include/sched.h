#pragma once
#include "types.h"
#include "arch.h"

#define KSTACK_SIZE      (16 * 1024)
#define MAX_FDS          16
#define TIME_SLICE_MS    10
#define USER_STACK_TOP   0x00007FFFFFFF0000ULL
#define USER_STACK_SIZE  (256 * 1024ULL)          /* eagerly pre-faulted top of the stack VMA */
#define USER_STACK_VMA_SIZE (8ULL * 1024 * 1024)  /* full VMA_STACK reservation (WP-193) */

enum task_state { TASK_RUNNING, TASK_READY, TASK_SLEEPING, TASK_ZOMBIE, TASK_DEAD };
/* TASK_DEAD: a non-leader thread that called exit(2) (WP-195). Never visible
 * to wait4 (proc_waitpid only considers pid==tgid); it self-reaps via
 * schedule()'s reap_pending once it is safely off its own kernel stack. */

#define PERS_MONIS  0   /* native Monis ABI: int 0x80, kernel/include/monis/abi.h */
#define PERS_LINUX  1   /* Linux-compatible ABI, dispatched to linux_syscall()    */

struct file;
struct inode;
struct tty;
struct vma;
struct mm;

/* Shared-by-refcount fd table (CLONE_FILES) and cwd/umask (CLONE_FS), WP-195. */
struct files {
    struct file *fds[MAX_FDS];
    uint32_t cloexec;            /* bit i set => fds[i] closes on execve (Linux personality) */
    int users;
};

struct fs_info {
    struct inode *cwd;
    uint32_t umask;              /* Linux personality umask(); Monis tasks don't use it */
    int users;
};

struct task {
    uint8_t fpu[512] __attribute__((aligned(16)));   /* FXSAVE area, must stay first */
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
    uint64_t fs_base;           /* FS segment base (user TLS), swapped on context switch */
    uint64_t clear_child_tid;   /* set_tid_address()/CLONE_CHILD_CLEARTID; 0 = none (WP-195) */
    int personality;            /* PERS_MONIS / PERS_LINUX, from the ELF PT_NOTE; kept by fork */
    int exit_code;
    bool killed;
    int kill_code;
    uint64_t cpu_ticks;
    uint64_t start_tick;
    struct task *next;
};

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

extern struct task *current;
extern struct task *task_list;

/* sched.c */
void sched_init(void);
void schedule(void);
void sched_tick(struct regs *r);
void sched_user_return(struct regs *r);
void sched_request(void);
void sleep_on(void *chan);
void wakeup(void *chan);
void sleep_ms(uint64_t ms);
struct task *task_find(int pid);
int task_count(void);
NORETURN void idle_loop(void);

/* proc.c */
int proc_spawn(const char *path, char *const argv[], int argc, struct tty *tty, int ppid);
int proc_fork(void);
int proc_clone(uint64_t flags, uint64_t newsp, uint64_t parent_tidptr, uint64_t child_tidptr, uint64_t tls);
int proc_exec(const char *path, char *const kargv[], int argc);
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
