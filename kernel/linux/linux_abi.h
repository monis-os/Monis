#pragma once
/* Linux x86_64 ABI structures/constants used by linux_syscall() (WP-187 step 3/4).
 * Layouts match the Linux kernel's x86_64 uapi so a real static binary (musl/glibc)
 * can use them without translation beyond what linux_syscall() does. Compile-only
 * in step 3; wired up in step 4. */
#include "types.h"

/* ---- struct stat (x86_64, 144 bytes) ---- */
struct linux_stat {
    uint64_t st_dev;
    uint64_t st_ino;
    uint64_t st_nlink;
    uint32_t st_mode;
    uint32_t st_uid;
    uint32_t st_gid;
    uint32_t __pad0;
    uint64_t st_rdev;
    int64_t  st_size;
    int64_t  st_blksize;
    int64_t  st_blocks;
    uint64_t st_atime;
    uint64_t st_atime_nsec;
    uint64_t st_mtime;
    uint64_t st_mtime_nsec;
    uint64_t st_ctime;
    uint64_t st_ctime_nsec;
    int64_t  __unused[3];
};
_Static_assert(sizeof(struct linux_stat) == 144, "linux_stat must be 144 bytes");

#define LINUX_S_IFMT   0170000
#define LINUX_S_IFSOCK 0140000
#define LINUX_S_IFLNK  0120000
#define LINUX_S_IFREG  0100000
#define LINUX_S_IFBLK  0060000
#define LINUX_S_IFDIR  0040000
#define LINUX_S_IFCHR  0020000
#define LINUX_S_IFIFO  0010000

/* ---- directory entries ---- */
struct linux_dirent64 {
    uint64_t d_ino;
    int64_t  d_off;
    uint16_t d_reclen;
    uint8_t  d_type;
    char     d_name[];
};

#define LINUX_DT_UNKNOWN 0
#define LINUX_DT_FIFO    1
#define LINUX_DT_CHR     2
#define LINUX_DT_DIR     4
#define LINUX_DT_BLK     6
#define LINUX_DT_REG     8
#define LINUX_DT_LNK     10
#define LINUX_DT_SOCK    12

/* ---- uname ---- */
struct linux_new_utsname {
    char sysname[65];
    char nodename[65];
    char release[65];
    char version[65];
    char machine[65];
    char domainname[65];
};

/* ---- time ---- */
struct linux_timespec {
    int64_t tv_sec;
    int64_t tv_nsec;
};

struct linux_timeval {
    int64_t tv_sec;
    int64_t tv_usec;
};

/* ---- terminal ---- */
struct linux_pollfd {
    int32_t fd;
    int16_t events;
    int16_t revents;
};
#define LINUX_POLLIN   0x001
#define LINUX_POLLOUT  0x004
#define LINUX_POLLNVAL 0x020

struct linux_winsize {
    uint16_t ws_row;
    uint16_t ws_col;
    uint16_t ws_xpixel;
    uint16_t ws_ypixel;
};

#define LINUX_NCCS 19
struct linux_termios {
    uint32_t c_iflag;
    uint32_t c_oflag;
    uint32_t c_cflag;
    uint32_t c_lflag;
    uint8_t  c_line;
    uint8_t  c_cc[LINUX_NCCS];
};

/* ioctls this kernel understands from a Linux task */
#define LINUX_TCGETS     0x5401
#define LINUX_TCSETS     0x5402
#define LINUX_TCSETSW    0x5403
#define LINUX_TCSETSF    0x5404
#define LINUX_TIOCGPGRP  0x540F
#define LINUX_TIOCSPGRP  0x5410
#define LINUX_TIOCGWINSZ 0x5413
#define LINUX_TIOCSWINSZ 0x5414

/* ---- sysinfo/times/rusage/statfs: "plausible numbers", zeroed otherwise ---- */
struct linux_sysinfo {
    int64_t  uptime;
    uint64_t loads[3];
    uint64_t totalram, freeram, sharedram, bufferram;
    uint64_t totalswap, freeswap;
    uint16_t procs;
    uint16_t pad;
    uint64_t totalhigh, freehigh;
    uint32_t mem_unit;
    char     _f[20 - 2 * sizeof(uint64_t) - sizeof(uint32_t)];
};

struct linux_tms {
    int64_t tms_utime, tms_stime, tms_cutime, tms_cstime;
};

struct linux_rusage {
    struct linux_timeval ru_utime, ru_stime;
    int64_t ru_pad[14];
};

struct linux_statfs {
    int64_t  f_type, f_bsize;
    uint64_t f_blocks, f_bfree, f_bavail;
    uint64_t f_files, f_ffree;
    int32_t  f_fsid[2];
    int64_t  f_namelen, f_frsize, f_flags;
    int64_t  f_spare[4];
};

/* ---- signals (WP-200, Stage 4): numbers, SA_ and SIG_ flags, sigaltstack,
 * and the real x86_64 rt_sigframe (ucontext + siginfo + FXSAVE area). ---- */
struct linux_sigaction {
    uint64_t sa_handler;
    uint64_t sa_flags;
    uint64_t sa_restorer;
    uint64_t sa_mask;        /* Linux sigset_t is 8 bytes here (rt_sigaction uses 8) */
};

#define LINUX_SIGHUP    1
#define LINUX_SIGINT    2
#define LINUX_SIGQUIT   3
#define LINUX_SIGILL    4
#define LINUX_SIGTRAP   5
#define LINUX_SIGABRT   6
#define LINUX_SIGBUS    7
#define LINUX_SIGFPE    8
#define LINUX_SIGKILL   9
#define LINUX_SIGUSR1   10
#define LINUX_SIGSEGV   11
#define LINUX_SIGUSR2   12
#define LINUX_SIGPIPE   13
#define LINUX_SIGALRM   14
#define LINUX_SIGTERM   15
#define LINUX_SIGSTKFLT 16
/* LINUX_SIGCHLD == 17, already defined above (clone's CSIGNAL) */
#define LINUX_SIGCONT   18
#define LINUX_SIGSTOP   19
#define LINUX_SIGTSTP   20
#define LINUX_SIGTTIN   21
#define LINUX_SIGTTOU   22

#define LINUX_SA_NOCLDSTOP 0x00000001u
#define LINUX_SA_NOCLDWAIT 0x00000002u
#define LINUX_SA_SIGINFO   0x00000004u
#define LINUX_SA_ONSTACK   0x08000000u
#define LINUX_SA_RESTART   0x10000000u
#define LINUX_SA_NODEFER   0x40000000u
#define LINUX_SA_RESETHAND 0x80000000u
#define LINUX_SA_RESTORER  0x04000000u

#define LINUX_SIG_BLOCK   0
#define LINUX_SIG_UNBLOCK 1
#define LINUX_SIG_SETMASK 2

#define LINUX_SIG_DFL 0
#define LINUX_SIG_IGN 1

#define LINUX_SS_ONSTACK 1
#define LINUX_SS_DISABLE 2

#define LINUX_SEGV_MAPERR 1
#define LINUX_SEGV_ACCERR 2
#define LINUX_ILL_ILLOPC  1
#define LINUX_FPE_INTDIV  1
#define LINUX_TRAP_BRKPT  1

#define LINUX_ITIMER_REAL 0

struct linux_stack_t {
    uint64_t ss_sp;
    int32_t  ss_flags;
    uint64_t ss_size;
};

struct linux_itimerval {
    struct linux_timeval it_interval;
    struct linux_timeval it_value;
};

/* siginfo_t, x86_64: 128 bytes; only the fields we ever populate. */
struct linux_siginfo {
    int32_t si_signo;
    int32_t si_errno;
    int32_t si_code;
    int32_t _pad0;
    union {
        struct { int32_t si_pid; int32_t si_uid; int32_t si_status; } sigchld;
        struct { uint64_t si_addr; } sigfault;
        uint8_t _pad[112];
    };
};

/* struct sigcontext, x86_64 (asm/sigcontext.h layout). */
struct linux_sigcontext {
    uint64_t r8, r9, r10, r11, r12, r13, r14, r15;
    uint64_t rdi, rsi, rbp, rbx, rdx, rax, rcx, rsp;
    uint64_t rip;
    uint64_t eflags;
    uint16_t cs, gs, fs, ss_pad;
    uint64_t err, trapno, oldmask, cr2;
    uint64_t fpstate;      /* user-space pointer to the FXSAVE area below */
    uint64_t reserved1[8];
};

struct linux_ucontext {
    uint64_t uc_flags;
    uint64_t uc_link;
    struct linux_stack_t uc_stack;
    struct linux_sigcontext uc_mcontext;
    uint64_t uc_sigmask;    /* kernel sigset_t: 64 signals fit in one word */
};

/* Built on the user (or altstack) stack by deliver_to_handler(): pretcode is
 * the return address the handler 'ret's into (sa_restorer), so rsp at handler
 * entry == &pretcode and rsp == &uc right after the restorer trampoline pops
 * it (glibc's __restore_rt: "mov $15, %rax; syscall", never actually 'ret's
 * off this frame, but rsp still lands there since the handler's own 'ret'
 * popped pretcode already). */
struct linux_rt_sigframe {
    uint64_t pretcode;
    struct linux_siginfo info;
    struct linux_ucontext uc;
    uint8_t fpstate[1024] __attribute__((aligned(16)));
};

#define LINUX_SYS_rt_sigreturn    15
#define LINUX_SYS_pause           34
#define LINUX_SYS_getitimer       36
#define LINUX_SYS_alarm           37
#define LINUX_SYS_setitimer       38
#define LINUX_SYS_rt_sigpending   127
#define LINUX_SYS_rt_sigtimedwait 128
#define LINUX_SYS_rt_sigsuspend   130
#define LINUX_SYS_sigaltstack     131

/* ---- errno (Linux numbering; monis_to_linux_errno() below covers the deltas
 * against include/monis/abi.h, whose numbering is Linux-derived already but
 * incomplete/renumbered in a few spots) ---- */
#define LINUX_EPERM        1
#define LINUX_ENOENT       2
#define LINUX_ESRCH        3
#define LINUX_EINTR        4
#define LINUX_EIO          5
#define LINUX_ENXIO        6
#define LINUX_E2BIG        7
#define LINUX_ENOEXEC      8
#define LINUX_EBADF        9
#define LINUX_ECHILD       10
#define LINUX_EAGAIN       11
#define LINUX_ENOMEM       12
#define LINUX_EACCES       13
#define LINUX_EFAULT       14
#define LINUX_ENOTBLK      15
#define LINUX_EBUSY        16
#define LINUX_EEXIST       17
#define LINUX_EXDEV        18
#define LINUX_ENODEV       19
#define LINUX_ENOTDIR      20
#define LINUX_EISDIR       21
#define LINUX_EINVAL       22
#define LINUX_ENFILE       23
#define LINUX_EMFILE       24
#define LINUX_ENOTTY       25
#define LINUX_EFBIG        27
#define LINUX_ENOSPC       28
#define LINUX_ESPIPE       29
#define LINUX_EROFS        30
#define LINUX_EMLINK       31
#define LINUX_EPIPE        32
#define LINUX_ERANGE       34
#define LINUX_ENAMETOOLONG 36
#define LINUX_ENOSYS       38
#define LINUX_ENOTEMPTY    39

/* Monis's own numbering (include/monis/abi.h) already follows Linux for the
 * common cases; monis_to_linux_errno() maps Monis's positive errno codes to
 * the (also positive) Linux equivalents. Returns the Linux value, or `e`
 * unchanged for values not known to need mapping. */
int monis_to_linux_errno(int e);

/* ---- syscall numbers this kernel implements (x86_64 numbering) ---- */
#define LINUX_SYS_read            0
#define LINUX_SYS_write           1
#define LINUX_SYS_open            2
#define LINUX_SYS_close           3
#define LINUX_SYS_stat            4
#define LINUX_SYS_fstat           5
#define LINUX_SYS_lstat           6
#define LINUX_SYS_lseek           8
#define LINUX_SYS_mmap            9
#define LINUX_SYS_mprotect        10
#define LINUX_SYS_munmap          11
#define LINUX_SYS_brk             12
#define LINUX_SYS_mremap          25
#define LINUX_SYS_rt_sigaction    13
#define LINUX_SYS_rt_sigprocmask  14
#define LINUX_SYS_poll            7
#define LINUX_SYS_ioctl           16
#define LINUX_SYS_pread64         17
#define LINUX_SYS_pwrite64        18
#define LINUX_SYS_readv           19
#define LINUX_SYS_writev          20
#define LINUX_SYS_access          21
#define LINUX_SYS_pipe            22
#define LINUX_SYS_sched_yield     24
#define LINUX_SYS_madvise         28
#define LINUX_SYS_prctl           157
#define LINUX_SYS_fadvise64       221
#define LINUX_SYS_dup             32
#define LINUX_SYS_dup2            33
#define LINUX_SYS_nanosleep       35
#define LINUX_SYS_getpid          39
#define LINUX_SYS_clone           56

/* clone(2) flags (WP-195, Stage 3): the glibc/musl pthread_create set plus
 * the CLONE_VFORK|CLONE_VM posix_spawn combo. CSIGNAL (low byte) is the exit
 * signal for a fork-like clone (0 or SIGCHLD accepted). */
#define LINUX_CSIGNAL                0x000000ff
#define LINUX_SIGCHLD                17
#define LINUX_CLONE_VM               0x00000100
#define LINUX_CLONE_FS               0x00000200
#define LINUX_CLONE_FILES            0x00000400
#define LINUX_CLONE_SIGHAND          0x00000800
#define LINUX_CLONE_VFORK            0x00004000
#define LINUX_CLONE_THREAD           0x00010000
#define LINUX_CLONE_SYSVSEM          0x00040000
#define LINUX_CLONE_SETTLS           0x00080000
#define LINUX_CLONE_PARENT_SETTID    0x00100000
#define LINUX_CLONE_CHILD_CLEARTID   0x00200000
#define LINUX_CLONE_CHILD_SETTID     0x01000000
#define LINUX_SYS_fork            57
#define LINUX_SYS_vfork           58
#define LINUX_SYS_execve          59
#define LINUX_SYS_exit            60
#define LINUX_SYS_wait4           61
#define LINUX_SYS_kill            62
#define LINUX_SYS_uname           63
#define LINUX_SYS_fcntl           72
#define LINUX_SYS_getcwd          79
#define LINUX_SYS_getdents64      217
#define LINUX_SYS_chdir           80
#define LINUX_SYS_fchdir          81
#define LINUX_SYS_rename          82
#define LINUX_SYS_mkdir           83
#define LINUX_SYS_rmdir           84
#define LINUX_SYS_unlink          87
#define LINUX_SYS_readlink        89
#define LINUX_SYS_umask           95
#define LINUX_SYS_gettimeofday    96
#define LINUX_SYS_getrusage       98
#define LINUX_SYS_sysinfo         99
#define LINUX_SYS_times           100
#define LINUX_SYS_getuid          102
#define LINUX_SYS_getgid          104
#define LINUX_SYS_setpgid         109
#define LINUX_SYS_getppid         110
#define LINUX_SYS_getpgrp         111
#define LINUX_SYS_setsid          112
#define LINUX_SYS_geteuid         107
#define LINUX_SYS_getegid         108
#define LINUX_SYS_getpgid         121
#define LINUX_SYS_statfs          137
#define LINUX_SYS_fstatfs         138
#define LINUX_SYS_arch_prctl      158
#define LINUX_SYS_gettid          186
#define LINUX_SYS_tkill           200
#define LINUX_SYS_futex           202
#define LINUX_SYS_sched_setaffinity 203
#define LINUX_SYS_sched_getaffinity 204
#define LINUX_SYS_set_robust_list 273
#define LINUX_SYS_getcpu          309
#define LINUX_SYS_rseq            334
#define LINUX_SYS_membarrier      324
#define LINUX_SYS_tgkill          234

/* futex(2), WP-195 Stage 3: op is masked with ~(PRIVATE_FLAG|CLOCK_REALTIME)
 * before the switch - the private/shared distinction doesn't matter here
 * since every futex is already keyed by (mm, uaddr). */
#define LINUX_FUTEX_WAIT          0
#define LINUX_FUTEX_WAKE          1
#define LINUX_FUTEX_REQUEUE       3
#define LINUX_FUTEX_CMP_REQUEUE   4
#define LINUX_FUTEX_WAKE_OP       5
#define LINUX_FUTEX_WAIT_BITSET   9
#define LINUX_FUTEX_WAKE_BITSET   10
#define LINUX_FUTEX_PRIVATE_FLAG  128
#define LINUX_FUTEX_CLOCK_REALTIME 256
#define LINUX_FUTEX_BITSET_MATCH_ANY 0xffffffffu
#define LINUX_SYS_time            201
#define LINUX_SYS_clock_gettime   228
#define LINUX_SYS_clock_nanosleep 230
#define LINUX_SYS_exit_group      231
#define LINUX_SYS_openat          257
#define LINUX_SYS_mkdirat         258
#define LINUX_SYS_newfstatat      262
#define LINUX_SYS_unlinkat        263
#define LINUX_SYS_renameat        264
#define LINUX_SYS_readlinkat      267
#define LINUX_SYS_faccessat       269
#define LINUX_SYS_set_tid_address 218
#define LINUX_SYS_prlimit64       302
#define LINUX_SYS_dup3            292
#define LINUX_SYS_pipe2           293
#define LINUX_SYS_renameat2       316
#define LINUX_SYS_getrandom       318

#define LINUX_AT_REMOVEDIR 0x200

#define LINUX_F_DUPFD         0
#define LINUX_F_GETFD         1
#define LINUX_F_SETFD         2
#define LINUX_F_GETFL         3
#define LINUX_F_SETFL         4
#define LINUX_F_DUPFD_CLOEXEC 1030
#define LINUX_FD_CLOEXEC      1
#define LINUX_O_NONBLOCK      0x800

#define LINUX_WNOHANG 1

/* mmap: real VMAs + demand paging (WP-193). PROT_* values double as VMA_PROT_* */
#define LINUX_PROT_READ   0x1
#define LINUX_PROT_WRITE  0x2
#define LINUX_PROT_EXEC   0x4
#define LINUX_MAP_SHARED           0x01
#define LINUX_MAP_PRIVATE          0x02
#define LINUX_MAP_FIXED            0x10
#define LINUX_MAP_ANONYMOUS        0x20
#define LINUX_MAP_NORESERVE      0x4000
#define LINUX_MAP_POPULATE      0x08000
#define LINUX_MAP_STACK         0x20000
#define LINUX_MAP_FIXED_NOREPLACE 0x100000
#define LINUX_MAP_GROWSDOWN        0x100
#define LINUX_MREMAP_MAYMOVE  1

#define LINUX_AT_FDCWD (-100)

#define LINUX_ARCH_SET_GS 0x1001
#define LINUX_ARCH_SET_FS 0x1002
#define LINUX_ARCH_GET_FS 0x1003
#define LINUX_ARCH_GET_GS 0x1004

/* ---- auxv (AT_*) ---- */
#define LINUX_AT_NULL     0
#define LINUX_AT_PHDR     3
#define LINUX_AT_PHENT    4
#define LINUX_AT_PHNUM    5
#define LINUX_AT_PAGESZ   6
#define LINUX_AT_BASE     7
#define LINUX_AT_ENTRY    9
#define LINUX_AT_UID      11
#define LINUX_AT_EUID     12
#define LINUX_AT_GID      13
#define LINUX_AT_EGID     14
#define LINUX_AT_PLATFORM 15
#define LINUX_AT_HWCAP    16
#define LINUX_AT_CLKTCK   17
#define LINUX_AT_SECURE   23
#define LINUX_AT_RANDOM   25
#define LINUX_AT_HWCAP2   26
#define LINUX_AT_EXECFN   31
#define LINUX_AT_MINSIGSTKSZ 51
