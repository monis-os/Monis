#pragma once
#include "types.h"
#include "arch.h"

#define KSTACK_SIZE      (16 * 1024)
#define MAX_FDS          16
#define TIME_SLICE_MS    10
#define USER_STACK_TOP   0x00007FFFFFFF0000ULL
#define USER_STACK_SIZE  (256 * 1024ULL)          /* eagerly pre-faulted top of the stack VMA */
#define USER_STACK_VMA_SIZE (8ULL * 1024 * 1024)  /* full VMA_STACK reservation (WP-193) */

enum task_state { TASK_RUNNING, TASK_READY, TASK_SLEEPING, TASK_ZOMBIE };

#define PERS_MONIS  0   /* native Monis ABI: int 0x80, kernel/include/monis/abi.h */
#define PERS_LINUX  1   /* Linux-compatible ABI, dispatched to linux_syscall()    */

struct file;
struct inode;
struct tty;
struct vma;

struct task {
    uint8_t fpu[512] __attribute__((aligned(16)));   /* FXSAVE area, must stay first */
    int pid, ppid, pgid;
    enum task_state state;
    char name[32];
    uint64_t pml4;              /* physical address of the address space (0 = kernel only) */
    uint8_t *kstack;            /* KSTACK_SIZE bytes, NULL for the idle task */
    uint64_t ksp;               /* saved kernel rsp while switched out */
    struct regs *tf;            /* user trap frame at the top of kstack */
    uint64_t brk_start, brk;
    struct vma *vmas;           /* sorted VMA list (WP-193); NULL for the idle/kernel-only task */
    struct file *fds[MAX_FDS];
    struct inode *cwd;
    struct tty *tty;                /* controlling terminal */
    void *wait_chan;
    uint64_t wake_tick;
    uint64_t fs_base;           /* FS segment base (user TLS), swapped on context switch */
    int personality;            /* PERS_MONIS / PERS_LINUX, from the ELF PT_NOTE; kept by fork */
    uint64_t mmap_next;         /* bump allocator for linux_syscall's anonymous mmap() */
    int exit_code;
    bool killed;
    int kill_code;
    uint32_t fd_cloexec;        /* bit i set => fds[i] closes on execve (Linux personality) */
    uint32_t umask;             /* Linux personality umask(); Monis tasks don't use it */
    uint64_t cpu_ticks;
    uint64_t start_tick;
    struct task *next;
};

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
int proc_exec(const char *path, char *const kargv[], int argc);
NORETURN void task_exit(int code);
int proc_waitpid(int pid, int *ustatus, int options);
int proc_kill(int pid, int code);
int proc_kill_group(int pgid, int code);
int64_t proc_sbrk(int64_t incr);
int fd_alloc(struct task *t, struct file *f);
