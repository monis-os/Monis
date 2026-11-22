/* Linux personality: symlinks, readlink, statx and the generated /proc/self
 * entries (exe, cwd, fd/N, maps) - WP-203 step 5. */
#include "arch.h"
#include "lib.h"
#include "usb.h"
#include "sched.h"
#include "fs.h"
#include "mm.h"
#include "linux.h"
#include "linux_abi.h"
#include "linux_ext.h"
#include "monis/abi.h"

#define lok lx_ok

/* ---- /proc/self ---- */

/* If path is /proc/self/<rest>, /proc/thread-self/<rest> or /proc/<own tgid>/<rest>,
 * returns <rest> (possibly ""), else NULL. */
static const char *proc_rest(const char *path)
{
    if (strncmp(path, "/proc/", 6))
        return NULL;
    const char *p = path + 6;
    if (!strncmp(p, "self", 4) && (p[4] == '/' || !p[4]))
        return p[4] ? p + 5 : p + 4;
    if (!strncmp(p, "thread-self", 11) && (p[11] == '/' || !p[11]))
        return p[11] ? p + 12 : p + 11;
    uint64_t v = 0;
    const char *q = p;
    while (*q >= '0' && *q <= '9')
        v = v * 10 + (uint64_t)(*q++ - '0');
    if (q != p && v == (uint64_t)current->tgid && (*q == '/' || !*q))
        return *q ? q + 1 : q;
    return NULL;
}

static struct file *proc_fd(const char *rest, int *err)
{
    if (strncmp(rest, "fd/", 3)) {
        *err = -ENOENT;
        return NULL;
    }
    uint64_t v = 0;
    const char *q = rest + 3;
    if (!*q) {
        *err = -ENOENT;
        return NULL;
    }
    while (*q >= '0' && *q <= '9')
        v = v * 10 + (uint64_t)(*q++ - '0');
    if (*q) {
        *err = -ENOENT;
        return NULL;
    }
    struct file *f = lx_getf(v);
    if (!f)
        *err = -ENOENT;
    return f;
}

struct inode *lx_proc_lookup(const char *path, int *err)
{
    const char *rest = proc_rest(path);
    if (!rest)
        return NULL;
    if (!strcmp(rest, "exe") && current->exe[0])
        return vfs_lookup(current->exe, err);
    if (!strcmp(rest, "cwd"))
        return current->fs->cwd ? current->fs->cwd : vfs_root();
    if (!strcmp(rest, "root"))
        return vfs_root();
    if (!strncmp(rest, "fd/", 3)) {
        struct file *f = proc_fd(rest, err);
        struct inode *ino = f ? f->ino : NULL;
        if (f) file_close(f);
        return ino;
    }
    return NULL;
}

struct text { char *buf; size_t len; };

static ssize_t text_read(struct file *f, void *buf, size_t n)
{
    struct text *t = f->priv;
    if (f->off >= t->len)
        return 0;
    if (n > t->len - f->off)
        n = t->len - f->off;
    memcpy(buf, t->buf + f->off, n);
    f->off += n;
    return (ssize_t)n;
}

static uint64_t text_size(struct file *f)
{
    return ((struct text *)f->priv)->len;
}

static void text_release(struct file *f)
{
    struct text *t = f->priv;
    kfree(t->buf);
    kfree(t);
}

static const struct fops text_fops = { text_read, NULL, NULL, text_release, S_IFREG, text_size, NULL };

static struct file *text_file(char *buf, size_t len)
{
    struct text *t = kzalloc(sizeof *t);
    struct file *f = kzalloc(sizeof *f);
    if (!t || !f) {
        kfree(t);
        kfree(f);
        kfree(buf);
        return NULL;
    }
    t->buf = buf;
    t->len = len;
    f->fops = &text_fops;
    f->priv = t;
    f->refs = 1;
    f->flags = O_RDONLY;
    return f;
}

static struct file *proc_maps(void)
{
    uint64_t fl = mm_lock(current->mm);
    size_t cnt = 0;
    for (struct vma *v = current->mm->vmas; v; v = v->next)
        cnt++;
    mm_unlock(current->mm, fl);
    size_t cap = (cnt + 1) * 320;
    char *buf = kmalloc(cap);
    if (!buf)
        return NULL;
    fl = mm_lock(current->mm);
    size_t pos = 0;
    for (struct vma *v = current->mm->vmas; v; v = v->next) {
        char name[PATH_MAX];
        name[0] = 0;
        if (v->ino)
            vfs_getpath(v->ino, name, sizeof name);
        else if (v->flags & VMA_STACK)
            strlcpy(name, "[stack]", sizeof name);
        else if (v->shm)
            strlcpy(name, "/memfd:shared (deleted)", sizeof name);
        else if (v->start == ALIGN_UP(current->mm->brk_start, PAGE_SIZE) && current->mm->brk_start)
            strlcpy(name, "[heap]", sizeof name);
        else if (current->exe[0] && current->mm->brk_start && v->end <= current->mm->brk_start)
            strlcpy(name, current->exe, sizeof name);       /* the executable's loaded segments */
        int w = ksnprintf(buf + pos, cap - pos, "%08lx-%08lx %c%c%c%c %08lx 00:00 %lu %s%s\n",
                          (unsigned long)v->start, (unsigned long)v->end,
                          (v->prot & VMA_PROT_READ) ? 'r' : '-', (v->prot & VMA_PROT_WRITE) ? 'w' : '-',
                          (v->prot & VMA_PROT_EXEC) ? 'x' : '-', (v->flags & VMA_SHARED) ? 's' : 'p',
                          (unsigned long)v->off, (unsigned long)(v->ino ? v->ino->ino : 0),
                          name[0] ? "        " : "", name);
        if (w < 0 || (size_t)w >= cap - pos)
            break;
        pos += (size_t)w;
    }
    mm_unlock(current->mm, fl);
    return text_file(buf, pos);
}

/* WP-208: Linux-format /proc/cpuinfo, /proc/meminfo and /proc/self/status (Firefox reads them). */
static struct file *proc_gen(const char *path, const char *rest)
{
    char *buf = kmalloc(2048);
    if (!buf)
        return NULL;
    int w = -1;
    if (!strcmp(path, "/proc/cpuinfo")) {
        kfree(buf);                     /* WP-244: one block per online CPU, so it needs more room */
        buf = kmalloc(16384);
        if (!buf)
            return NULL;
        w = smp_cpuinfo_text(buf, 16384, true);
    } else if (!strcmp(path, "/sys/devices/system/cpu/online") || !strcmp(path, "/sys/devices/system/cpu/possible") ||
               !strcmp(path, "/sys/devices/system/cpu/present")) {
        /* WP-246: the same count sysconf(_SC_NPROCESSORS_ONLN), sched_getaffinity and /proc/cpuinfo report */
        int n = smp_cpus_for_tasks();
        w = n > 1 ? ksnprintf(buf, 2048, "0-%d\n", n - 1) : ksnprintf(buf, 2048, "0\n");
    } else if (!strcmp(path, "/sys/devices/system/cpu/kernel_max")) {
        w = ksnprintf(buf, 2048, "%d\n", MAX_CPUS - 1);
    } else if (!strcmp(path, "/proc/usbstat"))
    {
        kfree(buf);                     /* WP-270: counters plus the first failure dumps need more room */
        buf = kmalloc(8192);
        if (!buf)
            return NULL;
        w = usb_stat_text(buf, 8192);
    }
    else if (!strcmp(path, "/proc/meminfo")) {
        uint64_t tot = pmm_total_pages() * 4, fr = pmm_free_pages() * 4;
        struct pagecache_stats pc;
        pagecache_stats(&pc);
        w = ksnprintf(buf, 2048,
                      "MemTotal:       %lu kB\nMemFree:        %lu kB\nMemAvailable:   %lu kB\nBuffers:               0 kB\n"
                      "Cached:         %lu kB\nSwapCached:            0 kB\nSwapTotal:             0 kB\nSwapFree:              0 kB\n"
                      "Shmem:                 0 kB\nCommitLimit:    %lu kB\nVmallocTotal:   34359738367 kB\n"
                      "PageCacheHits:  %lu\nPageCacheMiss:  %lu\nPageCacheShared: %lu pages\nPageCacheMapped: %lu ptes\n",
                      (unsigned long)tot, (unsigned long)fr, (unsigned long)fr, (unsigned long)(pc.cached * 4),
                      (unsigned long)tot, (unsigned long)pc.hits, (unsigned long)pc.misses,
                      (unsigned long)pc.shared, (unsigned long)pc.mapped_refs);
    } else if (rest && !strcmp(rest, "status")) {
        uint64_t rss = 0;
        w = ksnprintf(buf, 2048,
                      "Name:\t%s\nUmask:\t0022\nState:\tR (running)\nTgid:\t%d\nNgid:\t0\nPid:\t%d\nPPid:\t%d\n"
                      "TracerPid:\t0\nUid:\t0\t0\t0\t0\nGid:\t0\t0\t0\t0\nFDSize:\t256\nGroups:\t0\nNStgid:\t%d\nNSpid:\t%d\n"
                      "VmPeak:\t  1024 kB\nVmSize:\t  1024 kB\nVmRSS:\t  %lu kB\nThreads:\t1\nSigQ:\t0/1024\n"
                      "CapInh:\t0000000000000000\nCapPrm:\t000001ffffffffff\nCapEff:\t000001ffffffffff\nCapBnd:\t000001ffffffffff\n"
                      "NoNewPrivs:\t0\nSeccomp:\t0\nCpus_allowed:\t1\nCpus_allowed_list:\t0\n",
                      current->name, current->tgid, current->pid, current->ppid, current->tgid, current->tgid,
                      (unsigned long)rss);
    }
    if (w < 0) {
        kfree(buf);
        return NULL;
    }
    return text_file(buf, (size_t)w);
}

struct file *lx_proc_open(const char *path, int flags, int *err)
{
    const char *rest = proc_rest(path);
    {
        struct file *g = proc_gen(path, rest);
        if (g)
            return g;
    }
    if (!rest)
        return NULL;
    if (!strcmp(rest, "maps")) {
        struct file *f = proc_maps();
        if (!f)
            *err = -ENOMEM;
        return f;
    }
    if (!strncmp(rest, "fd/", 3))
        return proc_fd(rest, err);
    if (!strcmp(rest, "exe") && current->exe[0])
        return vfs_open(current->exe, flags, err);
    return NULL;
}

/* Text of the link behind a /proc/self symlink; <0 when the path is not one. */
static int proc_readlink(const char *path, char *out, size_t n)
{
    const char *rest = proc_rest(path);
    if (!rest)
        return -ENOENT;
    if (!strcmp(rest, "exe")) {
        if (!current->exe[0])
            return -ENOENT;
        strlcpy(out, current->exe, n);
        return (int)strlen(out);
    }
    if (!strcmp(rest, "cwd"))
        return vfs_getpath(current->fs->cwd ? current->fs->cwd : vfs_root(), out, n);
    if (!strncmp(rest, "fd/", 3)) {
        int err = 0;
        struct file *f = proc_fd(rest, &err);
        if (!f)
            return err;
        int r;
        if (f->ino) {
            r = vfs_getpath(f->ino, out, n);
        } else {
            extern uint64_t monis_drm_rdev(const struct file *f);
            uint64_t rdev = monis_drm_rdev(f);
            const char *s = rdev ? (((rdev & 0xFFU) == 128U) ? "/dev/dri/renderD128" : "/dev/dri/card0")
                          : f->pipe ? "pipe:[1]" : f->sock ? "socket:[1]" : f->fops == &text_fops ? "/proc/self/maps" : "anon_inode:[file]";
            strlcpy(out, s, n);
            r = (int)strlen(out);
        }
        file_close(f);
        return r;
    }
    return -EINVAL;
}

/* ---- readlink ---- */
static int64_t do_readlink_at(int64_t dirfd, uint64_t pathp, uint64_t bufp, uint64_t size)
{
    char path[PATH_MAX];
    int err = lx_copy_path_at(dirfd, path, pathp);
    if (err)
        return err;
    if (!size || !lok(bufp, size, true))
        return size ? -EFAULT : -EINVAL;
    char tmp[PATH_MAX];
    int l = proc_readlink(path, tmp, sizeof tmp);
    if (l >= 0 || l != -ENOENT) {
        if (l < 0)
            return l;
        if ((uint64_t)l > size)
            l = (int)size;
        memcpy((void *)bufp, tmp, (size_t)l);
        return l;
    }
    struct inode *ino = lx_lookup_nf(path, &err);
    if (!ino)
        return err;
    if (!S_ISLNK(ino->mode))
        return -EINVAL;
    return vfs_readlink(ino, (char *)bufp, size);
}

static int64_t do_readlink(uint64_t pathp, uint64_t bufp, uint64_t size)
{
    return do_readlink_at(LINUX_AT_FDCWD, pathp, bufp, size);
}

/* ---- statx ---- */
static void fill_statx(const struct linux_stat *ls, uint8_t *sx)
{
    memset(sx, 0, 256);
    *(uint32_t *)(sx + 0) = 0x7ff;               /* STATX_BASIC_STATS */
    *(uint32_t *)(sx + 4) = (uint32_t)ls->st_blksize;
    *(uint32_t *)(sx + 16) = (uint32_t)ls->st_nlink;
    *(uint32_t *)(sx + 20) = ls->st_uid;
    *(uint32_t *)(sx + 24) = ls->st_gid;
    *(uint16_t *)(sx + 28) = (uint16_t)ls->st_mode;
    *(uint64_t *)(sx + 32) = ls->st_ino;
    *(uint64_t *)(sx + 40) = (uint64_t)ls->st_size;
    *(uint64_t *)(sx + 48) = (uint64_t)ls->st_blocks;
    *(int64_t *)(sx + 64) = (int64_t)ls->st_atime;
    *(int64_t *)(sx + 96) = (int64_t)ls->st_ctime;
    *(int64_t *)(sx + 112) = (int64_t)ls->st_mtime;
    *(uint32_t *)(sx + 128) = (uint32_t)((ls->st_rdev >> 8) & 0xFFFU);
    *(uint32_t *)(sx + 132) = (uint32_t)(ls->st_rdev & 0xFFU);
}

bool lx_fs_syscall(struct regs *r, int64_t *ret)
{
    uint64_t n = r->rax, a1 = r->rdi, a2 = r->rsi, a3 = r->rdx, a4 = r->r10;
    switch (n) {
    case 89:        /* readlink(path, buf, size) */
        *ret = do_readlink(a1, a2, a3);
        return true;
    case 267:       /* readlinkat(dirfd, path, buf, size) */
        *ret = do_readlink_at((int64_t)a1, a2, a3, a4);
        return true;
    case 88:        /* symlink(target, linkpath) */
    case 266: {     /* symlinkat(target, newdirfd, linkpath) */
        char target[PATH_MAX], link[PATH_MAX];
        int64_t dfd = n == 88 ? LINUX_AT_FDCWD : (int64_t)a2;
        uint64_t lp = n == 88 ? a2 : a3;
        int e = lx_copy_path(target, a1);
        if (!e)
            e = lx_copy_path_at(dfd, link, lp);
        *ret = e ? e : vfs_symlink(target, link);
        return true;
    }
    case 332: {     /* statx(dirfd, path, flags, mask, buf) */
        uint64_t buf = r->r8;
        if (!lok(buf, 256, true)) { *ret = -EFAULT; return true; }
        if (!lok(a2, 1, false)) { *ret = -EFAULT; return true; }
        struct linux_stat ls;
        if (((const char *)a2)[0] == 0) {
            if (!(a3 & 0x1000)) { *ret = -ENOENT; return true; }
            struct file *f = lx_getf(a1);
            if (!f) { *ret = -EBADF; return true; }
            struct stat st;
            memset(&st, 0, sizeof st);
            extern uint64_t monis_drm_rdev(const struct file *f);
            uint64_t rdev = monis_drm_rdev(f);
            if (f->pipe) st.st_mode = S_IFIFO | 0600;
            else if (f->sock) st.st_mode = S_IFSOCK | 0600;
            else if (f->fops) { st.st_mode = f->fops->mode | 0666; if (f->fops->size) st.st_size = (int64_t)f->fops->size(f); }
            else if (f->ino) vfs_stat(f->ino, &st);
            file_close(f);
            stat_to_linux(&st, &ls);
            if (rdev) ls.st_rdev = rdev;
        } else {
            char path[PATH_MAX];
            int e = lx_copy_path_at((int64_t)a1, path, a2);
            if (e) { *ret = e; return true; }
            struct inode *ino = (a3 & 0x100) ? lx_lookup_nf(path, &e) : lx_lookup(path, &e);
            if (!ino) { *ret = e; return true; }
            struct stat st;
            vfs_stat(ino, &st);
            stat_to_linux(&st, &ls);
            if (strcmp(path, "/dev/dri/card0") == 0)
                ls.st_rdev = (226ULL << 8) | 0ULL;
            else if (strcmp(path, "/dev/dri/renderD128") == 0)
                ls.st_rdev = (226ULL << 8) | 128ULL;
        }
        uint8_t sx[256];
        fill_statx(&ls, sx);
        memcpy((void *)buf, sx, 256);
        *ret = 0;
        return true;
    }
    default:
        return false;
    }
}
