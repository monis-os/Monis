/* Linux-personality syscalls added by WP-203 (M4 prerequisites): poll/select
 * family on the readiness core, eventfd/timerfd/epoll, AF_UNIX sockets,
 * memfd/shared memory, symlinks, statx, /proc generators. Called from the
 * default branch of linux_syscall() so linux_syscall.c stays the table of the
 * older syscalls. */
#include "arch.h"
#include "lib.h"
#include "sched.h"
#include "prof.h"
#include "fs.h"
#include "mm.h"
#include "drivers.h"
#include "linux.h"
#include "linux_abi.h"
#include "linux_ext.h"
#include "monis/abi.h"
#include "gui.h"
#include "usb.h"

bool lx_ok(uint64_t p, uint64_t n, bool write)
{
    return vmm_user_ok(current->mm->pml4, p, n, write);
}

#define lok lx_ok

int lx_install_fd(struct file *f, bool cloexec)
{
    int fd = fd_alloc(current, f);
    if (fd < 0) {
        file_close(f);
        return -EMFILE;
    }
    fd_set_cloexec(current->files, (uint64_t)fd, cloexec);
    return fd;
}

/* ---- ppoll/epoll_pwait signal-mask swap ---- */
struct sigswap {
    bool active;
    uint64_t saved;
};

static int sigswap_begin(struct sigswap *s, uint64_t maskp, uint64_t size)
{
    s->active = false;
    if (!maskp)
        return 0;
    if (size != 8)
        return -EINVAL;
    if (!lok(maskp, 8, false))
        return -EFAULT;
    s->saved = current->sig_blocked;
    s->active = true;
    current->sig_blocked = *(uint64_t *)maskp & ~((1ULL << (LINUX_SIGKILL - 1)) | (1ULL << (LINUX_SIGSTOP - 1)));
    return 0;
}

static void sigswap_end(struct sigswap *s)
{
    if (s->active)
        current->sig_blocked = s->saved;
}

/* ---- poll / ppoll ---- */
static int64_t do_poll(uint64_t fdsp, uint64_t nfds, int64_t timeout_ms)
{
    if (nfds > 4096)
        return -EINVAL;
    if (nfds && !lok(fdsp, nfds * sizeof(struct linux_pollfd), true))
        return -EFAULT;
    struct linux_pollfd *pfd = (struct linux_pollfd *)fdsp;
    uint64_t deadline = timeout_ms > 0 ? timer_ticks() + (uint64_t)timeout_ms : 0;
    for (;;) {
        int64_t nready = 0;
        for (uint64_t i = 0; i < nfds; i++) {
            if (pfd[i].fd < 0) {
                pfd[i].revents = 0;
                continue;
            }
            struct file *f = lx_getf((uint64_t)pfd[i].fd);
            if (!f) {
                pfd[i].revents = K_POLLNVAL;
            } else {
                uint32_t m = file_poll(f);
                file_close(f);
                pfd[i].revents = (int16_t)(m & ((uint32_t)(uint16_t)pfd[i].events | K_POLLERR | K_POLLHUP));
            }
            if (pfd[i].revents)
                nready++;
        }
        if (nready || timeout_ms == 0)
            return nready;
        int r = poll_block(deadline);
        if (r < 0)
            return r;
        if (r == 1)
            return 0;
    }
}

/* ---- select / pselect6 ---- */
static int64_t do_select(int64_t nfds, uint64_t rp, uint64_t wp, uint64_t xp, int64_t timeout_ms)
{
    if (nfds < 0 || nfds > 1024)
        return -EINVAL;
    size_t bytes = (size_t)((nfds + 63) / 64) * 8;
    uint64_t in[3][16], out[3][16];
    uint64_t ps[3] = { rp, wp, xp };
    memset(in, 0, sizeof in);
    for (int i = 0; i < 3; i++) {
        if (!ps[i])
            continue;
        if (!lok(ps[i], bytes, true))
            return -EFAULT;
        memcpy(in[i], (void *)ps[i], bytes);
    }
    uint64_t deadline = timeout_ms > 0 ? timer_ticks() + (uint64_t)timeout_ms : 0;
    for (;;) {
        int64_t cnt = 0;
        memset(out, 0, sizeof out);
        for (int64_t fd = 0; fd < nfds; fd++) {
            uint64_t bit = 1ULL << (fd & 63);
            size_t w = (size_t)(fd >> 6);
            bool r = in[0][w] & bit, wr = in[1][w] & bit, x = in[2][w] & bit;
            if (!r && !wr && !x)
                continue;
            struct file *f = lx_getf((uint64_t)fd);
            if (!f)
                return -EBADF;
            uint32_t m = file_poll(f);
            file_close(f);
            if (r && (m & (K_POLLIN | K_POLLHUP | K_POLLERR))) { out[0][w] |= bit; cnt++; }
            if (wr && (m & (K_POLLOUT | K_POLLERR))) { out[1][w] |= bit; cnt++; }
            if (x && (m & K_POLLPRI)) { out[2][w] |= bit; cnt++; }
        }
        bool done = cnt || timeout_ms == 0;
        if (!done) {
            int rr = poll_block(deadline);
            if (rr < 0)
                return rr;
            if (rr == 1)
                done = true;
        }
        if (done) {
            for (int i = 0; i < 3; i++)
                if (ps[i])
                    memcpy((void *)ps[i], out[i], bytes);
            return cnt;
        }
    }
}

static int64_t ts_to_ms(uint64_t tsp, bool *err)
{
    *err = false;
    if (!tsp)
        return -1;
    if (!lok(tsp, sizeof(struct linux_timespec), false)) {
        *err = true;
        return -EFAULT;
    }
    struct linux_timespec ts = *(struct linux_timespec *)tsp;
    if (ts.tv_sec < 0 || ts.tv_nsec < 0 || ts.tv_nsec >= 1000000000) {
        *err = true;
        return -EINVAL;
    }
    int64_t ms = ts.tv_sec * 1000 + (ts.tv_nsec + 999999) / 1000000;
    return ms;
}

/* ---- epoll ---- */
static int64_t do_epoll_wait(uint64_t epfd, uint64_t evp, int64_t max, int64_t timeout_ms)
{
    struct file *ef = lx_getf(epfd);
    if (!ef)
        return -EBADF;
    if (max <= 0 || max > 1024) {
        file_close(ef);
        return -EINVAL;
    }
    if (!lok(evp, (uint64_t)max * 12, true)) {
        file_close(ef);
        return -EFAULT;
    }
    int64_t r = epoll_wait_op(ef, (void *)evp, (int)max, timeout_ms);
    file_close(ef);
    return r;
}

#define LX_O_CLOEXEC 02000000
#define LX_O_NONBLOCK 04000

/* ---- M4 window bridge (WP-204) ----------------------------------------------
 * Private Linux syscall numbers 0x4D00+n (far above any real Linux syscall)
 * map 1:1 to the Monis window syscalls, so the Wayland server (a Linux
 * program) can own Monis windows. Only the compositor binary may use them:
 * otherwise any Linux program could open windows behind its back. */
#define LX_BRIDGE_BASE 0x4D00u
static bool bridge_allowed(void)
{
    return !strcmp(current->exe, "/linux/usr/libexec/monis-wayland") ||
           !strcmp(current->exe, "/usr/libexec/monis-wayland");
}

static int64_t bridge_syscall(uint64_t n, uint64_t a1, uint64_t a2, uint64_t a3)
{
    if (!bridge_allowed())
        return -EPERM;
    switch (n - LX_BRIDGE_BASE) {
    case 0: { /* win_create(const struct win_desc *) */
        if (!lok(a1, sizeof(struct win_desc), false))
            return -EFAULT;
        struct win_desc d;
        memcpy(&d, (const void *)a1, sizeof d);
        d.title[sizeof d.title - 1] = 0;
        kprintf("WINDOW: '%s' created at %lu ms\n", d.title, (unsigned long)timer_ticks());   /* WP-226 */
        prof_window(d.title, current->pid);
        usb_stat_log("at window creation");
        return gui_app_create(&d);
    }
    case 1: { /* win_present(id, const struct win_blit *) */
        if (!lok(a2, sizeof(struct win_blit), false))
            return -EFAULT;
        struct win_blit b;
        memcpy(&b, (const void *)a2, sizeof b);
        if (b.w <= 0 || b.h <= 0 || b.x < 0 || b.y < 0 || b.stride <= 0 || b.stride > 8192 || b.h > 8192 || b.x + b.w > b.stride)
            return -EINVAL;
        uint64_t start = (uint64_t)b.pixels + ((uint64_t)b.y * (uint64_t)b.stride + (uint64_t)b.x) * 4;
        uint64_t len = ((uint64_t)(b.h - 1) * (uint64_t)b.stride + (uint64_t)b.w) * 4;
        if (!lok(start, len, false))
            return -EFAULT;
        return gui_app_present((int)a1, &b);
    }
    case 2: /* win_event(id, struct win_event *, timeout_ms) */
        if (!lok(a2, sizeof(struct win_event), true))
            return -EFAULT;
        return gui_app_event((int)a1, (struct win_event *)a2, (int)(int64_t)a3);
    case 3: /* win_ctl(id, op, arg) */
        if (a2 == WINCTL_SET_TITLE || a2 == WINCTL_SET_APP_ID) {
            char title[PATH_MAX];
            int err = lx_copy_path(title, a3);
            if (err)
                return err;
            return gui_app_ctl((int)a1, (int)a2, (uint64_t)title);
        }
        return gui_app_ctl((int)a1, (int)a2, a3);
    }
    return -ENOSYS;
}

bool lx_ext_syscall(struct regs *r, int64_t *ret)
{
    uint64_t n = r->rax, a1 = r->rdi, a2 = r->rsi, a3 = r->rdx, a4 = r->r10, a5 = r->r8, a6 = r->r9;
    (void)a5;

    if (n >= LX_BRIDGE_BASE && n < LX_BRIDGE_BASE + 4) {
        *ret = bridge_syscall(n, a1, a2, a3);
        return true;
    }
    switch (n) {
    case 90: case 91: case 92: case 93: case 94: case 260: case 268:
        /* chmod/fchmod/chown/fchown/lchown/fchownat/fchmodat: no permission model, accepted */
        *ret = 0;
        return true;
    case 122: case 123:   /* setfsuid/setfsgid: returns the previous id (always root) */
        *ret = 0;
        return true;
    case 86: case 265:    /* link/linkat: no hard links (fontconfig falls back to mkdir locks on EPERM) */
        *ret = -EPERM;
        return true;
    case 73: { /* flock(fd, op): single-machine advisory locking, nothing can conflict (libwayland's socket lock) */
        struct file *f = lx_getf(a1);
        *ret = f ? 0 : -EBADF;
        if (f) file_close(f);
        return true;
    }
    case 7:   /* poll(fds, nfds, timeout_ms) */
        *ret = do_poll(a1, a2, (int32_t)a3 < 0 ? -1 : (int32_t)a3);
        return true;
    case 271: { /* ppoll(fds, nfds, tmo_p, sigmask, sigsetsize) */
        bool err;
        int64_t ms = ts_to_ms(a3, &err);
        if (err) { *ret = ms; return true; }
        struct sigswap ss;
        int e = sigswap_begin(&ss, a4, a5);
        if (e) { *ret = e; return true; }
        *ret = do_poll(a1, a2, ms);
        sigswap_end(&ss);
        return true;
    }
    case 23: { /* select(nfds, r, w, x, timeval*) */
        int64_t ms = -1;
        if (a5) {
            if (!lok(a5, sizeof(struct linux_timeval), false)) { *ret = -EFAULT; return true; }
            struct linux_timeval tv = *(struct linux_timeval *)a5;
            if (tv.tv_sec < 0 || tv.tv_usec < 0) { *ret = -EINVAL; return true; }
            ms = tv.tv_sec * 1000 + (tv.tv_usec + 999) / 1000;
        }
        *ret = do_select((int64_t)a1, a2, a3, a4, ms);
        return true;
    }
    case 270: { /* pselect6(nfds, r, w, x, timespec*, {sigmask,size}*) */
        bool err;
        int64_t ms = ts_to_ms(a5, &err);
        if (err) { *ret = ms; return true; }
        struct sigswap ss;
        int e = 0;
        ss.active = false;
        if (a6) {
            if (!lok(a6, 16, false)) { *ret = -EFAULT; return true; }
            e = sigswap_begin(&ss, ((uint64_t *)a6)[0], ((uint64_t *)a6)[1]);
        }
        if (e) { *ret = e; return true; }
        *ret = do_select((int64_t)a1, a2, a3, a4, ms);
        sigswap_end(&ss);
        return true;
    }

    case 284:   /* eventfd(initval) */
    case 290: { /* eventfd2(initval, flags) */
        int flags = n == 290 ? (int)a2 : 0;
        if (flags & ~(1 | LX_O_NONBLOCK | LX_O_CLOEXEC)) { *ret = -EINVAL; return true; }
        struct file *f;
        int e = eventfd_make((unsigned)a1, flags, &f);
        if (e) { *ret = e; return true; }
        *ret = lx_install_fd(f, flags & LX_O_CLOEXEC);
        return true;
    }
    case 283: { /* timerfd_create(clockid, flags) */
        if ((a1 != 0 && a1 != 1 && a1 != 7 && a1 != 9) || (a2 & ~(uint64_t)(LX_O_NONBLOCK | LX_O_CLOEXEC))) { *ret = -EINVAL; return true; }
        struct file *f;
        int e = timerfd_make((int)a1, (int)a2, &f);
        if (e) { *ret = e; return true; }
        *ret = lx_install_fd(f, a2 & LX_O_CLOEXEC);
        return true;
    }
    case 286: { /* timerfd_settime(fd, flags, new, old) */
        struct file *f = lx_getf(a1);
        if (!f) { *ret = -EBADF; return true; }
        if (!lok(a3, 32, false) || (a4 && !lok(a4, 32, true))) { file_close(f); *ret = -EFAULT; return true; }
        int64_t *nv = (int64_t *)a3;       /* interval {sec,nsec}, value {sec,nsec} */
        for (int i = 0; i < 4; i++)
            if (nv[i] < 0) { file_close(f); *ret = -EINVAL; return true; }
        uint64_t iv = (uint64_t)nv[0] * 1000 + ((uint64_t)nv[1] + 999999) / 1000000;
        uint64_t va = (uint64_t)nv[2] * 1000 + ((uint64_t)nv[3] + 999999) / 1000000;
        if (nv[2] == 0 && nv[3] == 0)
            va = 0;
        else if (va == 0)
            va = 1;
        uint64_t ov = 0, oi = 0;
        int e = timerfd_settime(f, (int)a2, va, iv, &ov, &oi);
        file_close(f);
        if (!e && a4) {
            int64_t *o = (int64_t *)a4;
            o[0] = (int64_t)(oi / 1000); o[1] = (int64_t)(oi % 1000) * 1000000;
            o[2] = (int64_t)(ov / 1000); o[3] = (int64_t)(ov % 1000) * 1000000;
        }
        *ret = e;
        return true;
    }
    case 287: { /* timerfd_gettime(fd, cur) */
        struct file *f = lx_getf(a1);
        if (!f) { *ret = -EBADF; return true; }
        if (!lok(a2, 32, true)) { file_close(f); *ret = -EFAULT; return true; }
        uint64_t ov = 0, oi = 0;
        int e = timerfd_get(f, &ov, &oi);
        file_close(f);
        int64_t *o = (int64_t *)a2;
        o[0] = (int64_t)(oi / 1000); o[1] = (int64_t)(oi % 1000) * 1000000;
        o[2] = (int64_t)(ov / 1000); o[3] = (int64_t)(ov % 1000) * 1000000;
        *ret = e;
        return true;
    }
    case 213:   /* epoll_create(size) */
    case 291: { /* epoll_create1(flags) */
        int flags = n == 291 ? (int)a1 : 0;
        if (n == 213 && (int)a1 <= 0) { *ret = -EINVAL; return true; }
        struct file *f;
        int e = epoll_make(flags, &f);
        if (e) { *ret = e; return true; }
        *ret = lx_install_fd(f, flags & LX_O_CLOEXEC);
        return true;
    }
    case 233: { /* epoll_ctl(epfd, op, fd, event*) */
        struct file *ef = lx_getf(a1), *tf = lx_getf(a3);
        if (!ef || !tf) {
            if (ef) file_close(ef);
            if (tf) file_close(tf);
            *ret = -EBADF;
            return true;
        }
        uint32_t ev = 0;
        uint64_t data = 0;
        if (a2 != 2) {
            if (!lok(a4, 12, false)) {
                file_close(ef);
                file_close(tf);
                *ret = -EFAULT;
                return true;
            }
            memcpy(&ev, (void *)a4, 4);
            memcpy(&data, (uint8_t *)a4 + 4, 8);
        }
        *ret = epoll_ctl_op(ef, (int)a2, (int)a3, tf, ev, data);
        file_close(ef);
        file_close(tf);
        return true;
    }
    case 232:   /* epoll_wait(epfd, events, maxevents, timeout) */
        *ret = do_epoll_wait(a1, a2, (int32_t)a3, (int32_t)a4 < 0 ? -1 : (int32_t)a4);
        return true;
    case 281: { /* epoll_pwait(epfd, events, maxevents, timeout, sigmask, sigsetsize) */
        struct sigswap ss;
        int e = sigswap_begin(&ss, a5, a6);
        if (e) { *ret = e; return true; }
        *ret = do_epoll_wait(a1, a2, (int32_t)a3, (int32_t)a4 < 0 ? -1 : (int32_t)a4);
        sigswap_end(&ss);
        return true;
    }
    case 441: { /* epoll_pwait2(epfd, events, maxevents, timespec*, sigmask, sigsetsize) */
        bool err;
        int64_t ms = ts_to_ms(a4, &err);
        if (err) { *ret = ms; return true; }
        struct sigswap ss;
        int e = sigswap_begin(&ss, a5, a6);
        if (e) { *ret = e; return true; }
        *ret = do_epoll_wait(a1, a2, (int32_t)a3, ms);
        sigswap_end(&ss);
        return true;
    }
    default:
        break;
    }
    if (lx_mem_syscall(r, ret) || lx_fs_syscall(r, ret))
        return true;
    return lx_sock_syscall(r, ret);
}

/* ---- DRM /dev/dri/card0 & /dev/dri/renderD128 -> LinuxKPI DRM/KMS/GEM ---- */
#include "../linuxkpi/include/drm/drm_monis.h"

void dri_dev_init(void)
{
    static const struct dev_ops dri_node_ops = { NULL, NULL, NULL, NULL };
    int err = 0;
    vfs_mkdir("/dev/dri");
    vfs_create("/dev/dri/card0", S_IFCHR | 0666, &dri_node_ops, &err);
    vfs_create("/dev/dri/renderD128", S_IFCHR | 0666, &dri_node_ops, &err);
}

struct file *dri_open(const char *path, int flags, int *err)
{
    return monis_drm_open(path, flags, err);
}

bool dri_is(const struct file *f)
{
    return monis_drm_is(f);
}

int64_t dri_ioctl(struct file *f, uint64_t req, uint64_t arg)
{
    return monis_drm_ioctl(f, req, arg);
}
