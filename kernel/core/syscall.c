/* System call table: int 0x80, number in rax, arguments in rdi, rsi, rdx, r10, r8. */
#include "sched.h"
#include "prof.h"
#include "fs.h"
#include "mm.h"
#include "lib.h"
#include "drivers.h"
#include "arch.h"
#include "multiboot2.h"
#include "gui.h"
#include "gfx.h"
#include "persist.h"
#include "net.h"
#include "../net/iwlwifi/iwl.h"
#include "audio.h"
#include "linux.h"
#include "wcl.h"
#include "usb.h"
#include <monis/tz.h>
#include <monis/i18n.h>
#include <monis/keymap.h>

#define MAX_ARGS  128
#define ARG_BYTES 4096

#define SYSCALL(name) static int64_t name(uint64_t a1, uint64_t a2, uint64_t a3, uint64_t a4, uint64_t a5)
typedef int64_t (*syscall_fn)(uint64_t, uint64_t, uint64_t, uint64_t, uint64_t);

static inline bool uok(uint64_t p, uint64_t n, bool write)
{
    return vmm_user_ok(current->mm->pml4, p, n, write);
}

static int copy_path(char *dst, uint64_t src)
{
    for (size_t i = 0; i < PATH_MAX; i++) {
        if ((i == 0 || ((src + i) & (PAGE_SIZE - 1)) == 0) && !uok(src + i, 1, false))
            return -EFAULT;
        dst[i] = ((const char *)src)[i];
        if (!dst[i])
            return 0;
    }
    return -ENAMETOOLONG;
}

static struct file *getf(uint64_t fd)
{
    return fd < MAX_FDS ? current->files->fds[fd] : NULL;
}

SYSCALL(sys_exit)
{
    task_exit((int)(a1 & 0xFF));
}

SYSCALL(sys_read)
{
    struct file *f = getf(a1);
    if (!f || (f->flags & O_ACCMODE) == O_WRONLY)
        return -EBADF;
    if (!uok(a2, a3, true))
        return -EFAULT;
    return vfs_read(f, (void *)a2, a3);
}

SYSCALL(sys_write)
{
    struct file *f = getf(a1);
    if (!f || (f->flags & O_ACCMODE) == O_RDONLY)
        return -EBADF;
    if (!uok(a2, a3, false))
        return -EFAULT;
    int64_t r = vfs_write(f, (const void *)a2, a3);
    if (r == -EPIPE)
        proc_kill(current->pid, 13);                    /* SIGPIPE (proc_kill takes a raw signal, WP-200) */
    return r;
}

SYSCALL(sys_open)
{
    char path[PATH_MAX];
    int err = copy_path(path, a1);
    if (err)
        return err;
    prof_proc_refresh(path);
    extern struct file *dri_open(const char *path, int flags, int *err);
    struct file *f = dri_open(path, (int)a2, &err);
    if (!f && err)
        return err;
    if (!f)
        f = vfs_open(path, (int)a2, &err);
    if (!f)
        return err;
    int fd = fd_alloc(current, f);
    if (fd < 0)
        file_close(f);
    return fd;
}

SYSCALL(sys_close)
{
    uint64_t fl = spin_lock_irqsave(&current->files->lock);
    struct file *f = getf(a1);
    if (!f) {
        spin_unlock_irqrestore(&current->files->lock, fl);
        return -EBADF;
    }
    current->files->fds[a1] = NULL;
    spin_unlock_irqrestore(&current->files->lock, fl);
    file_close(f);
    return 0;
}

SYSCALL(sys_fork)
{
    return proc_fork();
}

SYSCALL(sys_exec)
{
    char path[PATH_MAX];
    int err = copy_path(path, a1);
    if (err)
        return err;
    char *buf = kmalloc(ARG_BYTES);
    if (!buf)
        return -ENOMEM;
    char *argv[MAX_ARGS + 1];
    int argc = 0;
    size_t used = 0;
    if (a2) {
        for (;;) {
            uint64_t slot = a2 + (uint64_t)argc * 8;
            if (!uok(slot, 8, false)) {
                err = -EFAULT;
                goto out;
            }
            uint64_t p = *(const uint64_t *)slot;
            if (!p)
                break;
            if (argc == MAX_ARGS) {
                err = -E2BIG;
                goto out;
            }
            size_t i = 0;
            for (;;) {
                if (used + i >= ARG_BYTES) {
                    err = -E2BIG;
                    goto out;
                }
                if ((i == 0 || ((p + i) & (PAGE_SIZE - 1)) == 0) && !uok(p + i, 1, false)) {
                    err = -EFAULT;
                    goto out;
                }
                char c = ((const char *)p)[i];
                buf[used + i++] = c;
                if (!c)
                    break;
            }
            argv[argc++] = buf + used;
            used += i;
        }
    }
    if (argc == 0)
        argv[argc++] = path;
    argv[argc] = NULL;
    err = proc_exec(path, argv, argc, NULL, 0);
out:
    kfree(buf);
    return err;
}

SYSCALL(sys_waitpid)
{
    if (a2 && !uok(a2, sizeof(int), true))
        return -EFAULT;
    return proc_waitpid((int)a1, (int *)a2, (int)a3);
}

SYSCALL(sys_getpid)  { return current->pid; }
SYSCALL(sys_getppid) { return current->ppid; }
SYSCALL(sys_sbrk)    { return proc_sbrk((int64_t)a1); }

SYSCALL(sys_stat)
{
    char path[PATH_MAX];
    int err = copy_path(path, a1);
    if (err)
        return err;
    struct inode *i = vfs_lookup(path, &err);
    if (!i)
        return err;
    if (!uok(a2, sizeof(struct stat), true))
        return -EFAULT;
    vfs_stat(i, (struct stat *)a2);
    return 0;
}

SYSCALL(sys_fstat)
{
    struct file *f = getf(a1);
    if (!f)
        return -EBADF;
    if (!uok(a2, sizeof(struct stat), true))
        return -EFAULT;
    struct stat *st = (struct stat *)a2;
    if (f->pipe) {
        memset(st, 0, sizeof *st);
        st->st_mode = S_IFIFO | 0600;
        st->st_nlink = 1;
    } else if (f->sock) {
        memset(st, 0, sizeof *st);
        st->st_mode = S_IFSOCK | 0600;
        st->st_nlink = 1;
    } else {
        vfs_stat(f->ino, st);
    }
    return 0;
}

SYSCALL(sys_readdir)
{
    struct file *f = getf(a1);
    if (!f)
        return -EBADF;
    if (!uok(a2, sizeof(struct dirent), true))
        return -EFAULT;
    return vfs_readdir(f, (struct dirent *)a2);
}

SYSCALL(sys_chdir)
{
    char path[PATH_MAX];
    int err = copy_path(path, a1);
    if (err)
        return err;
    struct inode *i = vfs_lookup(path, &err);
    if (!i)
        return err;
    if (!S_ISDIR(i->mode))
        return -ENOTDIR;
    current->fs->cwd = i;
    return 0;
}

SYSCALL(sys_getcwd)
{
    char tmp[PATH_MAX];
    int n = vfs_getpath(current->fs->cwd ? current->fs->cwd : vfs_root(), tmp, sizeof tmp);
    if (n < 0)
        return n;
    if ((uint64_t)n + 1 > a2)
        return -ERANGE;
    if (!uok(a1, (uint64_t)n + 1, true))
        return -EFAULT;
    memcpy((void *)a1, tmp, (size_t)n + 1);
    return n;
}

SYSCALL(sys_mkdir)
{
    char path[PATH_MAX];
    int err = copy_path(path, a1);
    return err ? err : vfs_mkdir(path);
}

SYSCALL(sys_unlink)
{
    char path[PATH_MAX];
    int err = copy_path(path, a1);
    return err ? err : vfs_unlink(path);
}

SYSCALL(sys_sleep)
{
    sleep_ms(a1);
    return current->killed ? -EINTR : 0;
}

SYSCALL(sys_uptime)
{
    return (int64_t)timer_ticks();
}

SYSCALL(sys_pipe)
{
    if (!uok(a1, 2 * sizeof(int), true))
        return -EFAULT;
    struct file *r, *w;
    int err = pipe_create(&r, &w);
    if (err)
        return err;
    int fr = fd_alloc(current, r);
    if (fr < 0) {
        file_close(r);
        file_close(w);
        return -EMFILE;
    }
    int fw = fd_alloc(current, w);
    if (fw < 0) {
        uint64_t fl = spin_lock_irqsave(&current->files->lock);
        current->files->fds[fr] = NULL;
        spin_unlock_irqrestore(&current->files->lock, fl);
        file_close(r);
        file_close(w);
        return -EMFILE;
    }
    ((int *)a1)[0] = fr;
    ((int *)a1)[1] = fw;
    return 0;
}

SYSCALL(sys_dup2)
{
    struct file *f = getf(a1);
    if (!f || a2 >= MAX_FDS)
        return -EBADF;
    if (a1 == a2)
        return (int64_t)a2;
    /* WP-310: slot swap under files->lock so a BKL-free pipe fast path on another thread never uses a freed file */
    struct file *nf = file_dup(f);
    uint64_t fl = spin_lock_irqsave(&current->files->lock);
    struct file *old = current->files->fds[a2];
    current->files->fds[a2] = nf;
    spin_unlock_irqrestore(&current->files->lock, fl);
    if (old)
        file_close(old);
    return (int64_t)a2;
}

SYSCALL(sys_dup)
{
    struct file *f = getf(a1);
    if (!f)
        return -EBADF;
    int fd = fd_alloc(current, file_dup(f));
    if (fd < 0)
        file_close(f);
    return fd;
}

SYSCALL(sys_kill)
{
    int sig = (int)(a2 ? a2 : 15);   /* proc_kill takes a raw signal, WP-200 */
    if ((int64_t)a1 < 0)
        return proc_kill_group(-(int)(int64_t)a1, sig);
    return proc_kill((int)a1, sig);
}

SYSCALL(sys_yield)
{
    sched_request();
    schedule();
    return 0;
}

SYSCALL(sys_sysinfo)
{
    if (!uok(a1, sizeof(struct sysinfo), true))
        return -EFAULT;
    struct sysinfo *si = (struct sysinfo *)a1;
    memset(si, 0, sizeof *si);
    si->uptime_ms = timer_ticks();
    si->total_ram = pmm_total_pages() * PAGE_SIZE;
    si->free_ram = pmm_free_pages() * PAGE_SIZE;
    si->kernel_heap = heap_used();
    si->nprocs = (uint32_t)task_count();
    si->cpu_mhz = cpu.tsc_mhz;
    si->ncpus = (uint32_t)ncpus_online;
    strlcpy(si->cpu_vendor, cpu.vendor, sizeof si->cpu_vendor);
    strlcpy(si->cpu_brand, cpu.brand, sizeof si->cpu_brand);
    strlcpy(si->cmdline, bootinfo.cmdline, sizeof si->cmdline);
    strlcpy(si->keymap, kbd_layout_name(keyboard_get_keymap()), sizeof si->keymap);
    strlcpy(si->lang, i18n_code(i18n_current()), sizeof si->lang);
    si->flags = gui_active() ? SYSINFO_GUI : 0;
    si->screen_w = fb_present() ? (uint32_t)fb_width() : 80;
    si->screen_h = fb_present() ? (uint32_t)fb_height() : 25;
    return 0;
}

SYSCALL(sys_sync)
{
    return persist_save();
}

SYSCALL(sys_storage)
{
    if (!uok(a1, sizeof(struct storage_info), true))
        return -EFAULT;
    persist_info((struct storage_info *)a1);
    return 0;
}

SYSCALL(sys_power)
{
    if (a1 == POWER_REBOOT || a1 == POWER_OFF)
        persist_flush();
    if (a1 == POWER_REBOOT) {
        kprintf("\n\x1b[1;33mRebooting...\x1b[0m\n");
        power_reboot();
    }
    if (a1 == POWER_OFF) {
        kprintf("\n\x1b[1;33mPowering off...\x1b[0m\n");
        power_off();
        kprintf("\x1b[2J\x1b[H\n\n\n\n\n\n\n\n\n\n                   \x1b[1;37mIt is now safe to turn off your computer.\x1b[0m\n");
        cli();
        for (;;)
            hlt();
    }
    return -EINVAL;
}

SYSCALL(sys_proclist)
{
    if (a2 > 1024 || !uok(a1, a2 * sizeof(struct procinfo), true))
        return -EFAULT;
    struct procinfo *out = (struct procinfo *)a1;
    int64_t n = 0;
    for (struct task *t = task_list; t && (uint64_t)n < a2; t = t->next) {
        struct procinfo *p = &out[n++];
        memset(p, 0, sizeof *p);
        p->pid = t->pid;
        p->ppid = t->ppid;
        p->pgid = t->pgid;
        p->state = t->state == TASK_RUNNING ? PROC_RUNNING :
                   t->state == TASK_READY ? PROC_READY :
                   t->state == TASK_SLEEPING ? PROC_SLEEPING : PROC_ZOMBIE;
        p->mem = (t->mm ? vmm_user_pages(t->mm->pml4) : 0) * PAGE_SIZE;
        p->cpu_ms = t->cpu_ticks;
        strlcpy(p->name, t->name, sizeof p->name);
        if (t->personality == PERS_LINUX && t->state == TASK_SLEEPING)
            kprintf("lxdbg: %d %s sys=%lu a1=%lx a2=%lx a3=%lx\n", t->pid, t->name, (unsigned long)t->last_sys,
                    (unsigned long)t->last_a1, (unsigned long)t->last_a2, (unsigned long)t->last_a3);
    }
    return n;
}

SYSCALL(sys_gettime)
{
    uint64_t now = rtc_now();
    if (a1) {
        if (!uok(a1, sizeof(struct rtc_time), true))
            return -EFAULT;
        rtc_to_time(rtc_local(now), (struct rtc_time *)a1);   /* local time in the struct, UTC epoch returned */
    }
    return (int64_t)now;
}

SYSCALL(sys_settime)
{
    if (a1 < 946684800ULL)       /* before 2000: nonsense */
        return -EINVAL;
    int64_t off = (int64_t)a1 - (int64_t)rtc_now();
    rtc_set(a1, a2 != 0);
    if (a2) {
        uint8_t *ip = (uint8_t *)&a2;       /* network byte order */
        kprintf("time: synced from %u.%u.%u.%u, offset %ld s\n", ip[0], ip[1], ip[2], ip[3], (long)off);
    }
    return 0;
}

SYSCALL(sys_tz)
{
    switch (a1) {
    case TZ_GET: {                       /* tz(TZ_GET, buf, n): the zone name, returns its length */
        if (a3 == 0 || a3 > 256 || !uok(a2, a3, true))
            return -EFAULT;
        char nm[TZ_NAME_MAX];
        rtc_tz_name(nm, sizeof nm);
        strlcpy((char *)a2, nm, a3);
        return (int64_t)strlen(nm);
    }
    case TZ_SET: {                       /* tz(TZ_SET, "Europe/Berlin"): 0, or -errno and the zone stays */
        char path[PATH_MAX];
        int e = copy_path(path, a2);
        if (e)
            return e;
        return rtc_tz_set(path, (int)a3);
    }
    case TZ_NOTE: {
        char msg[PATH_MAX];
        int e = copy_path(msg, a2);
        if (e)
            return e;
        msg[100] = 0;
        kprintf("time: %s\n", msg);
        return 0;
    }
    case TZ_LAST_SYNC: return (int64_t)rtc_last_sync();
    }
    return -EINVAL;
}

SYSCALL(sys_lseek)
{
    struct file *f = getf(a1);
    if (!f)
        return -EBADF;
    return vfs_seek(f, (int64_t)a2, (int)a3);
}

SYSCALL(sys_ioctl)
{
    struct file *f = getf(a1);
    if (!f)
        return -EBADF;
    if (a2 == FIONREAD && f->pipe && !f->pipe_write) {
        if (!uok(a3, sizeof(int), true))
            return -EFAULT;
        *(int *)a3 = (int)pipe_avail(f->pipe);
        return 0;
    }
    extern bool dri_is(const struct file *f);
    extern int64_t dri_ioctl(struct file *f, uint64_t req, uint64_t arg);
    if (dri_is(f))
        return dri_ioctl(f, a2, a3);
    if (f->ino && f->ino->dev && f->ino->dev->ioctl)
        return f->ino->dev->ioctl(f, a2, a3);
    return -ENOTTY;
}

SYSCALL(sys_uname)
{
    if (!uok(a1, sizeof(struct utsname), true))
        return -EFAULT;
    struct utsname *u = (struct utsname *)a1;
    memset(u, 0, sizeof *u);
    strlcpy(u->sysname, "Monis", sizeof u->sysname);
    strlcpy(u->nodename, "monis", sizeof u->nodename);
    strlcpy(u->release, MONIS_VERSION, sizeof u->release);
    strlcpy(u->version, "#1 " __DATE__ " " __TIME__, sizeof u->version);
    strlcpy(u->machine, "x86_64", sizeof u->machine);
    return 0;
}

SYSCALL(sys_rename)
{
    char oldp[PATH_MAX], newp[PATH_MAX];
    int err = copy_path(oldp, a1);
    if (!err)
        err = copy_path(newp, a2);
    return err ? err : vfs_rename(oldp, newp);
}

SYSCALL(sys_klog)
{
    if (!uok(a1, a3, true))
        return -EFAULT;
    return (int64_t)klog_read((char *)a1, a2, a3);
}

SYSCALL(sys_setpgid)
{
    struct task *t = a1 ? task_find((int)a1) : current;
    if (!t || t->state == TASK_ZOMBIE)
        return -ESRCH;
    if (t != current && t->ppid != current->pid)
        return -EPERM;
    t->pgid = a2 ? (int)a2 : t->pid;
    return 0;
}

SYSCALL(sys_win_create)
{
    if (!uok(a1, sizeof(struct win_desc), false))
        return -EFAULT;
    struct win_desc d;
    memcpy(&d, (const void *)a1, sizeof d);
    d.title[sizeof d.title - 1] = 0;
    return gui_app_create(&d);
}

SYSCALL(sys_win_present)
{
    if (!uok(a2, sizeof(struct win_blit), false))
        return -EFAULT;
    struct win_blit b;
    memcpy(&b, (const void *)a2, sizeof b);
    if (b.w <= 0 || b.h <= 0 || b.x < 0 || b.y < 0 || b.stride <= 0 || b.stride > 8192 || b.h > 8192 || b.x + b.w > b.stride)
        return -EINVAL;
    uint64_t start = (uint64_t)b.pixels + ((uint64_t)b.y * (uint64_t)b.stride + (uint64_t)b.x) * 4;
    uint64_t len = ((uint64_t)(b.h - 1) * (uint64_t)b.stride + (uint64_t)b.w) * 4;
    if (!uok(start, len, false))
        return -EFAULT;
    return gui_app_present((int)a1, &b);
}

SYSCALL(sys_win_event)
{
    if (!uok(a2, sizeof(struct win_event), true))
        return -EFAULT;
    return gui_app_event((int)a1, (struct win_event *)a2, (int)(int64_t)a3);
}

SYSCALL(sys_win_ctl)
{
    if (a2 == WINCTL_SET_TITLE || a2 == WINCTL_SET_APP_ID) {
        char title[PATH_MAX];
        int err = copy_path(title, a3);
        if (err)
            return err;
        return gui_app_ctl((int)a1, (int)a2, (uint64_t)title);
    }
    if (a2 == WINCTL_NOTIFY) {
        if (!uok(a3, sizeof(struct win_notify), false))
            return -EFAULT;
        struct win_notify n;
        memcpy(&n, (const void *)a3, sizeof n);
        n.title[sizeof n.title - 1] = 0;
        n.body[sizeof n.body - 1] = 0;
        return gui_app_ctl((int)a1, (int)a2, (uint64_t)&n);
    }
    return gui_app_ctl((int)a1, (int)a2, a3);
}

static struct socket *getsock(uint64_t fd, int64_t *err)
{
    struct file *f = getf(fd);
    *err = !f ? -EBADF : !f->sock ? -ENOTSOCK : 0;
    return f ? f->sock : NULL;
}

static int get_addr(struct sockaddr_in *sa, uint64_t p, uint64_t len)
{
    if (len < sizeof *sa || !uok(p, sizeof *sa, false))
        return -EFAULT;
    memcpy(sa, (const void *)p, sizeof *sa);
    return 0;
}

SYSCALL(sys_socket)
{
    struct file *f;
    int err = sock_create((int)a1, (int)a2, (int)a3, &f);
    if (err)
        return err;
    int fd = fd_alloc(current, f);
    if (fd < 0) {
        file_close(f);
        return -EMFILE;
    }
    return fd;
}

SYSCALL(sys_connect)
{
    int64_t err;
    struct socket *s = getsock(a1, &err);
    struct sockaddr_in sa;
    if (!s)
        return err;
    if ((err = get_addr(&sa, a2, a3)))
        return err;
    return sock_connect(s, &sa);
}

SYSCALL(sys_bind)
{
    int64_t err;
    struct socket *s = getsock(a1, &err);
    struct sockaddr_in sa;
    if (!s)
        return err;
    if ((err = get_addr(&sa, a2, a3)))
        return err;
    return sock_bind(s, &sa);
}

SYSCALL(sys_sendto)
{
    int64_t err;
    struct socket *s = getsock(a1, &err);
    struct sockaddr_in sa;
    if (!s)
        return err;
    if (!uok(a2, a3, false))
        return -EFAULT;
    if (a5 && (err = get_addr(&sa, a5, sizeof sa)))
        return err;
    (void)a4;
    return sock_sendto(s, (const void *)a2, a3, a5 ? &sa : NULL);
}

SYSCALL(sys_recvfrom)
{
    int64_t err;
    struct socket *s = getsock(a1, &err);
    struct sockaddr_in sa;
    if (!s)
        return err;
    if (!uok(a2, a3, true) || (a5 && !uok(a5, sizeof sa, true)))
        return -EFAULT;
    (void)a4;
    int64_t r = sock_recvfrom(s, (void *)a2, a3, a5 ? &sa : NULL);
    if (r >= 0 && a5)
        memcpy((void *)a5, &sa, sizeof sa);
    return r;
}

SYSCALL(sys_netinfo)
{
    if (!uok(a1, sizeof(struct netinfo), true))
        return -EFAULT;
    struct netinfo ni;
    net_get_info(&ni);
    memcpy((void *)a1, &ni, sizeof ni);
    return 0;
}

SYSCALL(sys_sockopt)
{
    int64_t err;
    struct socket *s = getsock(a1, &err);
    if (!s)
        return err;
    return sock_setopt(s, (int)a2, a3);
}

SYSCALL(sys_wifi)
{
    int op = (int)a1;
    union {
        struct wifi_status st;
        struct wifi_connect c;
        struct wifi_bss list[48];
    } *buf = kmalloc(sizeof *buf);
    if (!buf)
        return -ENOMEM;
    int64_t r;
    if (op == WIFI_STATUS) {
        if (!uok(a2, sizeof buf->st, true)) {
            kfree(buf);
            return -EFAULT;
        }
        r = wifi_ctl(op, &buf->st, 1);
        if (r == -ENODEV) {
            memset(&buf->st, 0, sizeof buf->st);
            buf->st.state = WIFI_S_NONE;
            strlcpy(buf->st.message, wifi_diag(), sizeof buf->st.message);
            r = 0;
        }
        if (!r)
            memcpy((void *)a2, &buf->st, sizeof buf->st);
    } else if (op == WIFI_RESULTS) {
        size_t n = MIN((size_t)a3, ARRAY_SIZE(buf->list));
        if (!uok(a2, n * sizeof(struct wifi_bss), true)) {
            kfree(buf);
            return -EFAULT;
        }
        r = wifi_ctl(op, buf->list, n);
        if (r > 0)
            memcpy((void *)a2, buf->list, (size_t)r * sizeof(struct wifi_bss));
    } else if (op == WIFI_CONNECT) {
        if (!uok(a2, sizeof buf->c, false)) {
            kfree(buf);
            return -EFAULT;
        }
        memcpy(&buf->c, (const void *)a2, sizeof buf->c);
        buf->c.ssid[sizeof buf->c.ssid - 1] = 0;
        buf->c.passphrase[sizeof buf->c.passphrase - 1] = 0;
        r = wifi_ctl(op, &buf->c, 1);
        memset(&buf->c, 0, sizeof buf->c);     /* don't leave the password around */
    } else if (op == WIFI_LOG) {
        size_t n = MIN((size_t)a3, (size_t)8192);
        char *kb = n ? kmalloc(n) : NULL;
        if (!kb || !uok(a2, n, true)) {
            kfree(kb);
            kfree(buf);
            return n ? -EFAULT : -EINVAL;
        }
        size_t w = iwl_seen() ? iwl_log_dump(kb, n) : wifi_log_dump(kb, n);
        memcpy((void *)a2, kb, w);
        kfree(kb);
        r = (int64_t)w;
    } else {
        r = wifi_ctl(op, NULL, 0);
    }
    kfree(buf);
    return r;
}

SYSCALL(sys_bt)
{
    int op = (int)a1;
    if (op == BT_STATUS) {
        struct bt_status st;
        if (!uok(a2, sizeof(st), true))
            return -EFAULT;
        int r = bt_ctl(op, &st, 1);
        if (!r)
            memcpy((void *)a2, &st, sizeof(st));
        return r;
    }
    if (op == BT_RESULTS) {
        size_t n = MIN((size_t)a3, (size_t)16);
        if (!n)
            return 0;
        if (!uok(a2, n * sizeof(struct bt_peer_info), true))
            return -EFAULT;
        struct bt_peer_info list[16];
        int r = bt_ctl(op, list, n);
        if (r > 0)
            memcpy((void *)a2, list, (size_t)r * sizeof(struct bt_peer_info));
        return r;
    }
    if (op == BT_CONNECT || (op == BT_DISCONNECT && a2 != 0)) {
        uint8_t bd[6];
        if (!uok(a2, 6, false))
            return -EFAULT;
        memcpy(bd, (const void *)a2, 6);
        return bt_ctl(op, bd, 6);
    }
    return bt_ctl(op, NULL, 0);
}

SYSCALL(sys_audio)
{
    switch (a1) {
    case AUDIO_INFO: {
        struct audio_info ai;
        if (!uok(a2, sizeof ai, true))
            return -EFAULT;
        audio_get_info(&ai);
        memcpy((void *)a2, &ai, sizeof ai);
        return 0;
    }
    case AUDIO_WRITE:
        if (!uok(a2, a3, false))
            return -EFAULT;
        return audio_write((const void *)a2, a3);
    case AUDIO_VOLUME:
        return audio_volume((int64_t)a2);
    case AUDIO_DRAIN:
        audio_drain();
        return 0;
    case AUDIO_STOP:
        audio_stop();
        return 0;
    case AUDIO_STREAM: {
        struct audio_sreq rq;
        if (!uok(a2, sizeof rq, false))
            return -EFAULT;
        memcpy(&rq, (const void *)a2, sizeof rq);
        if (rq.op == ASTREAM_WRITE && !uok(rq.buf, rq.len, false))
            return -EFAULT;
        return audio_stream_op(&rq, (const void *)rq.buf);
    }
    case AUDIO_MUTE:
        if (a2 <= 2)
            audio_set_mute((int)a2);
        return audio_muted();
    case AUDIO_SYSSND:
        if (a2 <= 1)
            audio_set_syssnd(a2 != 0);
        return audio_syssnd();
    case AUDIO_SNDSCHEME:
        if (a2 <= SNDSCHEME_OFF)
            audio_set_sndscheme((int)a2);
        return audio_sndscheme();
    case AUDIO_SNDVOL:
        if (a2 <= 100)
            audio_set_sndvol((int)a2);
        return audio_sndvol();
    case AUDIO_PLAY:
        audio_sound((int)a2);
        return 0;
    case AUDIO_CFGDONE:
        audio_cfg_done();
        return 0;
    case AUDIO_CFGTAKE:
        return audio_cfg_take_dirty(NULL) ? 1 : 0;
    }
    return -EINVAL;
}

static const syscall_fn syscall_table[NR_SYSCALLS] = {
    [SYS_EXIT] = sys_exit,         [SYS_READ] = sys_read,         [SYS_WRITE] = sys_write,
    [SYS_OPEN] = sys_open,         [SYS_CLOSE] = sys_close,       [SYS_FORK] = sys_fork,
    [SYS_EXEC] = sys_exec,         [SYS_WAITPID] = sys_waitpid,   [SYS_GETPID] = sys_getpid,
    [SYS_GETPPID] = sys_getppid,   [SYS_SBRK] = sys_sbrk,         [SYS_STAT] = sys_stat,
    [SYS_FSTAT] = sys_fstat,       [SYS_READDIR] = sys_readdir,   [SYS_CHDIR] = sys_chdir,
    [SYS_GETCWD] = sys_getcwd,     [SYS_MKDIR] = sys_mkdir,       [SYS_UNLINK] = sys_unlink,
    [SYS_SLEEP] = sys_sleep,       [SYS_UPTIME] = sys_uptime,     [SYS_PIPE] = sys_pipe,
    [SYS_DUP2] = sys_dup2,         [SYS_KILL] = sys_kill,         [SYS_YIELD] = sys_yield,
    [SYS_SYSINFO] = sys_sysinfo,   [SYS_POWER] = sys_power,       [SYS_PROCLIST] = sys_proclist,
    [SYS_GETTIME] = sys_gettime,   [SYS_LSEEK] = sys_lseek,       [SYS_IOCTL] = sys_ioctl,
    [SYS_DUP] = sys_dup,           [SYS_UNAME] = sys_uname,       [SYS_RENAME] = sys_rename,
    [SYS_KLOG] = sys_klog,         [SYS_SETPGID] = sys_setpgid,
    [SYS_SYNC] = sys_sync,         [SYS_STORAGE] = sys_storage,
    [SYS_WIN_CREATE] = sys_win_create, [SYS_WIN_PRESENT] = sys_win_present,
    [SYS_WIN_EVENT] = sys_win_event,   [SYS_WIN_CTL] = sys_win_ctl,
    [SYS_SOCKET] = sys_socket,     [SYS_CONNECT] = sys_connect,   [SYS_BIND] = sys_bind,
    [SYS_SENDTO] = sys_sendto,     [SYS_RECVFROM] = sys_recvfrom, [SYS_NETINFO] = sys_netinfo,
    [SYS_SOCKOPT] = sys_sockopt,   [SYS_WIFI] = sys_wifi,
    [SYS_AUDIO] = sys_audio,
    [SYS_SETTIME] = sys_settime,   [SYS_TZ] = sys_tz,             [SYS_BT] = sys_bt,
};

void syscall_dispatch(struct regs *r)
{
    if (current->personality == PERS_LINUX) {
        linux_syscall(r);
        return;
    }
    if (current->personality == PERS_WINDOWS) {
        wcl_syscall(r);
        return;
    }
    uint64_t n = r->rax;
    if (n < NR_SYSCALLS && syscall_table[n]) {
        int64_t ret = syscall_table[n](r->rdi, r->rsi, r->rdx, r->r10, r->r8);
        r->rax = (uint64_t)ret;
        return;
    }
    linux_syscall(r);
}
