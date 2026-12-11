/* Linux socket syscalls for AF_UNIX (WP-203 step 3). */
#include "arch.h"
#include "lib.h"
#include "sched.h"
#include "fs.h"
#include "mm.h"
#include "unix.h"
#include "linux.h"
#include "linux_abi.h"
#include "linux_ext.h"
#include "monis/abi.h"

#define lok lx_ok

#define LX_AF_UNIX      1
#define LX_SOCK_NONBLOCK 04000
#define LX_SOCK_CLOEXEC  02000000
#define MSG_NOSIGNAL     0x4000
#define MSG_CMSG_CLOEXEC 0x40000000
#define SCM_MAX          253
#define ENOPROTOOPT_K    92
#define EADDRNOTAVAIL_K  99

struct msghdr_k {
    uint64_t name;
    uint32_t namelen, _pad;
    uint64_t iov;
    uint64_t iovlen;
    uint64_t control;
    uint64_t controllen;
    int32_t flags;
};

struct cmsghdr_k {
    uint64_t len;
    int32_t level, type;
};

/* sockaddr_un -> a kernel path string. */
static int sun_path(uint64_t addr, uint64_t alen, char *path)
{
    if (alen < 3 || alen > 110)
        return -EINVAL;
    if (!lok(addr, alen, false))
        return -EFAULT;
    if (*(uint16_t *)addr != LX_AF_UNIX)
        return -EAFNOSUPPORT;
    size_t n = alen - 2;
    const char *p = (const char *)addr + 2;
    if (p[0] == 0)
        return -EADDRNOTAVAIL_K;
    size_t i = 0;
    for (; i < n && p[i]; i++)
        path[i] = p[i];
    path[i] = 0;
    return 0;
}

static int sun_fill(struct file *f, bool peer, uint64_t addr, uint64_t alenp)
{
    if (!lok(alenp, 4, true))
        return -EFAULT;
    uint32_t cap = *(uint32_t *)alenp;
    char path[110];
    int l = unix_getname(f, peer, path, sizeof path);
    if (l < 0)
        return l;
    uint8_t out[112];
    memset(out, 0, sizeof out);
    *(uint16_t *)out = LX_AF_UNIX;
    uint32_t full = 2;
    if (l > 0) {
        memcpy(out + 2, path, (size_t)l + 1);
        full = 2 + (uint32_t)l + 1;
    }
    uint32_t n = full < cap ? full : cap;
    if (n && !lok(addr, n, true))
        return -EFAULT;
    memcpy((void *)addr, out, n);
    *(uint32_t *)alenp = full;
    return 0;
}

static struct file *getsock(uint64_t fd, int64_t *err)
{
    struct file *f = lx_getf(fd);
    if (!f) {
        *err = -EBADF;
        return NULL;
    }
    if (!unix_is(f)) {
        file_close(f);
        *err = -ENOTSOCK;
        return NULL;
    }
    return f;
}

/* Copies and validates a user iovec array into a kernel array (caller kfree()s). */
static struct uiov *copy_iov(uint64_t iovp, uint64_t cnt, bool write, int64_t *err)
{
    if (cnt == 0 || cnt > 1024) {
        *err = cnt == 0 ? 0 : -EMSGSIZE;
        return NULL;
    }
    if (!lok(iovp, cnt * 16, false)) {
        *err = -EFAULT;
        return NULL;
    }
    struct uiov *v = kmalloc(cnt * sizeof *v);
    if (!v) {
        *err = -ENOMEM;
        return NULL;
    }
    memcpy(v, (void *)iovp, cnt * sizeof *v);
    for (uint64_t i = 0; i < cnt; i++)
        if (v[i].len && !lok(v[i].base, v[i].len, write)) {
            kfree(v);
            *err = -EFAULT;
            return NULL;
        }
    return v;
}

static int64_t do_sendmsg(struct file *f, uint64_t mhp, int flags)
{
    if (!lok(mhp, sizeof(struct msghdr_k), false))
        return -EFAULT;
    struct msghdr_k mh = *(struct msghdr_k *)mhp;
    int64_t err = 0;
    struct uiov *iov = copy_iov(mh.iov, mh.iovlen, false, &err);
    struct uiov empty = { 0, 0 };
    int iovcnt = (int)mh.iovlen;
    if (!iov) {
        if (err)
            return err;
        iov = &empty;
        iovcnt = 1;
    }
    struct file *fds[SCM_MAX];
    int nfds = 0;
    if (mh.control && mh.controllen >= sizeof(struct cmsghdr_k)) {
        if (!lok(mh.control, mh.controllen, false)) {
            err = -EFAULT;
            goto out;
        }
        uint64_t off = 0;
        while (off + sizeof(struct cmsghdr_k) <= mh.controllen) {
            struct cmsghdr_k *c = (struct cmsghdr_k *)(mh.control + off);
            if (c->len < sizeof *c || off + c->len > mh.controllen) {
                err = -EINVAL;
                goto out;
            }
            if (c->level == 1 && c->type == 1) {          /* SOL_SOCKET / SCM_RIGHTS */
                int n = (int)((c->len - sizeof *c) / 4);
                const int32_t *fp = (const int32_t *)(c + 1);
                for (int i = 0; i < n; i++) {
                    struct file *tf = fp[i] >= 0 ? lx_getf((uint64_t)fp[i]) : NULL;
                    if (!tf || nfds >= SCM_MAX) {
                        err = tf ? -EINVAL : -EBADF;
                        goto out;
                    }
                    fds[nfds++] = tf;
                }
            }
            off += (c->len + 7) & ~7ULL;
        }
    }
    {
        ssize_t r = unix_send(f, iov, iovcnt, nfds ? fds : NULL, nfds, flags);
        nfds = 0;                                           /* consumed (or closed) by unix_send */
        if (r == -EPIPE && !(flags & MSG_NOSIGNAL))
            signal_send_thread(current, LINUX_SIGPIPE, NULL);
        err = r;
    }
out:
    for (int i = 0; i < nfds; i++)
        file_close(fds[i]);
    if (iov != &empty)
        kfree(iov);
    return err;
}

static int64_t do_recvmsg(struct file *f, uint64_t mhp, int flags)
{
    if (!lok(mhp, sizeof(struct msghdr_k), true))
        return -EFAULT;
    struct msghdr_k *mh = (struct msghdr_k *)mhp;
    int64_t err = 0;
    struct uiov *iov = copy_iov(mh->iov, mh->iovlen, true, &err);
    struct uiov empty = { 0, 0 };
    int iovcnt = (int)mh->iovlen;
    if (!iov) {
        if (err)
            return err;
        iov = &empty;
        iovcnt = 1;
    }
    uint64_t cl = mh->control ? mh->controllen : 0;
    if (cl && !lok(mh->control, cl, true)) {
        if (iov != &empty)
            kfree(iov);
        return -EFAULT;
    }
    struct file *fds[SCM_MAX];
    int nfds = cl >= 16 + 4 ? (int)((cl - 16) / 4) : 0;
    if (nfds > SCM_MAX)
        nfds = SCM_MAX;
    int pid = 0, mflags = 0;
    ssize_t r = unix_recv(f, iov, iovcnt, flags, fds, &nfds, &pid, &mflags);
    if (iov != &empty)
        kfree(iov);
    if (r < 0)
        return r;
    uint64_t used = 0;
    if (nfds > 0) {
        struct cmsghdr_k *c = (struct cmsghdr_k *)mh->control;
        c->len = 16 + 4 * (uint64_t)nfds;
        c->level = 1;
        c->type = 1;
        int32_t *fp = (int32_t *)(c + 1);
        for (int i = 0; i < nfds; i++) {
            int fd = lx_install_fd(fds[i], flags & MSG_CMSG_CLOEXEC);
            fp[i] = fd;                                  /* on failure the file was closed; -1 reported */
        }
        used = (c->len + 7) & ~7ULL;
    }
    if (unix_get_passcred(f) && pid) {
        if (used + 28 <= cl) {
            struct cmsghdr_k *c = (struct cmsghdr_k *)(mh->control + used);
            c->len = 28;
            c->level = 1;
            c->type = 2;                                 /* SCM_CREDENTIALS */
            int32_t *p = (int32_t *)(c + 1);
            p[0] = pid; p[1] = 0; p[2] = 0;
            used += 32;
        } else {
            mflags |= 0x8;
        }
    }
    mh->controllen = used;
    mh->namelen = 0;
    mh->flags = mflags;
    return r;
}

bool lx_sock_syscall(struct regs *r, int64_t *ret)
{
    uint64_t n = r->rax, a1 = r->rdi, a2 = r->rsi, a3 = r->rdx, a4 = r->r10, a5 = r->r8, a6 = r->r9;
    (void)a6;
    int64_t err = 0;
    if (n == 41 && a1 == 2) {                    /* AF_INET (WP-208) */
        *ret = lx_inet_socket(a2, a3);
        return true;
    }
    if (n == 53 && a1 == 2) {
        *ret = -95;                              /* EOPNOTSUPP */
        return true;
    }
    if ((n >= 42 && n <= 52 && n != 53) || n == 54 || n == 55 || n == 288 || n == 307 || n == 299) {
        struct file *f0 = lx_getf(a1);
        bool handled = f0 && f0->sock && lx_inet_call(r, f0, ret);
        if (f0)
            file_close(f0);
        if (handled)
            return true;
    }
    switch (n) {
    case 41: {      /* socket(domain, type, protocol) */
        if (a1 != LX_AF_UNIX) { *ret = -EAFNOSUPPORT; return true; }
        int type = (int)a2 & 0xf, fl = (int)a2 & (LX_SOCK_NONBLOCK | LX_SOCK_CLOEXEC);
        struct file *f;
        int e = unix_socket(type, fl, &f);
        if (e) { *ret = e; return true; }
        *ret = lx_install_fd(f, fl & LX_SOCK_CLOEXEC);
        return true;
    }
    case 53: {      /* socketpair(domain, type, protocol, int sv[2]) */
        if (a1 != LX_AF_UNIX) { *ret = -EAFNOSUPPORT; return true; }
        if (!lok(a4, 8, true)) { *ret = -EFAULT; return true; }
        int type = (int)a2 & 0xf, fl = (int)a2 & (LX_SOCK_NONBLOCK | LX_SOCK_CLOEXEC);
        struct file *x, *y;
        int e = unix_socketpair(type, fl, &x, &y);
        if (e) { *ret = e; return true; }
        int fa = lx_install_fd(x, fl & LX_SOCK_CLOEXEC);
        if (fa < 0) { file_close(y); *ret = fa; return true; }
        int fb = lx_install_fd(y, fl & LX_SOCK_CLOEXEC);
        if (fb < 0) {
            uint64_t ffl = spin_lock_irqsave(&current->files->lock);
            current->files->fds[fa] = NULL;
            spin_unlock_irqrestore(&current->files->lock, ffl);
            file_close(x); *ret = fb; return true;
        }
        ((int *)a4)[0] = fa;
        ((int *)a4)[1] = fb;
        *ret = 0;
        return true;
    }
    case 49: {      /* bind */
        struct file *f = getsock(a1, &err);
        if (!f) { *ret = err; return true; }
        char path[112];
        int e = sun_path(a2, a3, path);
        *ret = e ? e : unix_bind(f, path);
        file_close(f);
        return true;
    }
    case 50: {      /* listen */
        struct file *f = getsock(a1, &err);
        *ret = f ? unix_listen(f, (int)a2) : err;
        if (f) file_close(f);
        return true;
    }
    case 42: {      /* connect */
        struct file *f = getsock(a1, &err);
        if (!f) { *ret = err; return true; }
        char path[112];
        int e = sun_path(a2, a3, path);
        if (e) { file_close(f); *ret = e; return true; }
        struct inode *ino = lx_lookup(path, &e);
        *ret = ino ? unix_connect(f, ino) : e;
        file_close(f);
        return true;
    }
    case 43:
    case 288: {     /* accept(fd, addr, addrlen) / accept4(.., flags) */
        struct file *f = getsock(a1, &err);
        if (!f) { *ret = err; return true; }
        int fl = n == 288 ? (int)a4 & (LX_SOCK_NONBLOCK | LX_SOCK_CLOEXEC) : 0;
        struct file *nf;
        int e = unix_accept(f, fl, &nf);
        file_close(f);
        if (e) { *ret = e; return true; }
        if (a2 && a3)
            sun_fill(nf, true, a2, a3);
        *ret = lx_install_fd(nf, fl & LX_SOCK_CLOEXEC);
        return true;
    }
    case 44: {      /* sendto(fd, buf, len, flags, addr, alen) */
        struct file *f = getsock(a1, &err);
        if (!f) { *ret = err; return true; }
        if (a3 && !lok(a2, a3, false)) { file_close(f); *ret = -EFAULT; return true; }
        if (a3 == 0) { file_close(f); *ret = 0; return true; }
        struct uiov iov = { a2, a3 };
        ssize_t rr = unix_send(f, &iov, 1, NULL, 0, (int)a4);
        file_close(f);
        if (rr == -EPIPE && !((int)a4 & MSG_NOSIGNAL))
            signal_send_thread(current, LINUX_SIGPIPE, NULL);
        *ret = rr;
        (void)a5;
        return true;
    }
    case 45: {      /* recvfrom(fd, buf, len, flags, addr, alenp) */
        struct file *f = getsock(a1, &err);
        if (!f) { *ret = err; return true; }
        if (a3 && !lok(a2, a3, true)) { file_close(f); *ret = -EFAULT; return true; }
        struct uiov iov = { a2, a3 };
        struct file *fds[16];
        int nf = 0;
        *ret = unix_recv(f, &iov, 1, (int)a4, fds, &nf, NULL, NULL);
        file_close(f);
        if (*ret >= 0 && a5 && r->r9 && lok(r->r9, 4, true))
            *(uint32_t *)r->r9 = 0;
        return true;
    }
    case 46: {      /* sendmsg */
        struct file *f = getsock(a1, &err);
        *ret = f ? do_sendmsg(f, a2, (int)a3) : err;
        if (f) file_close(f);
        return true;
    }
    case 47: {      /* recvmsg */
        struct file *f = getsock(a1, &err);
        *ret = f ? do_recvmsg(f, a2, (int)a3) : err;
        if (f) file_close(f);
        return true;
    }
    case 48: {      /* shutdown */
        struct file *f = getsock(a1, &err);
        *ret = f ? unix_shutdown(f, (int)a2) : err;
        if (f) file_close(f);
        return true;
    }
    case 51:
    case 52: {      /* getsockname / getpeername */
        struct file *f = getsock(a1, &err);
        *ret = f ? sun_fill(f, n == 52, a2, a3) : err;
        if (f) file_close(f);
        return true;
    }
    case 54: {      /* setsockopt(fd, level, opt, val, len) */
        struct file *f = getsock(a1, &err);
        if (!f) { *ret = err; return true; }
        if (a2 == 1 && a3 == 16 && a4 && lok(a4, 4, false))
            unix_set_passcred(f, *(int *)a4 != 0);
        file_close(f);
        *ret = 0;
        return true;
    }
    case 55: {      /* getsockopt(fd, level, opt, val, lenp) */
        struct file *f = getsock(a1, &err);
        if (!f) { *ret = err; return true; }
        if (!lok(a5, 4, true)) { file_close(f); *ret = -EFAULT; return true; }
        uint32_t cap = *(uint32_t *)a5;
        if (a2 != 1) { file_close(f); *ret = -ENOPROTOOPT_K; return true; }
        int32_t v[3] = { 0, 0, 0 };
        uint32_t len = 4;
        switch (a3) {
        case 17: {      /* SO_PEERCRED */
            int pid;
            int e = unix_peercred(f, &pid);
            if (e) { file_close(f); *ret = e; return true; }
            v[0] = pid; v[1] = 0; v[2] = 0;
            len = 12;
            break;
        }
        case 3:  v[0] = unix_type(f); break;
        case 4:  v[0] = 0; break;
        case 7:
        case 8:  v[0] = 212992; break;
        case 16: v[0] = unix_get_passcred(f); break;
        case 30: v[0] = 0; break;
        default: file_close(f); *ret = -ENOPROTOOPT_K; return true;
        }
        file_close(f);
        uint32_t w = len < cap ? len : cap;
        if (w && !lok(a4, w, true)) { *ret = -EFAULT; return true; }
        memcpy((void *)a4, v, w);
        *(uint32_t *)a5 = len;
        *ret = 0;
        return true;
    }
    default:
        return false;
    }
}
