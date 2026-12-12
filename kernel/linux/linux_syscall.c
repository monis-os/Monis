/* Linux-personality syscall dispatch: entered for PERS_LINUX tasks from
 * syscall_dispatch() in kernel/core/syscall.c. Minimal enough to run static
 * BusyBox (WP-187 step 4): read/write/open/close/stat family, lseek, anonymous
 * mmap/munmap, brk, arch_prctl, a couple of ioctls, signals stored as no-ops,
 * exit, getpid/getuid family, uname, clock_gettime, getrandom, prlimit64,
 * madvise, getdents64. Everything else logs once and returns -ENOSYS. */
#include "arch.h"
#include "smp.h"
#include "lib.h"
#include "sched.h"
#include "prof.h"
#include "unix.h"
#include "fs.h"
#include "mm.h"
#include "futex.h"
#include "drivers.h"
#include "linux.h"
#include "linux_abi.h"
#include "linux_ext.h"
#include "monis/abi.h"

/* Every Monis errno value (include/monis/abi.h) already uses the Linux number
 * for that error - it was Linux-derived to begin with - so there is nothing
 * to renumber today. Kept as a real function (not a macro) so a future Monis
 * errno that diverges from Linux has one place to add the mapping. */
static void membarrier_ipi_nop(void *arg)
{
    (void)arg;
    __asm__ volatile("mfence" ::: "memory");
}

int monis_to_linux_errno(int e)
{
    return e;
}

static inline bool lok(uint64_t p, uint64_t n, bool write)
{
    return vmm_user_ok(current->mm->pml4, p, n, write);
}

int lx_copy_path(char *dst, uint64_t src)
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

struct file *lx_getf(uint64_t fd)
{
    if (fd >= MAX_FDS)
        return NULL;
    uint64_t fl = spin_lock_irqsave(&current->files->lock);
    struct file *f = current->files->fds[fd];
    if (f)
        file_dup(f);
    spin_unlock_irqrestore(&current->files->lock, fl);
    return f;
}

int lx_copy_path_at(int64_t dirfd, char *dst, uint64_t src)
{
    char rel[PATH_MAX];
    int err = lx_copy_path(rel, src);
    if (err)
        return err;
    if (rel[0] == '/' || (int32_t)dirfd == LINUX_AT_FDCWD) {
        strlcpy(dst, rel, PATH_MAX);
        return 0;
    }
    if ((int32_t)dirfd < 0)
        return -EBADF;
    struct file *df = lx_getf((uint64_t)(uint32_t)dirfd);
    if (!df || !df->ino) {
        if (df) file_close(df);
        return -EBADF;
    }
    if (!S_ISDIR(df->ino->mode)) {
        file_close(df);
        return -ENOTDIR;
    }
    char base[PATH_MAX];
    vfs_getpath(df->ino, base, sizeof base);
    file_close(df);
    if (!rel[0] || !strcmp(rel, ".")) {
        strlcpy(dst, base, PATH_MAX);
        return 0;
    }
    size_t bl = strlen(base);
    if (bl == 1 && base[0] == '/')
        ksnprintf(dst, PATH_MAX, "/%s", rel);
    else
        ksnprintf(dst, PATH_MAX, "%s/%s", base, rel);
    return 0;
}

/* Linux sysroot overlay (like FreeBSD's /compat/linux, WP-201 step 1): for
 * absolute paths, every Linux path-taking syscall tries "/linux"+path first
 * and falls back to the plain path. This is the ONE place that decides the
 * overlay candidate; /proc, /dev, /home and /tmp exist natively and are
 * skipped since they are not part of the installed Linux sysroot (this is
 * also why getcwd, which never calls this helper, is unaffected). */
bool linux_overlay_path(const char *path, char *out, size_t outsz)
{
    static const char *const native[] = { "/proc", "/dev", "/home", "/tmp" };
    if (path[0] != '/')
        return false;
    for (size_t i = 0; i < sizeof native / sizeof native[0]; i++) {
        size_t l = strlen(native[i]);
        if (!strncmp(path, native[i], l) && (path[l] == '/' || path[l] == '\0'))
            return false;
    }
    size_t l = strlen(path);
    if (l + 6 + 1 > outsz)     /* 6 == strlen("/linux") */
        return false;
    memcpy(out, "/linux", 6);
    memcpy(out + 6, path, l + 1);
    return true;
}

/* Thin overlay-aware wrappers around the vfs_* entry points: try the overlay
 * path first (when applicable and it resolves), else the plain path. Every
 * Linux syscall below that resolves a path uses one of these instead of
 * calling vfs_* directly. */
struct inode *lx_lookup(const char *path, int *err)
{
    struct inode *pi = lx_proc_lookup(path, err);
    if (pi)
        return pi;
    char ov[PATH_MAX];
    if (linux_overlay_path(path, ov, sizeof ov)) {
        struct inode *ino = vfs_lookup(ov, err);
        if (ino)
            return ino;
    }
    return vfs_lookup(path, err);
}

/* Like lx_lookup() but the final component is not followed (lstat, readlink). */
struct inode *lx_lookup_nf(const char *path, int *err)
{
    char ov[PATH_MAX];
    if (linux_overlay_path(path, ov, sizeof ov)) {
        struct inode *ino = vfs_lookup_nofollow(ov, err);
        if (ino)
            return ino;
    }
    return vfs_lookup_nofollow(path, err);
}

struct file *lx_open(const char *path, int flags, int *err)
{
    prof_proc_refresh(path);
    struct file *pf = lx_proc_open(path, flags, err);
    if (pf)
        return pf;
    *err = 0;
    pf = pty_open(path, flags, err);
    if (pf || *err)
        return pf;
    pf = snd_open(path, flags, err);
    if (pf || *err)
        return pf;
    pf = dri_open(path, flags, err);
    if (pf || *err)
        return pf;
    char ov[PATH_MAX];
    if (linux_overlay_path(path, ov, sizeof ov)) {
        struct file *f = vfs_open(ov, flags, err);
        if (f)
            return f;
    }
    return vfs_open(path, flags, err);
}

static int lx_mkdir(const char *path)
{
    char ov[PATH_MAX];
    if (linux_overlay_path(path, ov, sizeof ov)) {
        int r = vfs_mkdir(ov);
        if (r == 0 || r != -ENOENT)
            return r;
    }
    return vfs_mkdir(path);
}

static int lx_unlink(const char *path)
{
    char ov[PATH_MAX];
    if (linux_overlay_path(path, ov, sizeof ov)) {
        int err;
        if (vfs_lookup(ov, &err))
            return vfs_unlink(ov);
    }
    return vfs_unlink(path);
}

/* Same try-overlay-else-plain decision as the lookups above, but returns the
 * resolved path string itself (for execve, which hands the path to
 * proc_exec/load_image rather than resolving an inode here). */
static void lx_resolve_path(const char *path, char *out, size_t outsz)
{
    char ov[PATH_MAX];
    if (linux_overlay_path(path, ov, sizeof ov)) {
        int err;
        if (vfs_lookup(ov, &err)) {
            strlcpy(out, ov, outsz);
            return;
        }
    }
    strlcpy(out, path, outsz);
}

static int lx_rename(const char *oldp, const char *newp)
{
    char ovo[PATH_MAX], ovn[PATH_MAX];
    if (linux_overlay_path(oldp, ovo, sizeof ovo)) {
        int err;
        struct inode *ino = vfs_lookup(ovo, &err);
        if (ino)
            return vfs_rename(ovo, linux_overlay_path(newp, ovn, sizeof ovn) ? ovn : newp);
    }
    return vfs_rename(oldp, newp);
}

extern uint64_t monis_drm_rdev(const struct file *f);

void stat_to_linux(const struct stat *m, struct linux_stat *l)
{
    memset(l, 0, sizeof *l);
    l->st_ino = m->st_ino;
    l->st_nlink = m->st_nlink ? m->st_nlink : 1;
    uint32_t type = S_ISDIR(m->st_mode) ? LINUX_S_IFDIR :
                    S_ISCHR(m->st_mode) ? LINUX_S_IFCHR :
                    S_ISFIFO(m->st_mode) ? LINUX_S_IFIFO :
                    (m->st_mode & S_IFMT) == S_IFSOCK ? LINUX_S_IFSOCK :
                    (m->st_mode & S_IFMT) == 0120000 ? LINUX_S_IFLNK : LINUX_S_IFREG;
    l->st_mode = type | (m->st_mode & 0777 ? m->st_mode & 0777 : 0644);
    l->st_size = (int64_t)m->st_size;
    l->st_blksize = 4096;
    l->st_blocks = (int64_t)((m->st_size + 511) / 512);
    l->st_mtime = m->st_mtime;
    l->st_atime = m->st_mtime;
    l->st_ctime = m->st_mtime;
}

static int do_stat_path_at(int64_t dirfd, uint64_t pathp, uint64_t statp, bool follow)
{
    char path[PATH_MAX];
    int err = lx_copy_path_at(dirfd, path, pathp);
    if (err)
        return err;
    struct inode *ino = follow ? lx_lookup(path, &err) : lx_lookup_nf(path, &err);
    if (!ino)
        return err;
    if (!lok(statp, sizeof(struct linux_stat), true))
        return -EFAULT;
    struct stat st;
    vfs_stat(ino, &st);
    struct linux_stat ls;
    stat_to_linux(&st, &ls);
    if (strcmp(path, "/dev/dri/card0") == 0)
        ls.st_rdev = (226ULL << 8) | 0ULL;
    else if (strcmp(path, "/dev/dri/renderD128") == 0)
        ls.st_rdev = (226ULL << 8) | 128ULL;
    memcpy((void *)statp, &ls, sizeof ls);
    return 0;
}

static int do_stat_path(uint64_t pathp, uint64_t statp, bool follow)
{
    return do_stat_path_at(LINUX_AT_FDCWD, pathp, statp, follow);
}

static int64_t do_open_at(int64_t dirfd, uint64_t pathp, int flags)
{
    char path[PATH_MAX];
    int err = lx_copy_path_at(dirfd, path, pathp);
    if (err)
        return err;
    struct file *f = lx_open(path, flags, &err);
    if (!f)
        return err;
    return lx_install_fd(f, flags & 02000000);
}

static int64_t do_open(uint64_t pathp, int flags)
{
    return do_open_at(LINUX_AT_FDCWD, pathp, flags);
}

/* mmap()/munmap()/mprotect(): real VMAs + demand paging (WP-193, Stage 2 of
 * docs/design/linux-compat.md). Placement below 0x7F0000000000, below the
 * stack gap; the physical pages themselves come from the page fault handler
 * (kernel/mm/vma.c: vmm_fault), except MAP_POPULATE which prefaults now. */
#define LX_MMAP_TOP LINUX_MMAP_TOP

static int64_t do_mmap(uint64_t hint, uint64_t len, uint64_t prot, uint64_t flags, uint64_t fd, uint64_t off)
{
    if (len == 0)
        return -EINVAL;
    len = ALIGN_UP(len, PAGE_SIZE);
    uint32_t vprot = (uint32_t)prot & (VMA_PROT_READ | VMA_PROT_WRITE | VMA_PROT_EXEC);
    bool anon = flags & LINUX_MAP_ANONYMOUS;
    bool shared = flags & LINUX_MAP_SHARED;
    bool fixed = flags & LINUX_MAP_FIXED;
    bool fixed_ne = flags & LINUX_MAP_FIXED_NOREPLACE;
    struct inode *ino = NULL;
    struct shm *shm = NULL;

    if (anon && shared) {
        shm = shm_new(len);                  /* anonymous shared memory: survives fork as one object */
        if (!shm)
            return -ENOMEM;
        off = 0;
    } else if (!anon) {
        if (off & (PAGE_SIZE - 1))
            return -EINVAL;
        struct file *f = lx_getf(fd);
        if (!f)
            return -EBADF;
        if (f->fops) {
            if (!f->fops->get_shm || (!shared && (vprot & VMA_PROT_WRITE))) {
                file_close(f);
                return -ENODEV;
            }
            if (dri_is(f)) {
                extern struct shm *monis_drm_get_shm_for_offset(struct file *f, uint64_t off);
                shm = monis_drm_get_shm_for_offset(f, off);
                if (!shm) {
                    file_close(f);
                    return -EINVAL;
                }
                off = 0; /* DRM GEM mmap offset is (handle << 12), not a byte offset inside shm */
            } else {
                shm = f->fops->get_shm(f);
            }
            shm_ref(shm);
        } else if (f->ino && f->ino->shm) {
            if (!shared) {
                file_close(f);
                return -ENODEV;
            }
            shm = f->ino->shm;
            shm_ref(shm);
        } else {
            if (!f->ino) {
                file_close(f);
                return -EBADF;
            }
            if (shared && (vprot & VMA_PROT_WRITE)) {
                /* Writable MAP_SHARED of a regular ramfs file (SQLite WAL -shm): move the contents into
                 * a shared memory object, as /dev/shm files already are, so every mapping and every
                 * read()/write() sees the same pages. */
                struct inode *fi = f->ino;
                if (!S_ISREG(fi->mode)) {
                    file_close(f);
                    return -ENODEV;
                }
                if (fi->lz && inode_materialize(fi) < 0) {
                    file_close(f);
                    return -ENOMEM;
                }
                if (!fi->shm) {
                    struct shm *ns = shm_new(0);
                    if (!ns) {
                        file_close(f);
                        return -ENOMEM;
                    }
                    if (shm_resize(ns, fi->size) < 0) { shm_unref(ns); file_close(f); return -ENOMEM; }
                    if (fi->size)
                        shm_write(ns, 0, fi->data, fi->size);
                    fi->shm = ns;      /* fi->data stays allocated: a private mapping may still read it */
                }
                shm = fi->shm;
                shm_ref(shm);
            } else
                ino = f->ino;
        }
        file_close(f);
    }

    uint64_t fl = mm_lock(current->mm);
    uint64_t addr;
    if (fixed || fixed_ne) {
        if (!hint || ALIGN_DOWN(hint, PAGE_SIZE) != hint || hint >= USER_TOP || len > USER_TOP - hint) {
            mm_unlock(current->mm, fl);
            if (shm)
                shm_unref(shm);
            return -EINVAL;
        }
        addr = hint;
        if (fixed_ne && vma_overlaps(current, addr, addr + len)) {
            mm_unlock(current->mm, fl);
            if (shm)
                shm_unref(shm);
            return -EEXIST;
        }
        if (fixed)
            vma_remove_range(current, addr, addr + len);
    } else if (hint && ALIGN_DOWN(hint, PAGE_SIZE) == hint && hint < USER_TOP && len <= USER_TOP - hint &&
               !vma_overlaps(current, hint, hint + len)) {
        addr = hint;
    } else {
        addr = vma_find_gap_topdown(current, LX_MMAP_TOP, len);
        if (!addr) {
            mm_unlock(current->mm, fl);
            if (shm)
                shm_unref(shm);
            return -ENOMEM;
        }
    }

    struct vma *nv = vma_insert(current, addr, addr + len, vprot,
                     shm ? VMA_SHARED : anon ? VMA_ANON : (VMA_FILE | (shared ? VMA_SHARED : 0)), ino, anon ? 0 : off);
    if (!nv) {
        mm_unlock(current->mm, fl);
        if (shm)
            shm_unref(shm);
        return -ENOMEM;
    }
    nv->shm = shm;                           /* the VMA now owns our reference */
    mm_unlock(current->mm, fl);

    if (flags & LINUX_MAP_POPULATE)
        for (uint64_t va = addr; va < addr + len; va += PAGE_SIZE) {
            if (va > addr && (((va - addr) >> 12) & 255) == 0)
                bkl_pause();
            if (!vmm_fault(current, va, false, false))
                break;
        }
    return (int64_t)addr;
}

/* Copies a NULL-terminated argv array of user pointers into a packed kernel
 * buffer (up to LX_MAX_ARGV entries and 64 KiB total, e.g. Java -cp lines). */
#define LX_MAX_ARGV 128
static char lx_argbuf[65536];
static char *lx_argv[LX_MAX_ARGV];
static int lx_copy_argv(uint64_t uargv, int *argc)
{
    size_t off = 0;
    int n = 0;
    for (; n < LX_MAX_ARGV; n++) {
        if (!lok(uargv + n * 8, 8, false))
            return -EFAULT;
        uint64_t p = ((uint64_t *)uargv)[n];
        if (!p)
            break;
        size_t room = sizeof lx_argbuf - off;
        size_t l = 0;
        while (l < room) {
            if ((l == 0 || ((p + l) & (PAGE_SIZE - 1)) == 0) && !lok(p + l, 1, false))
                return -EFAULT;
            if (!((const char *)p)[l])
                break;
            l++;
        }
        if (l >= room)
            return -E2BIG;
        memcpy(lx_argbuf + off, (const char *)p, l);
        lx_argbuf[off + l] = 0;
        lx_argv[n] = lx_argbuf + off;
        off += l + 1;
    }
    if (n == LX_MAX_ARGV) {
        if (!lok(uargv + n * 8, 8, false))
            return -EFAULT;
        if (((uint64_t *)uargv)[n])
            return -E2BIG;
    }
    *argc = n;
    return 0;
}

/* Copies the caller's envp into one packed buffer (bounded: LX_ENV_MAX entries,
 * 64 KiB of strings); entries past the limits are dropped, not an error. */
static char lx_envbuf[65536];
static char *lx_envp[LX_ENV_MAX];
static int lx_copy_envp(uint64_t uenv, int *envc)
{
    size_t off = 0;
    int n = 0;
    for (; n < LX_ENV_MAX; n++) {
        if (!lok(uenv + n * 8, 8, false))
            return -EFAULT;
        uint64_t p = ((uint64_t *)uenv)[n];
        if (!p)
            break;
        size_t room = sizeof lx_envbuf - off;
        size_t l = 0;
        while (l < room && lok(p + l, 1, false) && ((char *)p)[l])
            l++;
        if (l >= room)
            break;
        memcpy(lx_envbuf + off, (char *)p, l);
        lx_envbuf[off + l] = 0;
        lx_envp[n] = lx_envbuf + off;
        off += l + 1;
    }
    *envc = n;
    return 0;
}

/* CLOCK_REALTIME in ms since the Unix epoch: the RTC sampled once, then advanced by the
 * tick counter (every other clock is milliseconds since boot). */
static uint64_t lx_rt_ms(void)
{
    return rtc_now_ms();     /* WP-223: follows SNTP steps; monotonic clocks stay on timer_ticks() */
}

/* ---- advisory record locks: fcntl F_GETLK/F_SETLK/F_SETLKW (+ OFD variants, treated per process) ----
 * SQLite (Firefox places.sqlite) needs these to take its database locks. Locks live in one
 * global table keyed by (inode, owner tgid) and are dropped when the owner exits. */
#define LK_MAX 512
struct lk { struct inode *ino; int owner; int type; uint64_t s, e; };   /* type: 0 rd, 1 wr, -1 free */
static struct lk lks[LK_MAX];
static bool lks_init;

static void lk_init(void)
{
    if (lks_init) return;
    lks_init = true;
    for (int i = 0; i < LK_MAX; i++) lks[i].type = -1;
}

static struct lk *lk_conflict(struct inode *ino, int owner, int type, uint64_t s, uint64_t e)
{
    for (int i = 0; i < LK_MAX; i++) {
        struct lk *l = &lks[i];
        if (l->type < 0 || l->ino != ino || l->owner == owner) continue;
        if (s < l->e && l->s < e && (type == 1 || l->type == 1)) return l;
    }
    return NULL;
}

static struct lk *lk_slot(void)
{
    for (int i = 0; i < LK_MAX; i++) if (lks[i].type < 0) return &lks[i];
    return NULL;
}

static int lk_set(struct inode *ino, int owner, int type, uint64_t s, uint64_t e)
{
    for (int i = 0; i < LK_MAX; i++) {
        struct lk *l = &lks[i];
        if (l->type < 0 || l->ino != ino || l->owner != owner || !(s < l->e && l->s < e)) continue;
        if (l->s >= s && l->e <= e) { l->type = -1; continue; }
        if (l->s < s && l->e > e) {
            struct lk *n = lk_slot();
            if (!n) return -ENOMEM;
            *n = *l;
            n->s = e;
            l->e = s;
        } else if (l->s < s) l->e = s;
        else l->s = e;
    }
    if (type == 2) return 0;
    struct lk *n = lk_slot();
    if (!n) return -ENOMEM;
    n->ino = ino; n->owner = owner; n->type = type; n->s = s; n->e = e;
    return 0;
}

void lx_lock_release(int owner)
{
    if (!lks_init) return;
    for (int i = 0; i < LK_MAX; i++) if (lks[i].type >= 0 && lks[i].owner == owner) lks[i].type = -1;
}

struct lx_flock { int16_t l_type, l_whence; int32_t pad; int64_t l_start, l_len; int32_t l_pid; int32_t pad2; };

static int64_t lx_fcntl_lock(struct file *f, uint64_t cmd, uint64_t arg)
{
    lk_init();
    if (!lok(arg, sizeof(struct lx_flock), true)) return -EFAULT;
    struct lx_flock *fl = (struct lx_flock *)arg;
    if (!f->ino) return -EBADF;
    int64_t base;
    uint64_t fsz = f->ino->shm ? f->ino->shm->size : f->ino->size;
    switch (fl->l_whence) {
    case 0: base = 0; break;
    case 1: base = (int64_t)f->off; break;
    case 2: base = (int64_t)fsz; break;
    default: return -EINVAL;
    }
    int64_t st = base + fl->l_start, ln = fl->l_len;
    if (ln < 0) { st += ln; ln = -ln; }
    if (st < 0) return -EINVAL;
    uint64_t s = (uint64_t)st, e = ln ? s + (uint64_t)ln : ~0ULL;
    int type = fl->l_type;           /* F_RDLCK 0, F_WRLCK 1, F_UNLCK 2 */
    if (type < 0 || type > 2) return -EINVAL;
    int owner = current->tgid;
    if (cmd == 5 || cmd == 36) {     /* F_GETLK */
        struct lk *c = type == 2 ? NULL : lk_conflict(f->ino, owner, type, s, e);
        if (!c) { fl->l_type = 2; return 0; }
        fl->l_type = (int16_t)c->type; fl->l_whence = 0; fl->l_start = (int64_t)c->s;
        fl->l_len = c->e == ~0ULL ? 0 : (int64_t)(c->e - c->s); fl->l_pid = c->owner;
        return 0;
    }
    if (type != 2 && (((f->flags & O_ACCMODE) == O_RDONLY && type == 1) || ((f->flags & O_ACCMODE) == O_WRONLY && type == 0)))
        return -EBADF;
    for (;;) {
        if (type == 2 || !lk_conflict(f->ino, owner, type, s, e)) return lk_set(f->ino, owner, type, s, e);
        if (cmd == 6 || cmd == 37) return -EAGAIN;
        if (current->killed) return -EINTR;
        sleep_ms(5);
    }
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
    uint64_t a5 = r->r8, a6 = r->r9;   /* 6-arg syscalls: mmap(fd, off), etc (WP-193) */
    int64_t ret;
    current->last_sys = n; current->last_a1 = a1; current->last_a2 = a2; current->last_a3 = a3;

    switch (n) {
    case LINUX_SYS_read: {
        struct file *f = lx_getf(a1);
        ret = (!f) ? -EBADF : !lok(a2, a3, true) ? -EFAULT : vfs_read(f, (void *)a2, a3);
        if (f) file_close(f);
        break;
    }
    case LINUX_SYS_write: {
        struct file *f = lx_getf(a1);
        ret = (!f) ? -EBADF : !lok(a2, a3, false) ? -EFAULT : vfs_write(f, (const void *)a2, a3);
        if (f) file_close(f);
        if (ret == -EPIPE)
            signal_send_thread(current, LINUX_SIGPIPE, NULL);   /* -EPIPE together with SIGPIPE */
        break;
    }
    case LINUX_SYS_writev: {
        struct file *f = lx_getf(a1);
        if (!f) { ret = -EBADF; break; }
        if (!lok(a2, a3 * 16, false)) { file_close(f); ret = -EFAULT; break; }
        const struct { uint64_t base; uint64_t len; } *iov = (const void *)a2;
        int64_t total = 0;
        for (uint64_t i = 0; i < a3; i++) {
            if (!iov[i].len)
                continue;
            if (!lok(iov[i].base, iov[i].len, false)) { total = total ? total : -EFAULT; break; }
            ssize_t w = vfs_write(f, (const void *)iov[i].base, iov[i].len);
            if (w < 0) { total = total ? total : w; break; }
            total += w;
        }
        file_close(f);
        ret = total;
        break;
    }
    case LINUX_SYS_open:
        ret = do_open(a1, (int)a2);
        break;
    case LINUX_SYS_openat:
        ret = do_open_at((int64_t)a1, a2, (int)a3);
        break;
    case LINUX_SYS_close: {
        uint64_t fl = spin_lock_irqsave(&current->files->lock);
        struct file *f = a1 < MAX_FDS ? current->files->fds[a1] : NULL;
        if (!f) {
            spin_unlock_irqrestore(&current->files->lock, fl);
            ret = -EBADF;
            break;
        }
        current->files->fds[a1] = NULL;
        fd_set_cloexec(current->files, a1, false);
        spin_unlock_irqrestore(&current->files->lock, fl);
        file_close(f);
        ret = 0;
        break;
    }
    case LINUX_SYS_stat:
        ret = do_stat_path(a1, a2, true);
        break;
    case LINUX_SYS_newfstatat:
        if (!lok(a2, 1, false)) { ret = -EFAULT; break; }
        if (((const char *)a2)[0] == 0) {
            struct file *f = lx_getf(a1);
            if (!f) { ret = -EBADF; break; }
            if (!lok(a3, sizeof(struct linux_stat), true)) { file_close(f); ret = -EFAULT; break; }
            struct stat st;
            memset(&st, 0, sizeof st);
            uint64_t rdev = monis_drm_rdev(f);
            if (f->pipe) st.st_mode = S_IFIFO | 0600;
            else if (f->sock) st.st_mode = S_IFSOCK | 0600;
            else if (f->fops) { st.st_mode = f->fops->mode | 0666; if (f->fops->size) st.st_size = (int64_t)f->fops->size(f); }
            else if (f->ino) vfs_stat(f->ino, &st);
            file_close(f);
            struct linux_stat ls;
            stat_to_linux(&st, &ls);
            if (rdev) ls.st_rdev = rdev;
            memcpy((void *)a3, &ls, sizeof ls);
            ret = 0;
        } else {
            ret = do_stat_path_at((int64_t)a1, a2, a3, !(a4 & 0x100));
        }
        break;
    case LINUX_SYS_fstat: {
        struct file *f = lx_getf(a1);
        if (!f) { ret = -EBADF; break; }
        if (!lok(a2, sizeof(struct linux_stat), true)) { file_close(f); ret = -EFAULT; break; }
        struct stat st;
        memset(&st, 0, sizeof st);
        uint64_t rdev = monis_drm_rdev(f);
        if (f->pipe) st.st_mode = S_IFIFO | 0600;
        else if (f->sock) st.st_mode = S_IFSOCK | 0600;
        else if (f->fops) { st.st_mode = f->fops->mode | 0666; if (f->fops->size) st.st_size = (int64_t)f->fops->size(f); }
        else if (f->ino) vfs_stat(f->ino, &st);
        file_close(f);
        struct linux_stat ls;
        stat_to_linux(&st, &ls);
        if (rdev) ls.st_rdev = rdev;
        memcpy((void *)a2, &ls, sizeof ls);
        ret = 0;
        break;
    }
    case LINUX_SYS_lseek: {
        struct file *f = lx_getf(a1);
        ret = !f ? -EBADF : vfs_seek(f, (int64_t)a2, (int)a3);
        if (f) file_close(f);
        break;
    }
    case LINUX_SYS_getdents64: {
        struct file *f = lx_getf(a1);
        if (!f) { ret = -EBADF; break; }
        if (!lok(a2, a3, true)) { file_close(f); ret = -EFAULT; break; }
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
            if (used + reclen > a3) {
                f->off--;                 /* not consumed: the next call returns it (WP-203) */
                if (!used) { file_close(f); ret = -EINVAL; goto done; }
                break;
            }
            struct linux_dirent64 *ld = (struct linux_dirent64 *)(buf + used);
            ld->d_ino = d.d_ino;
            ld->d_off = (int64_t)f->off;
            ld->d_reclen = (uint16_t)reclen;
            ld->d_type = d.d_type == DT_DIR ? LINUX_DT_DIR : d.d_type == DT_CHR ? LINUX_DT_CHR :
                         d.d_type == DT_FIFO ? LINUX_DT_FIFO :
                         d.d_type == DT_LNK ? LINUX_DT_LNK : LINUX_DT_REG;
            memcpy(ld->d_name, d.d_name, namelen);
            used += reclen;
        }
        file_close(f);
        ret = (int64_t)used;
        break;
    }
    case LINUX_SYS_mmap:
        ret = do_mmap(a1, a2, a3, a4, a5, a6);
        break;
    case LINUX_SYS_munmap: {
        uint64_t start = ALIGN_DOWN(a1, PAGE_SIZE), end = ALIGN_UP(a1 + a2, PAGE_SIZE);
        if (!a2 || start >= USER_TOP) { ret = -EINVAL; break; }
        vma_remove_range(current, start, end > USER_TOP ? USER_TOP : end);
        ret = 0;
        break;
    }
    case LINUX_SYS_mprotect: {
        uint64_t start = a1, end = ALIGN_UP(a1 + a2, PAGE_SIZE);
        if (!a2 || start != ALIGN_DOWN(start, PAGE_SIZE) || start >= USER_TOP) { ret = -EINVAL; break; }
        uint64_t fl = mm_lock(current->mm);
        uint64_t cur = start;
        bool covered = true;
        while (cur < end) {
            struct vma *v = vma_find(current, cur);
            if (!v) { covered = false; break; }
            cur = v->end;
        }
        ret = covered ? (vma_protect(current, start, end, (uint32_t)a3 &
                          (VMA_PROT_READ | VMA_PROT_WRITE | VMA_PROT_EXEC)) == 0 ? 0 : -ENOMEM) : -ENOMEM;
        mm_unlock(current->mm, fl);
        break;
    }
    case LINUX_SYS_mremap:
        ret = lx_mremap(a1, a2, a3, a4, a5);
        break;
    case LINUX_SYS_brk: {
        uint64_t fl = mm_lock(current->mm);
        uint64_t old = current->mm->brk;
        if (a1 == 0) { mm_unlock(current->mm, fl); ret = (int64_t)old; break; }
        uint64_t maxbrk = USER_STACK_TOP - USER_STACK_VMA_SIZE - (16ULL << 20);
        if (a1 < current->mm->brk_start || a1 > maxbrk) { mm_unlock(current->mm, fl); ret = (int64_t)old; break; }
        /* Linux brk is lazy: only the heap VMA moves, pages come on fault. */
        vma_heap_sync(current, ALIGN_UP(current->mm->brk_start, PAGE_SIZE), ALIGN_UP(a1, PAGE_SIZE));
        current->mm->brk = a1;
        mm_unlock(current->mm, fl);
        ret = (int64_t)a1;
        break;
    }
    case LINUX_SYS_rt_sigaction:
        ret = sys_rt_sigaction((int)a1, a2, a3, a4);
        break;
    case LINUX_SYS_rt_sigprocmask:
        ret = sys_rt_sigprocmask((int)a1, a2, a3, a4);
        break;
    case LINUX_SYS_rt_sigreturn:
        ret = sys_rt_sigreturn(r);
        goto no_rax;
    case LINUX_SYS_rt_sigpending:
        ret = sys_rt_sigpending(a1, a2);
        break;
    case LINUX_SYS_rt_sigsuspend:
        ret = sys_rt_sigsuspend(a1, a2);
        break;
    case LINUX_SYS_rt_sigtimedwait:
        ret = sys_rt_sigtimedwait(a1, a2, a3, a4);
        break;
    case LINUX_SYS_sigaltstack:
        ret = sys_sigaltstack(a1, a2);
        break;
    case LINUX_SYS_alarm:
        ret = sys_alarm((unsigned)a1);
        break;
    case LINUX_SYS_setitimer:
        ret = sys_setitimer((int)a1, a2, a3);
        break;
    case LINUX_SYS_getitimer:
        ret = sys_getitimer((int)a1, a2);
        break;
    case LINUX_SYS_pause: {
        static char pause_chan;
        for (;;) {
            if (signal_check_interrupt_ret2(-EINTR, false)) { ret = -EINTR; break; }  /* pause() never restarts */
            if (current->killed) { ret = -EINTR; break; }
            sleep_on(&pause_chan);
        }
        break;
    }
    case LINUX_SYS_ioctl: {
        struct file *f = lx_getf(a1);
        if (!f) { ret = -EBADF; break; }
        if (pty_is(f)) { ret = pty_ioctl(f, a2, a3); file_close(f); break; }
        if (snd_is(f)) { ret = snd_ioctl(f, a2, a3); file_close(f); break; }
        if (dri_is(f)) { ret = dri_ioctl(f, a2, a3); file_close(f); break; }
        if (a2 == 0x40086200UL && f->fops && f->fops->get_shm) {   /* DMA_BUF_IOCTL_SYNC on a PRIME memfd */
            extern void nvidia_dmabuf_read_begin(void);
            nvidia_dmabuf_read_begin();
            file_close(f); ret = 0; break;
        }
        if (f->sock) { ret = lx_inet_ioctl(f, a2, a3); file_close(f); break; }
        if (f->pipe && (a2 == 0x541B || a2 == 0x5421)) {      /* FIONREAD / FIONBIO on a pipe */
            /* The JDK's FileInputStream.available() asks FIONREAD on pipes and, when that fails, falls back to
             * lseek(), which fails with ESPIPE: "java.io.IOException: Illegal seek". That aborted Prism's launch
             * helper (NewLaunch EntryPoint reads the launch parameters from its stdin pipe) right after start. */
            if (!lok(a3, 4, a2 == 0x541B)) { file_close(f); ret = -EFAULT; break; }
            if (a2 == 0x541B)
                *(int *)a3 = (int)pipe_avail(f->pipe);
            else if (*(int *)a3)
                f->flags |= O_NONBLOCK;
            else
                f->flags &= ~O_NONBLOCK;
            file_close(f);
            ret = 0;
            break;
        }
        if (unix_is(f) && (a2 == 0x541B || a2 == 0x5421)) {   /* FIONREAD / FIONBIO */
            if (!lok(a3, 4, a2 == 0x541B)) { file_close(f); ret = -EFAULT; break; }
            if (a2 == 0x541B)
                *(int *)a3 = (int)unix_nread(f);
            else if (*(int *)a3)
                f->flags |= O_NONBLOCK;
            else
                f->flags &= ~O_NONBLOCK;
            file_close(f);
            ret = 0;
            break;
        }
        if (a2 == LINUX_TIOCGWINSZ) {
            /* Both structs start with two little-endian u16 (ws_row, ws_col); the Monis
             * ioctl writes those straight into the caller's (user) buffer, which is at
             * least as big as struct winsize, then we widen it in place. */
            if (!lok(a3, sizeof(struct linux_winsize), true)) { file_close(f); ret = -EFAULT; break; }
            if (!f->ino || !f->ino->dev || !f->ino->dev->ioctl) { file_close(f); ret = -ENOTTY; break; }
            int r1 = f->ino->dev->ioctl(f, TIOCGWINSZ, a3);
            if (r1 < 0) { file_close(f); ret = r1; break; }
            struct winsize mw = *(struct winsize *)a3;
            struct linux_winsize lw = { mw.ws_row, mw.ws_col, 0, 0 };
            memcpy((void *)a3, &lw, sizeof lw);
            ret = 0;
        } else if (a2 == LINUX_TCGETS) {
            if (!lok(a3, sizeof(struct linux_termios), true)) { file_close(f); ret = -EFAULT; break; }
            if (!f->ino || !f->ino->dev || !f->ino->dev->ioctl) { file_close(f); ret = -ENOTTY; break; }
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
        } else if (a2 == LINUX_TCSETS || a2 == LINUX_TCSETSW || a2 == LINUX_TCSETSF) {
            if (!lok(a3, sizeof(struct linux_termios), false)) { file_close(f); ret = -EFAULT; break; }
            if (!f->ino || !f->ino->dev || !f->ino->dev->ioctl) { file_close(f); ret = -ENOTTY; break; }
            struct linux_termios t = *(struct linux_termios *)a3;
            uint32_t mode = 0;
            if (t.c_lflag & 0x8) mode |= TTY_ECHO;
            if (t.c_lflag & 0x2) mode |= TTY_CANON;
            if (t.c_lflag & 0x1) mode |= TTY_ISIG;
            int r1 = f->ino->dev->ioctl(f, TIOCSMODE, mode);
            ret = (r1 < 0) ? r1 : 0;
        } else if (a2 == LINUX_TIOCGPGRP) {
            if (!lok(a3, sizeof(int), true)) { file_close(f); ret = -EFAULT; break; }
            if (!f->ino || !f->ino->dev || !f->ino->dev->ioctl) { file_close(f); ret = -ENOTTY; break; }
            ret = f->ino->dev->ioctl(f, TIOCGPGRP, a3);
        } else if (a2 == LINUX_TIOCSPGRP) {
            if (!lok(a3, sizeof(int), false)) { file_close(f); ret = -EFAULT; break; }
            if (!f->ino || !f->ino->dev || !f->ino->dev->ioctl) { file_close(f); ret = -ENOTTY; break; }
            ret = f->ino->dev->ioctl(f, TIOCSPGRP, (uint64_t)*(int *)a3);
        } else {
            ret = -ENOTTY;
        }
        file_close(f);
        break;
    }
    case LINUX_SYS_fadvise64:
    case 187:   /* readahead */
        ret = 0;
        break;
    case 118:   /* getresuid(ruid, euid, suid) */
    case 120:   /* getresgid */
        if (!lok(a1, 4, true) || !lok(a2, 4, true) || !lok(a3, 4, true)) { ret = -EFAULT; break; }
        *(uint32_t *)a1 = *(uint32_t *)a2 = *(uint32_t *)a3 = 0;
        ret = 0;
        break;
    case 74:    /* fsync */
    case 75:    /* fdatasync */
    case 141:   /* setpriority */
        ret = 0;
        break;
    case 140:   /* getpriority: nice 0 */
        ret = 20;
        break;
    case 229:   /* clock_getres: 1 ms */
        if (a2) {
            if (!lok(a2, sizeof(struct linux_timespec), true)) { ret = -EFAULT; break; }
            struct linux_timespec ts = { 0, 1000000 };
            memcpy((void *)a2, &ts, sizeof ts);
        }
        ret = 0;
        break;
    case 142:   /* sched_setparam */
    case 144:   /* sched_setscheduler */
        /* Accepted and ignored: everything runs as ordinary time-sharing. Qt asks for an explicit priority when it
         * starts a QThread with one (Prism's launch thread); glibc applies it in the new thread through this call
         * and makes pthread_create fail with the error, so "Function not implemented" killed every game launch. */
        ret = 0;
        break;
    case 143:   /* sched_getparam: priority 0 */
        if (a2) {
            if (!lok(a2, 4, true)) { ret = -EFAULT; break; }
            *(int32_t *)a2 = 0;
        }
        ret = 0;
        break;
    case 145:   /* sched_getscheduler: SCHED_OTHER */
        ret = 0;
        break;
    case 146:   /* sched_get_priority_max */
        ret = ((int)a1 == 1 || (int)a1 == 2) ? 99 : 0;
        break;
    case 147:   /* sched_get_priority_min */
        ret = ((int)a1 == 1 || (int)a1 == 2) ? 1 : 0;
        break;
    case LINUX_SYS_prctl:
        /* PR_SET_NAME / PR_GET_NAME for real (16-byte comm buffer); PR_SET_VMA
         * (anonymous VMA names glibc sets) is accepted and ignored. */
        if (a1 == 15) {
            if (!lok(a2, 16, false)) { ret = -EFAULT; break; }
            char nm[16];
            for (int i = 0; i < 15; i++) { nm[i] = ((const char *)a2)[i]; if (!nm[i]) { nm[15] = 0; break; } }
            nm[15] = 0;
            strlcpy(current->name, nm, sizeof current->name);
            ret = 0;
        } else if (a1 == 16) {
            if (!lok(a2, 16, true)) { ret = -EFAULT; break; }
            char *d = (char *)a2;
            size_t i = 0;
            for (; i < 15 && current->name[i]; i++) d[i] = current->name[i];
            d[i] = 0;
            ret = 0;
        } else if (a1 == 0x53564d41) {
            ret = 0;
        } else if (a1 == 38 || a1 == 4 || a1 == 29 || a1 == 36 || a1 == 0x59616d61) {
            ret = 0;            /* NO_NEW_PRIVS, SET_DUMPABLE, TIMERSLACK, CHILD_SUBREAPER, SET_PTRACER (WP-208) */
        } else if (a1 == 39 || a1 == 3) {
            ret = 1;            /* GET_NO_NEW_PRIVS, GET_DUMPABLE */
        } else if (a1 == 21) {
            ret = 0;            /* PR_GET_SECCOMP: not filtered */
        } else {
            ret = -EINVAL;
        }
        break;
    case LINUX_SYS_madvise:
        ret = 0;
        break;
    case 317:                   /* seccomp(): no filters on Monis; Firefox's probe accepts EINVAL (WP-208) */
        ret = -EINVAL;
        break;
    case 272:                   /* unshare(): no namespaces */
    case 308:                   /* setns() */
        ret = -EPERM;
        break;
    case LINUX_SYS_arch_prctl:
        if (a1 == LINUX_ARCH_SET_FS) {
            current->fs_base = a2;
            wrmsr(0xC0000100, a2);
            ret = 0;
        } else if (a1 == 0x1001) {                 /* ARCH_SET_GS */
            current->gs_base = a2;
            wrmsr(0xC0000102, a2);                   /* KERNEL_GS_BASE: the user GS base while in the kernel */
            ret = 0;
        } else if (a1 == 0x1004) {                 /* ARCH_GET_GS */
            current->gs_base = rdmsr(0xC0000102);
            ret = lok(a2, 8, true) ? (*(uint64_t *)a2 = current->gs_base, 0) : -EFAULT;
        } else if (a1 == LINUX_ARCH_GET_FS) {
            ret = lok(a2, 8, true) ? (*(uint64_t *)a2 = current->fs_base, 0) : -EFAULT;
        } else {
            ret = -EINVAL;
        }
        break;
    case LINUX_SYS_set_tid_address:
        current->clear_child_tid = a1;
        ret = current->pid;
        break;
    case LINUX_SYS_exit:
        task_exit((int)a1);      /* exits only the calling thread (WP-195) */
        return; /* unreachable */
    case LINUX_SYS_exit_group:
        proc_exit_group((int)a1);
        return; /* unreachable */
    case LINUX_SYS_getpid:
        ret = current->tgid;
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
        uint64_t ms = (a1 == 0 || a1 == 5) ? lx_rt_ms() : timer_ticks();
        struct linux_timespec ts = { (int64_t)(ms / 1000), (int64_t)(ms % 1000) * 1000000 };
        memcpy((void *)a2, &ts, sizeof ts);
        ret = 0;
        break;
    }
    case LINUX_SYS_membarrier: { /* membarrier(cmd, flags, cpu_id): cross-CPU core-serializing barrier for OpenJDK 21 / LLVM */
        int cmd = (int)a1;
        unsigned flags = (unsigned)a2;
        if (flags != 0) { ret = -EINVAL; break; }
        const int mask = 1 | 8 | 16 | 32 | 64;
        if (cmd == 0) { ret = mask; break; }
        if (cmd == 16 || cmd == 64) { ret = 0; break; }
        if (cmd == 1 || cmd == 8 || cmd == 32) {
            extern int ncpu_slots;
            int me = this_cpu()->id;
            uint64_t my_pml4 = current->mm ? current->mm->pml4 : 0;
            for (int i = 0; i < ncpu_slots; i++) {
                if (i == me || !cpus[i].online)
                    continue;
                struct task *ct = cpus[i].cur;
                if (cmd == 1 || (my_pml4 && ct && ct->mm && ct->mm->pml4 == my_pml4))
                    smp_call_on_cpu(i, membarrier_ipi_nop, NULL, true);
            }
            __asm__ volatile("mfence" ::: "memory");
            ret = 0;
            break;
        }
        ret = -EINVAL;
        break;
    }
    case LINUX_SYS_getrandom: {
        if (!lok(a1, a2, true)) { ret = -EFAULT; break; }
        uint8_t *buf = (uint8_t *)a1;
        /* One persistent xorshift state stirred with the TSC: two callers with the same
         * tick and buffer address must not get the same bytes (Firefox's mojo port
         * names collided with the old per-call LCG). */
        static uint64_t rs = 0x9E3779B97F4A7C15ULL;
        for (uint64_t i = 0; i < a2; i++) {
            rs ^= rdtsc() + timer_ticks();
            rs ^= rs << 13;
            rs ^= rs >> 7;
            rs ^= rs << 17;
            buf[i] = (uint8_t)((rs * 0x2545F4914F6CDD1DULL) >> 56);
        }
        ret = (int64_t)a2;
        break;
    }
    case LINUX_SYS_prlimit64:
        if (a4 && lok(a4, 16, true)) {
            uint64_t *o = (uint64_t *)a4;
            o[0] = o[1] = ~0ULL;                    /* RLIM_INFINITY */
            if ((int)a2 == 7)                       /* RLIMIT_NOFILE: a child that closes fds up to the
                                                     * limit must not spin for 2^63 iterations */
                o[0] = o[1] = MAX_FDS;
            else if ((int)a2 == 3)                  /* RLIMIT_STACK */
                o[0] = 8ULL << 20;
        }
        ret = 0;
        break;
    case LINUX_SYS_getcwd: {
        char tmp[PATH_MAX];
        int len = vfs_getpath(current->fs->cwd ? current->fs->cwd : vfs_root(), tmp, sizeof tmp);
        if (len < 0) { ret = len; break; }
        if ((uint64_t)len + 1 > a2) { ret = -ERANGE; break; }
        if (!lok(a1, (uint64_t)len + 1, true)) { ret = -EFAULT; break; }
        memcpy((void *)a1, tmp, (size_t)len + 1);
        ret = (int64_t)(len + 1);
        break;
    }
    case LINUX_SYS_fork:
    case LINUX_SYS_vfork:
        ret = proc_fork();
        break;
    case LINUX_SYS_clone:
        ret = proc_clone(a1, a2, a3, a4, a5);
        break;
    case LINUX_SYS_execve: {
        char path[PATH_MAX], rpath[PATH_MAX];
        int err = lx_copy_path(path, a1);
        if (err) { ret = err; break; }
        lx_resolve_path(path, rpath, sizeof rpath);
        int argc = 0;
        err = a2 ? lx_copy_argv(a2, &argc) : 0;
        if (err) { ret = err; break; }
        for (int i = 0; i < MAX_FDS; i++)
            if (fd_get_cloexec(current->files, (uint64_t)i)) {
                uint64_t ffl = spin_lock_irqsave(&current->files->lock);
                struct file *cf = current->files->fds[i];
                current->files->fds[i] = NULL;
                spin_unlock_irqrestore(&current->files->lock, ffl);
                if (cf) file_close(cf);
                fd_set_cloexec(current->files, (uint64_t)i, false);
            }
        int envc = 0;
        err = a3 ? lx_copy_envp(a3, &envc) : 0;
        if (err) { ret = err; break; }
        ret = proc_exec(rpath, lx_argv, argc, lx_envp, envc);
        break;
    }
    case LINUX_SYS_wait4: {
        int status = 0;
        int r1 = proc_waitpid((int)(int64_t)a1, &status, (int)a3);
        if (r1 >= 0 && a2 && lok(a2, 4, true))
            *(int *)a2 = status;
        ret = r1;
        break;
    }
    case 247: {     /* waitid(idtype, id, siginfo *, options, rusage *): Qt (forkfd) learns about exited children through it */
        int idtype = (int)a1;
        int opts = (int)a4;
        if (!(opts & 4)) { ret = -EINVAL; break; }                       /* only WEXITED is supported */
        if (idtype > 2) { ret = -EINVAL; break; }
        int wpid = (idtype == 1) ? (int)a2 : -1;                          /* P_PID, else any child */
        int status = 0;
        int r1 = proc_waitpid(wpid, &status, (opts & 1) | (opts & 0x01000000));
        if (r1 < 0) { ret = r1; break; }
        if (a3) {
            if (!lok(a3, 128, true)) { ret = -EFAULT; break; }
            memset((void *)a3, 0, 128);
            if (r1 > 0) {
                int *si = (int *)a3;
                bool sig = (status & 0x7f) != 0;
                si[0] = 17;                                               /* si_signo = SIGCHLD */
                si[2] = sig ? ((status & 0x80) ? 3 : 2) : 1;              /* si_code: CLD_DUMPED / CLD_KILLED / CLD_EXITED */
                si[4] = r1;                                               /* si_pid */
                si[5] = 0;                                                /* si_uid */
                si[6] = sig ? (status & 0x7f) : ((status >> 8) & 0xff);   /* si_status */
            }
        }
        ret = 0;
        break;
    }
    case LINUX_SYS_kill:
        ret = ((int64_t)a1 < 0) ? proc_kill_group(-(int)(int64_t)a1, (int)a2) : proc_kill((int)a1, (int)a2);
        break;
    case LINUX_SYS_tgkill:
        ret = proc_tgkill((int)a1, (int)a2, (int)a3);
        break;
    case LINUX_SYS_tkill:
        ret = proc_tkill((int)a1, (int)a2);
        break;
    case LINUX_SYS_futex: {
        int op = (int)a2 & ~(LINUX_FUTEX_PRIVATE_FLAG | LINUX_FUTEX_CLOCK_REALTIME);
        switch (op) {
        case LINUX_FUTEX_WAIT:
        case LINUX_FUTEX_WAIT_BITSET: {
            bool has_to = false;
            uint64_t deadline = 0;
            if (a4) {
                if (!lok(a4, sizeof(struct linux_timespec), false)) { ret = -EFAULT; break; }
                struct linux_timespec ts = *(struct linux_timespec *)a4;
                if (ts.tv_sec < 0 || ts.tv_nsec < 0 || ts.tv_nsec >= 1000000000) { ret = -EINVAL; break; }
                uint64_t ms = (uint64_t)ts.tv_sec * 1000 + (uint64_t)ts.tv_nsec / 1000000;
                /* WAIT: relative -> deadline; WAIT_BITSET: already an absolute
                 * CLOCK_MONOTONIC deadline (WP-195). */
                if (op == LINUX_FUTEX_WAIT) {
                    deadline = timer_ticks() + ms;
                } else if (a2 & LINUX_FUTEX_CLOCK_REALTIME) {
                    uint64_t rt = lx_rt_ms();
                    deadline = timer_ticks() + (ms > rt ? ms - rt : 0);
                } else {
                    deadline = ms;
                }
                has_to = true;
            }
            uint32_t bitset = (op == LINUX_FUTEX_WAIT_BITSET && (uint32_t)a6) ? (uint32_t)a6
                                                                               : LINUX_FUTEX_BITSET_MATCH_ANY;
            ret = futex_wait(a1, (uint32_t)a3, bitset, has_to, deadline, !!(a2 & LINUX_FUTEX_PRIVATE_FLAG));
            break;
        }
        case LINUX_FUTEX_WAKE:
            ret = futex_wake(a1, (int)a3, LINUX_FUTEX_BITSET_MATCH_ANY, !!(a2 & LINUX_FUTEX_PRIVATE_FLAG));
            break;
        case LINUX_FUTEX_WAKE_BITSET:
            ret = futex_wake(a1, (int)a3, (uint32_t)a6 ? (uint32_t)a6 : LINUX_FUTEX_BITSET_MATCH_ANY, !!(a2 & LINUX_FUTEX_PRIVATE_FLAG));
            break;
        case LINUX_FUTEX_REQUEUE:
            ret = futex_requeue(a1, (int)a3, a5, (int)a4, false, 0, !!(a2 & LINUX_FUTEX_PRIVATE_FLAG));
            break;
        case LINUX_FUTEX_CMP_REQUEUE:
            ret = futex_requeue(a1, (int)a3, a5, (int)a4, true, (uint32_t)a6, !!(a2 & LINUX_FUTEX_PRIVATE_FLAG));
            break;
        default:
            ret = -ENOSYS;      /* FUTEX_WAKE_OP and the PI ops: unused by our tests */
        }
        break;
    }
    case LINUX_SYS_set_robust_list:
        ret = 0;                /* stored nowhere: no robust-futex-on-crash recovery, just accept it */
        break;
    case LINUX_SYS_sched_getaffinity:
        if (!lok(a3, 8, true)) { ret = -EFAULT; break; }
        ret = sched_getaffinity((int)a1, (size_t)a2, (uint64_t *)a3);
        break;
    case LINUX_SYS_sched_setaffinity:
        if (!lok(a3, 8, false)) { ret = -EFAULT; break; }
        ret = sched_setaffinity((int)a1, (size_t)a2, (const uint64_t *)a3);
        break;
    case LINUX_SYS_getcpu:
        if (a1 && lok(a1, 4, true)) *(uint32_t *)a1 = (uint32_t)this_cpu()->id;
        if (a2 && lok(a2, 4, true)) *(uint32_t *)a2 = 0;
        ret = 0;
        break;
    case LINUX_SYS_lstat:
        ret = do_stat_path(a1, a2, false);
        break;
    case LINUX_SYS_fcntl: {
        struct file *f = lx_getf(a1);
        if (!f) { ret = -EBADF; break; }
        switch (a2) {
        case LINUX_F_GETFD:
            ret = fd_get_cloexec(current->files, a1);
            break;
        case LINUX_F_SETFD:
            fd_set_cloexec(current->files, a1, a3 & LINUX_FD_CLOEXEC);
            ret = 0;
            break;
        case LINUX_F_GETFL:
            ret = f->flags;
            break;
        case LINUX_F_SETFL:
            f->flags = (f->flags & ~(LINUX_O_NONBLOCK | O_APPEND)) | ((int)a3 & (LINUX_O_NONBLOCK | O_APPEND));
            ret = 0;
            break;
        case LINUX_F_DUPFD:
        case LINUX_F_DUPFD_CLOEXEC: {
            int nfd = -1;
            uint64_t ffl = spin_lock_irqsave(&current->files->lock);
            for (uint64_t i = a3; i < MAX_FDS; i++)
                if (!current->files->fds[i]) { nfd = (int)i; break; }
            if (nfd >= 0) {
                current->files->fds[nfd] = file_dup(f);
                fd_set_cloexec(current->files, (uint64_t)nfd, a2 == LINUX_F_DUPFD_CLOEXEC);
            }
            spin_unlock_irqrestore(&current->files->lock, ffl);
            ret = nfd < 0 ? -EMFILE : nfd;
            break;
        }
        case 5: case 6: case 7:          /* F_GETLK, F_SETLK, F_SETLKW */
        case 36: case 37: case 38:       /* F_OFD_GETLK, F_OFD_SETLK, F_OFD_SETLKW */
            ret = lx_fcntl_lock(f, a2, a3);
            break;
        default:
            ret = lx_fcntl_ext(f, a2, a3);
        }
        file_close(f);
        break;
    }
    case LINUX_SYS_access: {
        char path[PATH_MAX];
        int err = lx_copy_path(path, a1);
        if (err) { ret = err; break; }
        struct inode *ino = lx_lookup(path, &err);
        ret = ino ? 0 : err;
        break;
    }
    case 439: /* faccessat2(dirfd, path, mode, flags) */
    case LINUX_SYS_faccessat: {
        char path[PATH_MAX];
        int err = lx_copy_path_at((int64_t)a1, path, a2);
        if (err) { ret = err; break; }
        struct inode *ino = lx_lookup(path, &err);
        ret = ino ? 0 : err;
        break;
    }
    case 280: /* utimensat(dirfd, path, times, flags) */
    case 251: /* ioprio_get */
    case 252: /* ioprio_set */
        ret = 0;
        break;
    case LINUX_SYS_chdir: {
        char path[PATH_MAX];
        int err = lx_copy_path(path, a1);
        if (err) { ret = err; break; }
        struct inode *ino = vfs_lookup(path, &err);
        if (!ino) { ret = err; break; }
        if (!S_ISDIR(ino->mode)) { ret = -ENOTDIR; break; }
        current->fs->cwd = ino;
        ret = 0;
        break;
    }
    case LINUX_SYS_fchdir: {
        struct file *f = lx_getf(a1);
        if (!f || !f->ino) { if (f) file_close(f); ret = -EBADF; break; }
        if (!S_ISDIR(f->ino->mode)) { file_close(f); ret = -ENOTDIR; break; }
        current->fs->cwd = f->ino;
        file_close(f);
        ret = 0;
        break;
    }
    case LINUX_SYS_mkdir: {
        char path[PATH_MAX];
        int err = lx_copy_path(path, a1);
        ret = err ? err : lx_mkdir(path);
        break;
    }
    case LINUX_SYS_mkdirat: {
        char path[PATH_MAX];
        int err = lx_copy_path_at((int64_t)a1, path, a2);
        ret = err ? err : lx_mkdir(path);
        break;
    }
    case LINUX_SYS_rmdir:
    case LINUX_SYS_unlink: {
        char path[PATH_MAX];
        int err = lx_copy_path(path, a1);
        ret = err ? err : lx_unlink(path);
        break;
    }
    case LINUX_SYS_unlinkat: {
        char path[PATH_MAX];
        int err = lx_copy_path_at((int64_t)a1, path, a2);
        ret = err ? err : lx_unlink(path);
        break;
    }
    case LINUX_SYS_rename:
    case LINUX_SYS_renameat:
    case LINUX_SYS_renameat2: {
        int64_t odfd = n == LINUX_SYS_rename ? LINUX_AT_FDCWD : (int64_t)a1;
        uint64_t op = n == LINUX_SYS_rename ? a1 : a2;
        int64_t ndfd = n == LINUX_SYS_rename ? LINUX_AT_FDCWD : (int64_t)a3;
        uint64_t np = n == LINUX_SYS_rename ? a2 : a4;
        char oldp[PATH_MAX], newp[PATH_MAX];
        int err = lx_copy_path_at(odfd, oldp, op);
        if (!err) err = lx_copy_path_at(ndfd, newp, np);
        ret = err ? err : lx_rename(oldp, newp);
        break;
    }
    case LINUX_SYS_umask: {
        uint32_t old = current->fs->umask;
        current->fs->umask = (uint32_t)a1 & 0777;
        ret = old;
        break;
    }
    case LINUX_SYS_pread64:
    case LINUX_SYS_pwrite64: {
        struct file *f = lx_getf(a1);
        if (!f) { ret = -EBADF; break; }
        bool w = (n == LINUX_SYS_pwrite64);
        if (!lok(a2, a3, w)) { file_close(f); ret = -EFAULT; break; }
        int64_t saved = (int64_t)f->off;
        int64_t s1 = vfs_seek(f, (int64_t)a4, SEEK_SET);
        if (s1 < 0) { file_close(f); ret = s1; break; }
        ret = w ? vfs_write(f, (const void *)a2, a3) : vfs_read(f, (void *)a2, a3);
        vfs_seek(f, saved, SEEK_SET);
        file_close(f);
        break;
    }
    case LINUX_SYS_readv: {
        struct file *f = lx_getf(a1);
        if (!f) { ret = -EBADF; break; }
        if (!lok(a2, a3 * 16, true)) { file_close(f); ret = -EFAULT; break; }
        const struct { uint64_t base; uint64_t len; } *iov = (const void *)a2;
        int64_t total = 0;
        for (uint64_t i = 0; i < a3; i++) {
            if (!iov[i].len)
                continue;
            if (!lok(iov[i].base, iov[i].len, true)) { total = total ? total : -EFAULT; break; }
            ssize_t r1 = vfs_read(f, (void *)iov[i].base, iov[i].len);
            if (r1 < 0) { total = total ? total : r1; break; }
            total += r1;
            if ((size_t)r1 < iov[i].len)
                break;
        }
        file_close(f);
        ret = total;
        break;
    }
    case LINUX_SYS_dup: {
        struct file *f = lx_getf(a1);
        if (!f) { ret = -EBADF; break; }
        int nfd = fd_alloc(current, f);
        if (nfd < 0)
            file_close(f);
        ret = nfd;
        break;
    }
    case LINUX_SYS_dup2:
    case LINUX_SYS_dup3: {
        struct file *f = lx_getf(a1);
        if (!f) { ret = -EBADF; break; }
        if (a2 >= MAX_FDS) { file_close(f); ret = -EBADF; break; }
        if (a1 == a2) { file_close(f); ret = (n == LINUX_SYS_dup3) ? -EINVAL : (int64_t)a2; break; }
        {
            uint64_t ffl = spin_lock_irqsave(&current->files->lock);
            struct file *old = current->files->fds[a2];
            current->files->fds[a2] = f;
            fd_set_cloexec(current->files, a2, n == LINUX_SYS_dup3 && (a3 & 02000000));
            spin_unlock_irqrestore(&current->files->lock, ffl);
            if (old)
                file_close(old);
        }
        ret = (int64_t)a2;
        break;
    }
    case LINUX_SYS_pipe:
    case LINUX_SYS_pipe2: {
        if (!lok(a1, 8, true)) { ret = -EFAULT; break; }
        struct file *rd, *wr;
        int err = pipe_create(&rd, &wr);
        if (err) { ret = err; break; }
        int rfd = fd_alloc(current, rd), wfd = fd_alloc(current, wr);
        if (rfd < 0 || wfd < 0) {
            uint64_t ffl = spin_lock_irqsave(&current->files->lock);
            if (rfd >= 0) current->files->fds[rfd] = NULL;
            if (wfd >= 0) current->files->fds[wfd] = NULL;
            spin_unlock_irqrestore(&current->files->lock, ffl);
            file_close(rd); file_close(wr);
            ret = -EMFILE; break;
        }
        if (n == LINUX_SYS_pipe2) {
            if (a2 & 02000000) { fd_set_cloexec(current->files, (uint64_t)rfd, true); fd_set_cloexec(current->files, (uint64_t)wfd, true); }
            if (a2 & 04000) { rd->flags |= O_NONBLOCK; wr->flags |= O_NONBLOCK; }
        } else {
            fd_set_cloexec(current->files, (uint64_t)rfd, false);
            fd_set_cloexec(current->files, (uint64_t)wfd, false);
        }
        ((int *)a1)[0] = rfd;
        ((int *)a1)[1] = wfd;
        ret = 0;
        break;
    }
    case LINUX_SYS_getppid:
        ret = current->ppid;
        break;
    case LINUX_SYS_getpgid: {
        struct task *t = a1 ? task_find((int)a1) : current;
        ret = t ? t->pgid : -ESRCH;
        break;
    }
    case LINUX_SYS_setpgid: {
        struct task *t = a1 ? task_find((int)a1) : current;
        if (!t) { ret = -ESRCH; break; }
        t->pgid = a2 ? (int)a2 : t->pid;
        ret = 0;
        break;
    }
    case LINUX_SYS_getpgrp:
        ret = current->pgid;
        break;
    case LINUX_SYS_setsid:
        current->pgid = current->pid;
        ret = current->pid;
        break;
    case LINUX_SYS_sysinfo: {
        if (!lok(a1, sizeof(struct linux_sysinfo), true)) { ret = -EFAULT; break; }
        struct linux_sysinfo si;
        memset(&si, 0, sizeof si);
        si.uptime = (int64_t)(timer_ticks() / 1000);
        si.totalram = pmm_total_pages() * 4096ULL;
        si.freeram = pmm_free_pages() * 4096ULL;
        si.mem_unit = 1;
        si.procs = (uint16_t)task_count();
        memcpy((void *)a1, &si, sizeof si);
        ret = 0;
        break;
    }
    case LINUX_SYS_nanosleep: {
        static char nanosleep_chan;
        if (!lok(a1, sizeof(struct linux_timespec), false)) { ret = -EFAULT; break; }
        struct linux_timespec ts = *(struct linux_timespec *)a1;
        uint64_t until = timer_ticks() + (uint64_t)ts.tv_sec * 1000 + (uint64_t)ts.tv_nsec / 1000000;
        ret = 0;
        while (timer_ticks() < until && !current->killed) {
            if (signal_check_interrupt_ret2(-EINTR, false)) { ret = -EINTR; break; }   /* always EINTR+remaining, no auto-restart */
            current->wake_tick = until;
            sleep_on(&nanosleep_chan);
        }
        current->wake_tick = 0;
        if (ret == 0 && current->killed)
            ret = -EINTR;
        uint64_t now = timer_ticks();
        uint64_t rem_ms = (now < until) ? (until - now) : 0;
        if (a2 && lok(a2, sizeof(struct linux_timespec), true)) {
            struct linux_timespec rem = { (int64_t)(rem_ms / 1000), (int64_t)(rem_ms % 1000) * 1000000 };
            memcpy((void *)a2, &rem, sizeof rem);
        }
        break;
    }
    case LINUX_SYS_clock_nanosleep: {
        if (!lok(a3, sizeof(struct linux_timespec), false)) { ret = -EFAULT; break; }
        struct linux_timespec ts = *(struct linux_timespec *)a3;
        uint64_t cms = (uint64_t)ts.tv_sec * 1000 + (uint64_t)ts.tv_nsec / 1000000;
        if (a2 & 1) {   /* TIMER_ABSTIME */
            uint64_t now = (a1 == 0 || a1 == 5) ? lx_rt_ms() : timer_ticks();
            cms = cms > now ? cms - now : 0;
        }
        if (cms)
            sleep_ms(cms);
        ret = 0;
        break;
    }
    case LINUX_SYS_sched_yield:
        schedule();
        ret = 0;
        break;
    case LINUX_SYS_gettimeofday: {
        if (a1 && lok(a1, sizeof(struct linux_timeval), true)) {
            uint64_t ms = lx_rt_ms();
            struct linux_timeval tv = { (int64_t)(ms / 1000), (int64_t)(ms % 1000) * 1000 };
            memcpy((void *)a1, &tv, sizeof tv);
        }
        ret = 0;
        break;
    }
    case LINUX_SYS_time: {
        int64_t sec = (int64_t)(lx_rt_ms() / 1000);
        if (a1 && lok(a1, 8, true))
            *(int64_t *)a1 = sec;
        ret = sec;
        break;
    }
    case LINUX_SYS_times: {
        if (a1 && lok(a1, sizeof(struct linux_tms), true))
            memset((void *)a1, 0, sizeof(struct linux_tms));
        ret = (int64_t)(timer_ticks() / 10);
        break;
    }
    case LINUX_SYS_getrusage:
        if (a2 && lok(a2, sizeof(struct linux_rusage), true))
            memset((void *)a2, 0, sizeof(struct linux_rusage));
        ret = 0;
        break;
    case LINUX_SYS_statfs:
    case LINUX_SYS_fstatfs: {
        uint64_t bufp = a2;
        if (n == LINUX_SYS_statfs) bufp = a2; /* path in a1, buf in a2 already */
        if (!lok(bufp, sizeof(struct linux_statfs), true)) { ret = -EFAULT; break; }
        struct linux_statfs sf;
        memset(&sf, 0, sizeof sf);
        sf.f_type = 0x4d6f6e73; /* "Mons" */
        sf.f_bsize = 4096;
        sf.f_blocks = sf.f_bfree = sf.f_bavail = 1u << 20;
        sf.f_files = sf.f_ffree = 1u << 16;
        sf.f_namelen = NAME_MAX;
        memcpy((void *)bufp, &sf, sizeof sf);
        ret = 0;
        break;
    }
    default:
        if (lx_ext_syscall(r, &ret))
            break;
        log_unimplemented(n);
        ret = -ENOSYS;
        break;
    }
done:
    r->rax = (uint64_t)ret;
    return;
no_rax:
    return;   /* rt_sigreturn already rebuilt every field of `r`, rax included */
}
