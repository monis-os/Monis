/* Linux-personality syscall dispatch: entered for PERS_LINUX tasks from
 * syscall_dispatch() in kernel/core/syscall.c. Minimal enough to run static
 * BusyBox (WP-187 step 4): read/write/open/close/stat family, lseek, anonymous
 * mmap/munmap, brk, arch_prctl, a couple of ioctls, signals stored as no-ops,
 * exit, getpid/getuid family, uname, clock_gettime, getrandom, prlimit64,
 * madvise, getdents64. Everything else logs once and returns -ENOSYS. */
#include "arch.h"
#include "lib.h"
#include "sched.h"
#include "fs.h"
#include "mm.h"
#include "drivers.h"
#include "linux.h"
#include "linux_abi.h"
#include "monis/abi.h"

/* Every Monis errno value (include/monis/abi.h) already uses the Linux number
 * for that error - it was Linux-derived to begin with - so there is nothing
 * to renumber today. Kept as a real function (not a macro) so a future Monis
 * errno that diverges from Linux has one place to add the mapping. */
int monis_to_linux_errno(int e)
{
    return e;
}

static inline bool lok(uint64_t p, uint64_t n, bool write)
{
    return vmm_user_ok(current->pml4, p, n, write);
}

static int lx_copy_path(char *dst, uint64_t src)
{
    for (size_t i = 0; i < PATH_MAX; i++) {
        if ((i == 0 || ((src + i) & (PAGE_SIZE - 1)) == 0) && !lok(src + i, 1, false))
            return -EFAULT;
        dst[i] = ((const char *)src)[i];
        if (!dst[i])
            return 0;
    }
    return -ENAMETOOLONG;
}

static struct file *lx_getf(uint64_t fd)
{
    return fd < MAX_FDS ? current->fds[fd] : NULL;
}

static void stat_to_linux(const struct stat *m, struct linux_stat *l)
{
    memset(l, 0, sizeof *l);
    l->st_ino = m->st_ino;
    l->st_nlink = m->st_nlink ? m->st_nlink : 1;
    uint32_t type = S_ISDIR(m->st_mode) ? LINUX_S_IFDIR :
                    S_ISCHR(m->st_mode) ? LINUX_S_IFCHR :
                    S_ISFIFO(m->st_mode) ? LINUX_S_IFIFO : LINUX_S_IFREG;
    l->st_mode = type | (m->st_mode & 0777 ? m->st_mode & 0777 : 0644);
    l->st_size = (int64_t)m->st_size;
    l->st_blksize = 4096;
    l->st_blocks = (int64_t)((m->st_size + 511) / 512);
    l->st_mtime = m->st_mtime;
    l->st_atime = m->st_mtime;
    l->st_ctime = m->st_mtime;
}

static int do_stat_path(uint64_t pathp, uint64_t statp)
{
    char path[PATH_MAX];
    int err = lx_copy_path(path, pathp);
    if (err)
        return err;
    struct inode *ino = vfs_lookup(path, &err);
    if (!ino)
        return err;
    if (!lok(statp, sizeof(struct linux_stat), true))
        return -EFAULT;
    struct stat st;
    vfs_stat(ino, &st);
    struct linux_stat ls;
    stat_to_linux(&st, &ls);
    memcpy((void *)statp, &ls, sizeof ls);
    return 0;
}

static int64_t do_open(uint64_t pathp, int flags)
{
    char path[PATH_MAX];
    int err = lx_copy_path(path, pathp);
    if (err)
        return err;
    struct file *f = vfs_open(path, flags, &err);
    if (!f)
        return err;
    int fd = fd_alloc(current, f);
    if (fd < 0)
        file_close(f);
    return fd;
}

/* Fills [addr, addr+len) with fresh zeroed, writable pages, bumping mmap_next. */
static int64_t anon_mmap(uint64_t len)
{
    len = ALIGN_UP(len, PAGE_SIZE);
    uint64_t addr = current->mmap_next;
    uint64_t nx = vmm_nx();
    for (uint64_t va = addr; va < addr + len; va += PAGE_SIZE) {
        uint64_t pa = pmm_alloc_zero();
        if (!pa || vmm_map(current->pml4, va, pa, PTE_U | PTE_W | nx) < 0) {
            if (pa)
                pmm_free(pa);
            for (uint64_t u = addr; u < va; u += PAGE_SIZE) {
                uint64_t f = vmm_unmap(current->pml4, u);
                if (f)
                    pmm_free(f);
            }
            return -ENOMEM;
        }
    }
    current->mmap_next += len;
    return (int64_t)addr;
}

static void log_unimplemented(uint64_t n)
{
    static uint8_t seen[512];
    if (n < sizeof seen / sizeof seen[0]) {
        if (seen[n])
            return;
        seen[n] = 1;
    }
    kprintf("linux: unimplemented syscall %llu\n", (unsigned long long)n);
}

void linux_syscall(struct regs *r)
{
    uint64_t n = r->rax, a1 = r->rdi, a2 = r->rsi, a3 = r->rdx, a4 = r->r10;
    int64_t ret;

    switch (n) {
    case LINUX_SYS_read: {
        struct file *f = lx_getf(a1);
        ret = (!f) ? -EBADF : !lok(a2, a3, true) ? -EFAULT : vfs_read(f, (void *)a2, a3);
        break;
    }
    case LINUX_SYS_write: {
        struct file *f = lx_getf(a1);
        ret = (!f) ? -EBADF : !lok(a2, a3, false) ? -EFAULT : vfs_write(f, (const void *)a2, a3);
        break;
    }
    case LINUX_SYS_writev: {
        struct file *f = lx_getf(a1);
        if (!f) { ret = -EBADF; break; }
        if (!lok(a2, a3 * 16, false)) { ret = -EFAULT; break; }
        const struct { uint64_t base; uint64_t len; } *iov = (const void *)a2;
        int64_t total = 0;
        for (uint64_t i = 0; i < a3; i++) {
            if (!iov[i].len)
                continue;
            if (!lok(iov[i].base, iov[i].len, false)) { ret = total ? total : -EFAULT; goto done; }
            ssize_t w = vfs_write(f, (const void *)iov[i].base, iov[i].len);
            if (w < 0) { ret = total ? total : w; goto done; }
            total += w;
        }
        ret = total;
        break;
    }
    case LINUX_SYS_open:
        ret = do_open(a1, (int)a2);
        break;
    case LINUX_SYS_openat:
        ret = ((int64_t)a1 != LINUX_AT_FDCWD && (int64_t)a1 < 0) ? -EBADF : do_open(a2, (int)a3);
        break;
    case LINUX_SYS_close: {
        struct file *f = lx_getf(a1);
        if (!f) { ret = -EBADF; break; }
        current->fds[a1] = NULL;
        file_close(f);
        ret = 0;
        break;
    }
    case LINUX_SYS_stat:
        ret = do_stat_path(a1, a2);
        break;
    case LINUX_SYS_newfstatat:
        if (!lok(a2, 1, false)) { ret = -EFAULT; break; }
        if (((const char *)a2)[0] == 0) {
            struct file *f = lx_getf(a1);
            if (!f) { ret = -EBADF; break; }
            if (!lok(a3, sizeof(struct linux_stat), true)) { ret = -EFAULT; break; }
            struct stat st;
            if (f->ino) vfs_stat(f->ino, &st); else memset(&st, 0, sizeof st);
            struct linux_stat ls;
            stat_to_linux(&st, &ls);
            memcpy((void *)a3, &ls, sizeof ls);
            ret = 0;
        } else {
            ret = do_stat_path(a2, a3);
        }
        break;
    case LINUX_SYS_fstat: {
        struct file *f = lx_getf(a1);
        if (!f) { ret = -EBADF; break; }
        if (!lok(a2, sizeof(struct linux_stat), true)) { ret = -EFAULT; break; }
        struct stat st;
        memset(&st, 0, sizeof st);
        if (f->pipe) st.st_mode = S_IFIFO | 0600;
        else if (f->sock) st.st_mode = S_IFSOCK | 0600;
        else if (f->ino) vfs_stat(f->ino, &st);
        struct linux_stat ls;
        stat_to_linux(&st, &ls);
        memcpy((void *)a2, &ls, sizeof ls);
        ret = 0;
        break;
    }
    case LINUX_SYS_lseek: {
        struct file *f = lx_getf(a1);
        ret = !f ? -EBADF : vfs_seek(f, (int64_t)a2, (int)a3);
        break;
    }
    case LINUX_SYS_getdents64: {
        struct file *f = lx_getf(a1);
        if (!f) { ret = -EBADF; break; }
        if (!lok(a2, a3, true)) { ret = -EFAULT; break; }
        uint8_t *buf = (uint8_t *)a2;
        uint64_t used = 0;
        for (;;) {
            struct dirent d;
            int r1 = vfs_readdir(f, &d);
            if (r1 <= 0)
                break;
            size_t namelen = strlen(d.d_name) + 1;
            size_t reclen = ALIGN_UP(sizeof(struct linux_dirent64) + namelen, 8);
            /* Buffer full: this entry was already consumed from the directory's cursor and
             * is dropped. Fine for the small directories this loader deals with; a real
             * implementation would need vfs_readdir to support an unget/peek. */
            if (used + reclen > a3)
                break;
            struct linux_dirent64 *ld = (struct linux_dirent64 *)(buf + used);
            ld->d_ino = d.d_ino;
            ld->d_off = (int64_t)(used + reclen);
            ld->d_reclen = (uint16_t)reclen;
            ld->d_type = d.d_type == DT_DIR ? LINUX_DT_DIR : d.d_type == DT_CHR ? LINUX_DT_CHR :
                         d.d_type == DT_FIFO ? LINUX_DT_FIFO : LINUX_DT_REG;
            memcpy(ld->d_name, d.d_name, namelen);
            used += reclen;
        }
        ret = (int64_t)used;
        break;
    }
    case LINUX_SYS_mmap: {
        int flags = (int)a4;
        if (!(flags & LINUX_MAP_ANONYMOUS)) { ret = -ENOSYS; break; }
        ret = anon_mmap(a2);
        break;
    }
    case LINUX_SYS_munmap: {
        uint64_t len = ALIGN_UP(a2, PAGE_SIZE);
        for (uint64_t va = ALIGN_DOWN(a1, PAGE_SIZE); va < a1 + len; va += PAGE_SIZE) {
            uint64_t f = vmm_unmap(current->pml4, va);
            if (f)
                pmm_free(f);
        }
        ret = 0;
        break;
    }
    case LINUX_SYS_brk: {
        uint64_t old = current->brk;
        if (a1 == 0) { ret = (int64_t)old; break; }
        int64_t delta = (int64_t)a1 - (int64_t)old;
        int64_t r1 = proc_sbrk(delta);
        ret = (r1 < 0) ? (int64_t)old : (int64_t)a1;
        break;
    }
    case LINUX_SYS_rt_sigaction:
    case LINUX_SYS_rt_sigprocmask:
        if (a3 && lok(a3, 8, true))
            memset((void *)a3, 0, 8);
        ret = 0;
        break;
    case LINUX_SYS_ioctl: {
        struct file *f = lx_getf(a1);
        if (!f) { ret = -EBADF; break; }
        if (a2 == LINUX_TIOCGWINSZ) {
            /* Both structs start with two little-endian u16 (ws_row, ws_col); the Monis
             * ioctl writes those straight into the caller's (user) buffer, which is at
             * least as big as struct winsize, then we widen it in place. */
            if (!lok(a3, sizeof(struct linux_winsize), true)) { ret = -EFAULT; break; }
            if (!f->ino || !f->ino->dev || !f->ino->dev->ioctl) { ret = -ENOTTY; break; }
            int r1 = f->ino->dev->ioctl(f, TIOCGWINSZ, a3);
            if (r1 < 0) { ret = r1; break; }
            struct winsize mw = *(struct winsize *)a3;
            struct linux_winsize lw = { mw.ws_row, mw.ws_col, 0, 0 };
            memcpy((void *)a3, &lw, sizeof lw);
            ret = 0;
        } else if (a2 == LINUX_TCGETS) {
            if (!lok(a3, sizeof(struct linux_termios), true)) { ret = -EFAULT; break; }
            if (!f->ino || !f->ino->dev || !f->ino->dev->ioctl) { ret = -ENOTTY; break; }
            int mode = f->ino->dev->ioctl(f, TIOCGMODE, 0);
            if (mode < 0)
                mode = TTY_MODE_DEFAULT;
            struct linux_termios t;
            memset(&t, 0, sizeof t);
            t.c_iflag = 0x500;    /* ICRNL|IXON */
            t.c_oflag = 0x1;      /* OPOST */
            t.c_cflag = 0xBF | 0x1000;   /* B38400-ish | CS8 | CREAD */
            if (mode & TTY_ECHO)  t.c_lflag |= 0x8;    /* ECHO  */
            if (mode & TTY_CANON) t.c_lflag |= 0x2;    /* ICANON */
            if (mode & TTY_ISIG)  t.c_lflag |= 0x1;    /* ISIG  */
            memcpy((void *)a3, &t, sizeof t);
            ret = 0;
        } else {
            ret = -ENOTTY;
        }
        break;
    }
    case LINUX_SYS_madvise:
        ret = 0;
        break;
    case LINUX_SYS_arch_prctl:
        if (a1 == LINUX_ARCH_SET_FS) {
            current->fs_base = a2;
            wrmsr(0xC0000100, a2);
            ret = 0;
        } else if (a1 == LINUX_ARCH_GET_FS) {
            ret = lok(a2, 8, true) ? (*(uint64_t *)a2 = current->fs_base, 0) : -EFAULT;
        } else {
            ret = -EINVAL;
        }
        break;
    case LINUX_SYS_set_tid_address:
        ret = current->pid;
        break;
    case LINUX_SYS_exit:
    case LINUX_SYS_exit_group:
        task_exit((int)a1);
        return; /* unreachable */
    case LINUX_SYS_getpid:
        ret = current->pid;
        break;
    case LINUX_SYS_gettid:
        ret = current->pid;
        break;
    case LINUX_SYS_getuid:
    case LINUX_SYS_geteuid:
    case LINUX_SYS_getgid:
    case LINUX_SYS_getegid:
        ret = 0;
        break;
    case LINUX_SYS_uname: {
        if (!lok(a1, sizeof(struct linux_new_utsname), true)) { ret = -EFAULT; break; }
        struct linux_new_utsname u;
        memset(&u, 0, sizeof u);
        strlcpy(u.sysname, "Linux", sizeof u.sysname);   /* what BusyBox expects to see */
        strlcpy(u.nodename, "monis", sizeof u.nodename);
        strlcpy(u.release, "5.10.0-monis", sizeof u.release);
        strlcpy(u.version, "#1 SMP " MONIS_VERSION, sizeof u.version);
        strlcpy(u.machine, "x86_64", sizeof u.machine);
        memcpy((void *)a1, &u, sizeof u);
        ret = 0;
        break;
    }
    case LINUX_SYS_clock_gettime: {
        if (!lok(a2, sizeof(struct linux_timespec), true)) { ret = -EFAULT; break; }
        uint64_t ms = timer_ticks();
        struct linux_timespec ts = { (int64_t)(ms / 1000), (int64_t)(ms % 1000) * 1000000 };
        memcpy((void *)a2, &ts, sizeof ts);
        ret = 0;
        break;
    }
    case LINUX_SYS_getrandom: {
        if (!lok(a1, a2, true)) { ret = -EFAULT; break; }
        uint8_t *buf = (uint8_t *)a1;
        uint64_t seed = timer_ticks() * 2654435761u + (uint64_t)(uintptr_t)buf;
        for (uint64_t i = 0; i < a2; i++) {
            seed = seed * 6364136223846793005ULL + 1;
            buf[i] = (uint8_t)(seed >> 33);
        }
        ret = (int64_t)a2;
        break;
    }
    case LINUX_SYS_prlimit64:
        if (a4 && lok(a4, 16, true))
            memset((void *)a4, 0xFF, 16);   /* RLIM_INFINITY, RLIM_INFINITY */
        ret = 0;
        break;
    case LINUX_SYS_getcwd: {
        char tmp[PATH_MAX];
        int len = vfs_getpath(current->cwd ? current->cwd : vfs_root(), tmp, sizeof tmp);
        if (len < 0) { ret = len; break; }
        if ((uint64_t)len + 1 > a2) { ret = -ERANGE; break; }
        if (!lok(a1, (uint64_t)len + 1, true)) { ret = -EFAULT; break; }
        memcpy((void *)a1, tmp, (size_t)len + 1);
        ret = (int64_t)a1;
        break;
    }
    case LINUX_SYS_fork:
        ret = proc_fork();
        break;
    default:
        log_unimplemented(n);
        ret = -ENOSYS;
        break;
    }
done:
    r->rax = (uint64_t)ret;
}
