/* Linux AF_INET sockets (WP-208, Firefox prerequisite). */
#include "arch.h"
#include "lib.h"
#include "sched.h"
#include "fs.h"
#include "mm.h"
#include "net.h"
#include "unix.h"
#include "linux.h"
#include "linux_abi.h"
#include "linux_ext.h"
#include "monis/abi.h"

#define lok lx_ok

#define MSG_NOSIGNAL     0x4000
#define ENOPROTOOPT_K    92

struct msghdr_k {
    uint64_t name;
    uint32_t namelen, _pad;
    uint64_t iov;
    uint64_t iovlen;
    uint64_t control;
    uint64_t controllen;
    int32_t flags;
};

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

/* ======================= AF_INET (WP-208) =======================
 * Linux personality sockets on top of the Monis TCP/UDP stack (kernel/net/socket.c).
 * A struct file with ->sock set; blocking follows the open file's O_NONBLOCK
 * (synced into the socket on every call) and MSG_DONTWAIT. Readiness lives in
 * sock_poll(), woken by the TCP/UDP input paths through wakeup(). */
#define LX_AF_INET      2
#define EOPNOTSUPP_K    95

static int in_addr(uint64_t addr, uint64_t alen, struct sockaddr_in *sa)
{
    if (alen < 8)
        return -EINVAL;
    uint64_t n = alen < sizeof *sa ? alen : sizeof *sa;
    if (!lok(addr, n, false))
        return -EFAULT;
    memset(sa, 0, sizeof *sa);
    memcpy(sa, (void *)addr, n);
    if (sa->sin_family != LX_AF_INET)
        return -EAFNOSUPPORT;
    return 0;
}

static int in_fill(const struct sockaddr_in *sa, uint64_t addr, uint64_t alenp)
{
    if (!alenp || !addr)
        return 0;
    if (!lok(alenp, 4, true))
        return -EFAULT;
    uint32_t cap = *(uint32_t *)alenp;
    uint32_t n = cap < sizeof *sa ? cap : (uint32_t)sizeof *sa;
    if (n && !lok(addr, n, true))
        return -EFAULT;
    memcpy((void *)addr, sa, n);
    *(uint32_t *)alenp = sizeof *sa;
    return 0;
}

static int64_t in_sendto(struct file *f, const void *buf, size_t len, int flags, const struct sockaddr_in *sa)
{
    ssize_t rr = sock_send(f->sock, buf, len, flags, sa);
    if (rr == -EPIPE && !(flags & MSG_NOSIGNAL))
        signal_send_thread(current, LINUX_SIGPIPE, NULL);
    return rr;
}

static int64_t in_sendmsg(struct file *f, uint64_t mhp, int flags)
{
    if (!lok(mhp, sizeof(struct msghdr_k), false))
        return -EFAULT;
    struct msghdr_k mh = *(struct msghdr_k *)mhp;
    struct sockaddr_in sa, *sap = NULL;
    if (mh.name && mh.namelen) {
        int e = in_addr(mh.name, mh.namelen, &sa);
        if (e)
            return e;
        sap = &sa;
    }
    int64_t err = 0;
    struct uiov *iov = copy_iov(mh.iov, mh.iovlen, false, &err);
    if (!iov)
        return err ? err : in_sendto(f, "", 0, flags, sap);
    uint64_t sum = 0;
    for (uint64_t i = 0; i < mh.iovlen; i++)
        sum += iov[i].len;
    int64_t total = 0;
    if (sock_type(f->sock) != SOCK_STREAM) {
        /* datagram: gather the vector into one packet */
        uint8_t *tmp = kmalloc(sum ? sum : 1);
        if (!tmp) {
            kfree(iov);
            return -ENOMEM;
        }
        size_t o = 0;
        for (uint64_t i = 0; i < mh.iovlen; i++) {
            memcpy(tmp + o, (void *)iov[i].base, iov[i].len);
            o += iov[i].len;
        }
        total = in_sendto(f, tmp, o, flags, sap);
        kfree(tmp);
    } else {
        for (uint64_t i = 0; i < mh.iovlen; i++) {
            if (!iov[i].len)
                continue;
            int64_t r = in_sendto(f, (void *)iov[i].base, iov[i].len, flags, NULL);
            if (r < 0) {
                if (!total)
                    total = r;
                break;
            }
            total += r;
            if ((uint64_t)r < iov[i].len)
                break;
        }
    }
    kfree(iov);
    return total;
}

static int64_t in_recvmsg(struct file *f, uint64_t mhp, int flags)
{
    if (!lok(mhp, sizeof(struct msghdr_k), true))
        return -EFAULT;
    struct msghdr_k *mh = (struct msghdr_k *)mhp;
    int64_t err = 0;
    struct uiov *iov = copy_iov(mh->iov, mh->iovlen, true, &err);
    if (!iov)
        return err;
    uint64_t sum = 0;
    for (uint64_t i = 0; i < mh->iovlen; i++)
        sum += iov[i].len;
    if (sum > 65536)
        sum = 65536;
    uint8_t *tmp = kmalloc(sum ? sum : 1);
    if (!tmp) {
        kfree(iov);
        return -ENOMEM;
    }
    struct sockaddr_in sa;
    memset(&sa, 0, sizeof sa);
    ssize_t r = sock_recv(f->sock, tmp, sum, flags, &sa);
    if (r >= 0) {
        size_t o = 0;
        for (uint64_t i = 0; i < mh->iovlen && o < (size_t)r; i++) {
            size_t c = iov[i].len < (size_t)r - o ? iov[i].len : (size_t)r - o;
            memcpy((void *)iov[i].base, tmp + o, c);
            o += c;
        }
        if (mh->name && mh->namelen) {
            uint32_t n = mh->namelen < sizeof sa ? mh->namelen : (uint32_t)sizeof sa;
            if (lok(mh->name, n, true))
                memcpy((void *)mh->name, &sa, n);
            mh->namelen = sizeof sa;
        } else {
            mh->namelen = 0;
        }
        mh->controllen = 0;
        mh->flags = 0;
    }
    kfree(tmp);
    kfree(iov);
    return r;
}

static int in_optval(uint64_t val, uint64_t len)
{
    if (len < 4 || !lok(val, 4, false))
        return 0;
    return *(int *)val;
}

static void in_setbit(uint32_t *ob, uint32_t bit, int v)
{
    *ob = v ? (*ob | bit) : (*ob & ~bit);
}

static int64_t in_setsockopt(struct file *f, int level, int opt, uint64_t val, uint64_t len)
{
    struct socket *s = f->sock;
    uint32_t *ob = sock_optbits(s);
    int v = in_optval(val, len);
    if (level == 1) {                              /* SOL_SOCKET */
        switch (opt) {
        case 2:  in_setbit(ob, LSO_REUSEADDR, v); return 0;
        case 9:  in_setbit(ob, LSO_KEEPALIVE, v); return 0;
        case 6:  in_setbit(ob, LSO_BROADCAST, v); return 0;
        case 1: case 7: case 8: case 10: case 12: case 13: case 15: case 18: case 19:
        case 29: case 32: case 33: case 35: case 36:
            return 0;                              /* DEBUG, SNDBUF/RCVBUF(+FORCE), OOBINLINE, PRIORITY, LINGER, REUSEPORT... */
        case 20:                                   /* SO_RCVTIMEO (struct timeval) */
        case 21: {                                 /* SO_SNDTIMEO */
            if (len < 16 || !lok(val, 16, false))
                return -EINVAL;
            if (opt == 20) {
                int64_t sec = ((int64_t *)val)[0], us = ((int64_t *)val)[1];
                sock_setopt(s, SO_RCVTIMEO_MS, (uint64_t)(sec * 1000 + us / 1000));
            }
            return 0;
        }
        }
        return -ENOPROTOOPT_K;
    }
    if (level == 6) {                              /* IPPROTO_TCP */
        if (opt == 1) {
            in_setbit(ob, LSO_NODELAY, v);
            return 0;
        }
        switch (opt) {
        case 2: case 3: case 4: case 5: case 6: case 7: case 9: case 10: case 12: case 13: case 15: case 18: case 23: case 24:
            return 0;                              /* MAXSEG, CORK, KEEP*, USER_TIMEOUT, QUICKACK, FASTOPEN... */
        }
        return -ENOPROTOOPT_K;
    }
    if (level == 0) {                              /* IPPROTO_IP */
        switch (opt) {
        case 1: case 2: case 3: case 8: case 10: case 11: case 12: case 14: case 15: case 32: case 33: case 35: case 49:
            return 0;                              /* TOS, TTL, RETOPTS, PKTINFO, MTU_DISCOVER, RECVERR, multicast... */
        }
        return -ENOPROTOOPT_K;
    }
    return -ENOPROTOOPT_K;
}

static int64_t in_getsockopt(struct file *f, int level, int opt, uint64_t val, uint64_t lenp)
{
    struct socket *s = f->sock;
    if (!lok(lenp, 4, true))
        return -EFAULT;
    uint32_t cap = *(uint32_t *)lenp;
    uint32_t ob = *sock_optbits(s);
    int32_t v[4] = { 0, 0, 0, 0 };
    uint32_t len = 4;
    if (level == 1) {
        switch (opt) {
        case 2:  v[0] = !!(ob & LSO_REUSEADDR); break;
        case 3:  v[0] = sock_type(s); break;
        case 4:  v[0] = sock_error(s); break;
        case 6:  v[0] = !!(ob & LSO_BROADCAST); break;
        case 7:  v[0] = 65536; break;
        case 8:  v[0] = 131072; break;
        case 9:  v[0] = !!(ob & LSO_KEEPALIVE); break;
        case 30: v[0] = 0; break;                  /* SO_ACCEPTCONN */
        case 38: v[0] = 0; break;                  /* SO_PROTOCOL */
        case 39: v[0] = LX_AF_INET; break;         /* SO_DOMAIN */
        case 13: len = 8; break;                   /* SO_LINGER {0,0} */
        case 20: case 21: len = 16; break;         /* timeouts reported as 0 */
        default: return -ENOPROTOOPT_K;
        }
    } else if (level == 6 && opt == 1) {
        v[0] = !!(ob & LSO_NODELAY);
    } else if (level == 6 || level == 0) {
        v[0] = 0;
    } else {
        return -ENOPROTOOPT_K;
    }
    uint32_t w = len < cap ? len : cap;
    if (w && !lok(val, w, true))
        return -EFAULT;
    memcpy((void *)val, v, w);
    *(uint32_t *)lenp = len;
    return 0;
}

/* Dispatches the socket syscalls whose fd is an inet socket. */
int64_t lx_inet_socket(uint64_t type, uint64_t proto)
{
    int fl = (int)type & (04000 | 02000000);
    struct file *f;
    int e = sock_create(LX_AF_INET, (int)type & 0xf, (int)proto, &f);
    if (e)
        return e;
    if (fl & 04000)
        f->flags |= O_NONBLOCK;
    return lx_install_fd(f, fl & 02000000);
}

bool lx_inet_call(struct regs *r, struct file *f, int64_t *ret)
{
    uint64_t n = r->rax, a2 = r->rsi, a3 = r->rdx, a4 = r->r10, a5 = r->r8, a6 = r->r9;
    struct sockaddr_in sa;
    sock_set_fnb(f->sock, f->flags & O_NONBLOCK);
    switch (n) {
    case 49: {      /* bind */
        int e = in_addr(a2, a3, &sa);
        *ret = e ? e : sock_bind(f->sock, &sa);
        return true;
    }
    case 50:        /* listen(fd, backlog) */
        *ret = sock_type(f->sock) == SOCK_STREAM ? sock_listen(f->sock, (int)a2) : -EOPNOTSUPP_K;
        return true;
    case 43:
    case 288: {     /* accept / accept4(fd, addr, alenp, flags) */
        if (sock_type(f->sock) != SOCK_STREAM) { *ret = -EOPNOTSUPP_K; return true; }
        uint64_t fl = n == 288 ? a4 : 0;
        struct file *nf;
        int e = sock_accept(f->sock, &nf, &sa, f->flags & O_NONBLOCK);
        if (e) { *ret = e; return true; }
        if (fl & 04000)
            nf->flags |= O_NONBLOCK;
        if (a2 && a3)
            in_fill(&sa, a2, a3);
        *ret = lx_install_fd(nf, fl & 02000000);
        return true;
    }
    case 42: {      /* connect */
        int e = in_addr(a2, a3, &sa);
        *ret = e ? e : sock_connect_lx(f->sock, &sa);
        return true;
    }
    case 44: {      /* sendto(fd, buf, len, flags, addr, alen) */
        if (a3 && !lok(a2, a3, false)) { *ret = -EFAULT; return true; }
        struct sockaddr_in *sap = NULL;
        if (a5 && a6) {
            int e = in_addr(a5, a6, &sa);
            if (e) { *ret = e; return true; }
            sap = &sa;
        }
        *ret = in_sendto(f, (const void *)a2, a3, (int)a4, sap);
        return true;
    }
    case 45: {      /* recvfrom(fd, buf, len, flags, addr, alenp) */
        if (a3 && !lok(a2, a3, true)) { *ret = -EFAULT; return true; }
        *ret = sock_recv(f->sock, (void *)a2, a3, (int)a4, &sa);
        if (*ret >= 0 && a5 && a6)
            in_fill(&sa, a5, a6);
        return true;
    }
    case 307: {     /* sendmmsg(fd, struct mmsghdr *vec, vlen, flags): glibc's resolver sends A + AAAA with it */
        uint32_t vlen = (uint32_t)a3 > 1024 ? 1024 : (uint32_t)a3;
        if (!vlen) { *ret = 0; return true; }
        if (!lok(a2, (uint64_t)vlen * 64, true)) { *ret = -EFAULT; return true; }
        uint32_t i = 0;
        int64_t last = 0;
        for (; i < vlen; i++) {
            last = in_sendmsg(f, a2 + (uint64_t)i * 64, (int)a4);
            if (last < 0)
                break;
            *(uint32_t *)(a2 + (uint64_t)i * 64 + 56) = (uint32_t)last;      /* mmsghdr.msg_len */
        }
        *ret = i ? (int64_t)i : last;
        return true;
    }
    case 299: {     /* recvmmsg(fd, vec, vlen, flags, timeout): first message may block, the rest do not */
        uint32_t vlen = (uint32_t)a3 > 1024 ? 1024 : (uint32_t)a3;
        if (!vlen) { *ret = 0; return true; }
        if (!lok(a2, (uint64_t)vlen * 64, true)) { *ret = -EFAULT; return true; }
        uint32_t i = 0;
        int64_t last = 0;
        for (; i < vlen; i++) {
            int fl = (int)a4 & ~0x10000;                                    /* drop MSG_WAITFORONE */
            if (i)
                fl |= 0x40;                                                 /* MSG_DONTWAIT */
            last = in_recvmsg(f, a2 + (uint64_t)i * 64, fl);
            if (last < 0)
                break;
            *(uint32_t *)(a2 + (uint64_t)i * 64 + 56) = (uint32_t)last;
        }
        *ret = i ? (int64_t)i : last;
        return true;
    }
    case 46:
        *ret = in_sendmsg(f, a2, (int)a3);
        return true;
    case 47:
        *ret = in_recvmsg(f, a2, (int)a3);
        return true;
    case 48:        /* shutdown */
        *ret = sock_shutdown(f->sock, (int)a2);
        return true;
    case 51:
    case 52: {      /* getsockname / getpeername */
        int e = sock_getname(f->sock, n == 52, &sa);
        *ret = e ? e : in_fill(&sa, a2, a3);
        return true;
    }
    case 54:
        *ret = in_setsockopt(f, (int)a2, (int)a3, a4, a5);
        return true;
    case 55:
        *ret = in_getsockopt(f, (int)a2, (int)a3, a4, a5);
        return true;
    }
    return false;
}

/* ioctl on an inet socket: FIONREAD / FIONBIO; everything else is not a tty. */
int64_t lx_inet_ioctl(struct file *f, uint64_t req, uint64_t arg)
{
    if (req == 0x541B) {            /* FIONREAD */
        if (!lok(arg, 4, true))
            return -EFAULT;
        *(int *)arg = (int)sock_nread(f->sock);
        return 0;
    }
    if (req == 0x5421) {            /* FIONBIO */
        if (!lok(arg, 4, false))
            return -EFAULT;
        if (*(int *)arg)
            f->flags |= O_NONBLOCK;
        else
            f->flags &= ~O_NONBLOCK;
        return 0;
    }
    return -ENOTTY;
}
