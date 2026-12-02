/* AF_UNIX sockets (WP-203 step 3): SOCK_STREAM and SOCK_SEQPACKET, bound to
 * filesystem paths (an S_IFSOCK inode), socketpair, SCM_RIGHTS fd passing
 * (the open files travel inside the queued message and are installed by the
 * receiver), sender pid for SCM_CREDENTIALS / SO_PEERCRED, shutdown and
 * poll readiness. Each message carries its own byte range; a stream recv never
 * merges bytes across a message that carries fds. */
#include "fs.h"
#include "mm.h"
#include "lib.h"
#include "sched.h"
#include "arch.h"
#include "unix.h"

#define US_CAP     (256 * 1024)        /* queued bytes per receiving socket */
#define US_CHUNK   (16 * 1024)
#define SOCK_STREAM_K    1
#define SOCK_SEQPACKET_K 5

enum { US_NEW, US_LISTEN, US_CONN };

struct umsg {
    struct umsg *next;
    size_t len, off;
    struct file **files;
    int nfiles;
    int pid;
    uint8_t data[];
};

struct usock {
    int type, state;
    struct usock *peer;
    bool peer_closed, shut_rd, shut_wr, passcred;
    struct umsg *qh, *qt;
    size_t qbytes;
    struct usock *bl_head, *bl_tail, *bl_next;
    int bl_n, bl_max;
    struct inode *bound;
    int pid, peer_pid;
};

static const struct fops unix_fops;

static void umsg_free(struct umsg *m)
{
    for (int i = 0; i < m->nfiles; i++)
        file_close(m->files[i]);
    kfree(m->files);
    kfree(m);
}

static struct usock *us_new(int type)
{
    struct usock *s = kzalloc(sizeof *s);
    if (s) {
        s->type = type;
        s->pid = current->tgid;
    }
    return s;
}

static struct file *us_file(struct usock *s, int flags)
{
    struct file *f = kzalloc(sizeof *f);
    if (!f)
        return NULL;
    f->fops = &unix_fops;
    f->priv = s;
    f->refs = 1;
    f->flags = O_RDWR | (flags & O_NONBLOCK);
    return f;
}

bool unix_is(struct file *f)
{
    return f && f->fops == &unix_fops;
}

int unix_socket(int type, int flags, struct file **out)
{
    if (type != SOCK_STREAM_K && type != SOCK_SEQPACKET_K)
        return -EPROTONOSUPPORT;
    struct usock *s = us_new(type);
    if (!s)
        return -ENOMEM;
    *out = us_file(s, flags);
    if (!*out) {
        kfree(s);
        return -ENOMEM;
    }
    return 0;
}

int unix_socketpair(int type, int flags, struct file **a, struct file **b)
{
    if (type != SOCK_STREAM_K && type != SOCK_SEQPACKET_K)
        return -EPROTONOSUPPORT;
    struct usock *x = us_new(type), *y = us_new(type);
    if (!x || !y) {
        kfree(x);
        kfree(y);
        return -ENOMEM;
    }
    x->state = y->state = US_CONN;
    x->peer = y;
    y->peer = x;
    x->peer_pid = y->peer_pid = current->tgid;
    *a = us_file(x, flags);
    *b = us_file(y, flags);
    if (!*a || !*b) {
        kfree(*a);
        kfree(*b);
        kfree(x);
        kfree(y);
        return -ENOMEM;
    }
    return 0;
}

int unix_bind(struct file *f, const char *path)
{
    struct usock *s = f->priv;
    if (s->bound)
        return -EINVAL;
    int err = 0;
    struct inode *i = vfs_create(path, S_IFSOCK | 0755, NULL, &err);
    if (!i)
        return err == -EEXIST ? -EADDRINUSE : err;
    i->usk = s;
    vfs_iref(i);
    s->bound = i;
    return 0;
}

int unix_listen(struct file *f, int backlog)
{
    struct usock *s = f->priv;
    if (!s->bound || s->state == US_CONN)
        return -EINVAL;
    s->state = US_LISTEN;
    s->bl_max = backlog < 1 ? 1 : (backlog > 128 ? 128 : backlog);
    return 0;
}

int unix_connect(struct file *f, struct inode *target)
{
    struct usock *c = f->priv;
    if (c->state == US_CONN)
        return -EISCONN;
    if (c->state == US_LISTEN)
        return -EINVAL;
    if (!S_ISSOCK_K(target->mode) || !target->usk)
        return -ECONNREFUSED;
    struct usock *l = target->usk;
    if (l->state != US_LISTEN || l->type != c->type)
        return -ECONNREFUSED;
    if (l->bl_n >= l->bl_max)
        return -EAGAIN;
    struct usock *a = us_new(c->type);
    if (!a)
        return -ENOMEM;
    a->pid = l->pid;
    a->state = US_CONN;
    a->peer = c;
    c->peer = a;
    c->state = US_CONN;
    c->peer_closed = false;
    a->peer_pid = c->pid;
    c->peer_pid = l->pid;
    if (l->bl_tail)
        l->bl_tail->bl_next = a;
    else
        l->bl_head = a;
    l->bl_tail = a;
    l->bl_n++;
    wakeup(l);
    return 0;
}

int unix_accept(struct file *f, int flags, struct file **out)
{
    struct usock *l = f->priv;
    if (l->state != US_LISTEN)
        return -EINVAL;
    while (!l->bl_head) {
        if (f->flags & O_NONBLOCK)
            return -EAGAIN;
        if (current->killed)
            return -EINTR;
        if (signal_check_interrupt())
            return -EINTR;
        sleep_on(l);
    }
    struct usock *a = l->bl_head;
    l->bl_head = a->bl_next;
    if (!l->bl_head)
        l->bl_tail = NULL;
    a->bl_next = NULL;
    l->bl_n--;
    a->bound = NULL;
    *out = us_file(a, flags);
    if (!*out) {
        if (a->peer) { a->peer->peer = NULL; a->peer->peer_closed = true; wakeup(a->peer); }
        kfree(a);
        return -ENOMEM;
    }
    return 0;
}

/* Sender side. Takes ownership of the file refs in fds[] (closed on failure). */
ssize_t unix_send(struct file *f, const struct uiov *iov, int iovcnt, struct file **fds, int nfds, int flags)
{
    struct usock *s = f->priv;
    size_t total = 0;
    for (int i = 0; i < iovcnt; i++)
        total += iov[i].len;
    ssize_t ret = 0;
    size_t sent = 0;
    int ii = 0;
    size_t io = 0;
    bool nb = (f->flags & O_NONBLOCK) || (flags & 0x40);
    if (s->state != US_CONN) {
        ret = s->state == US_LISTEN ? -EINVAL : -ENOTCONN;
        goto fail;
    }
    if (s->type == SOCK_SEQPACKET_K && total > US_CAP) {
        ret = -EMSGSIZE;
        goto fail;
    }
    do {
        size_t chunk = total - sent;
        if (s->type == SOCK_STREAM_K && chunk > US_CHUNK)
            chunk = US_CHUNK;
        for (;;) {
            struct usock *p = s->peer;
            if (s->shut_wr || !p || s->peer_closed || p->shut_rd) {
                ret = sent ? (ssize_t)sent : -EPIPE;
                goto fail;
            }
            if (p->qbytes + chunk <= US_CAP || p->qbytes == 0)
                break;
            if (nb) {
                ret = sent ? (ssize_t)sent : -EAGAIN;
                goto fail;
            }
            if (current->killed) {
                ret = sent ? (ssize_t)sent : -EINTR;
                goto fail;
            }
            if (signal_check_interrupt_ret(sent ? (ssize_t)sent : -EINTR)) {
                ret = sent ? (ssize_t)sent : -EINTR;
                goto fail;
            }
            sleep_on(p);
        }
        struct usock *p = s->peer;
        struct umsg *m = kmalloc(sizeof *m + chunk);
        if (!m) {
            ret = sent ? (ssize_t)sent : -ENOMEM;
            goto fail;
        }
        m->next = NULL;
        m->len = chunk;
        m->off = 0;
        m->pid = current->tgid;
        m->files = NULL;
        m->nfiles = 0;
        size_t got = 0;
        while (got < chunk) {
            while (io >= iov[ii].len) { ii++; io = 0; }
            size_t take = iov[ii].len - io;
            if (take > chunk - got)
                take = chunk - got;
            memcpy(m->data + got, (const uint8_t *)iov[ii].base + io, take);
            got += take;
            io += take;
        }
        if (nfds) {
            m->files = kmalloc(sizeof(struct file *) * (size_t)nfds);
            if (!m->files) {
                kfree(m);
                ret = sent ? (ssize_t)sent : -ENOMEM;
                goto fail;
            }
            memcpy(m->files, fds, sizeof(struct file *) * (size_t)nfds);
            m->nfiles = nfds;
            nfds = 0;                       /* ownership moved to the message */
        }
        if (p->qt)
            p->qt->next = m;
        else
            p->qh = m;
        p->qt = m;
        p->qbytes += chunk;
        sent += chunk;
        wakeup(p);
    } while (sent < total);
    return (ssize_t)sent;
fail:
    for (int i = 0; i < nfds; i++)
        file_close(fds[i]);
    return ret;
}

/* Receiver side. On entry *nfds is the capacity of fds[]; on return, the count. */
ssize_t unix_recv(struct file *f, const struct uiov *iov, int iovcnt, int flags, struct file **fds, int *nfds, int *pid, int *msg_flags)
{
    struct usock *s = f->priv;
    int cap = nfds ? *nfds : 0;
    int nout = 0;
    if (nfds)
        *nfds = 0;
    if (pid)
        *pid = 0;
    if (msg_flags)
        *msg_flags = 0;
    if (s->state == US_LISTEN)
        return -EINVAL;
    bool nb = (f->flags & O_NONBLOCK) || (flags & 0x40);
    bool peek = flags & 2;
    for (;;) {
        if (s->qh)
            break;
        if (s->peer_closed || s->shut_rd)
            return 0;
        if (s->state != US_CONN)
            return -ENOTCONN;
        if (nb)
            return -EAGAIN;
        if (current->killed)
            return -EINTR;
        if (signal_check_interrupt())
            return -EINTR;
        sleep_on(s);
    }
    size_t total = 0;
    for (int i = 0; i < iovcnt; i++)
        total += iov[i].len;
    size_t got = 0;
    int ii = 0;
    size_t io = 0;
    while (s->qh && (got < total || s->type == SOCK_SEQPACKET_K)) {
        struct umsg *m = s->qh;
        if (m->nfiles && (got > 0 || nout > 0) && s->type == SOCK_STREAM_K)
            break;                           /* fds attach to the first byte of their message */
        if (m->nfiles && !peek && m->off == 0) {
            for (int i = 0; i < m->nfiles; i++) {
                if (nout < cap)
                    fds[nout++] = m->files[i];
                else {
                    file_close(m->files[i]);
                    if (msg_flags)
                        *msg_flags |= 0x8;       /* MSG_CTRUNC */
                }
            }
            kfree(m->files);
            m->files = NULL;
            m->nfiles = 0;
        }
        if (pid && !*pid)
            *pid = m->pid;
        size_t avail = m->len - m->off;
        size_t want = total - got;
        size_t take = avail < want ? avail : want;
        size_t done = 0;
        while (done < take) {
            while (io >= iov[ii].len) { ii++; io = 0; }
            size_t c = iov[ii].len - io;
            if (c > take - done)
                c = take - done;
            memcpy((uint8_t *)iov[ii].base + io, m->data + m->off + done, c);
            done += c;
            io += c;
        }
        got += take;
        if (peek)
            break;
        m->off += take;
        s->qbytes -= take;
        if (m->off == m->len || s->type == SOCK_SEQPACKET_K) {
            if (m->off < m->len && msg_flags)
                *msg_flags |= 0x20;              /* MSG_TRUNC */
            s->qbytes -= (m->len - m->off);
            s->qh = m->next;
            if (!s->qh)
                s->qt = NULL;
            umsg_free(m);
        }
        if (s->type == SOCK_SEQPACKET_K)
            break;
    }
    if (nfds)
        *nfds = nout;
    wakeup(s);
    return (ssize_t)got;
}

int unix_shutdown(struct file *f, int how)
{
    struct usock *s = f->priv;
    if (s->state != US_CONN)
        return -ENOTCONN;
    if (how == 0 || how == 2)
        s->shut_rd = true;
    if (how == 1 || how == 2) {
        s->shut_wr = true;
        if (s->peer) {
            s->peer->peer_closed = true;      /* the peer reads EOF after draining */
            wakeup(s->peer);
        }
    }
    wakeup(s);
    return 0;
}

/* Fills path with the bound / peer path; returns its length (0: unnamed). */
int unix_getname(struct file *f, bool peer, char *path, size_t n)
{
    struct usock *s = f->priv;
    if (peer) {
        if (s->state != US_CONN)
            return -ENOTCONN;
        s = s->peer;
        if (!s)
            return 0;
    }
    if (!s->bound)
        return 0;
    int l = vfs_getpath(s->bound, path, n);
    return l < 0 ? 0 : l;
}

int unix_peercred(struct file *f, int *pid)
{
    struct usock *s = f->priv;
    if (s->state != US_CONN)
        return -ENOTCONN;
    *pid = s->peer_pid;
    return 0;
}

void unix_set_passcred(struct file *f, bool on)
{
    ((struct usock *)f->priv)->passcred = on;
}

bool unix_get_passcred(struct file *f)
{
    return ((struct usock *)f->priv)->passcred;
}

int unix_type(struct file *f)
{
    return ((struct usock *)f->priv)->type;
}

static ssize_t us_read(struct file *f, void *buf, size_t n)
{
    struct uiov iov = { (uint64_t)buf, n };
    struct file *fds[16];
    int nf = 16;
    ssize_t r = unix_recv(f, &iov, 1, 0, fds, &nf, NULL, NULL);
    for (int i = 0; r >= 0 && i < nf; i++)
        file_close(fds[i]);
    return r;
}

static ssize_t us_write(struct file *f, const void *buf, size_t n)
{
    if (n == 0)
        return 0;
    struct uiov iov = { (uint64_t)buf, n };
    return unix_send(f, &iov, 1, NULL, 0, 0);
}

static uint32_t us_poll(struct file *f)
{
    struct usock *s = f->priv;
    uint32_t m = 0;
    if (s->state == US_LISTEN)
        return s->bl_n ? K_POLLIN : 0;
    if (s->qh)
        m |= K_POLLIN;
    if (s->peer_closed || s->shut_rd) {
        m |= K_POLLIN | K_POLLRDHUP;
        if (s->peer_closed && s->shut_wr)
            m |= K_POLLHUP;
        if (s->peer_closed)
            m |= K_POLLHUP;
    }
    if (s->state != US_CONN)
        return m | K_POLLOUT | K_POLLHUP;
    if (s->peer && !s->peer_closed && !s->shut_wr && s->peer->qbytes < US_CAP)
        m |= K_POLLOUT;
    if (s->peer_closed || s->shut_wr)
        m |= K_POLLOUT;            /* a write would fail at once: report it as writable-with-error */
    return m;
}

static void us_release(struct file *f)
{
    struct usock *s = f->priv;
    while (s->bl_head) {                    /* never-accepted connections */
        struct usock *b = s->bl_head;
        s->bl_head = b->bl_next;
        if (b->peer) {
            b->peer->peer = NULL;
            b->peer->peer_closed = true;
            wakeup(b->peer);
        }
        while (b->qh) {
            struct umsg *m = b->qh;
            b->qh = m->next;
            umsg_free(m);
        }
        kfree(b);
    }
    if (s->bound) {
        if (s->bound->usk == s)
            s->bound->usk = NULL;
        vfs_iput(s->bound);
    }
    if (s->peer) {
        s->peer->peer = NULL;
        s->peer->peer_closed = true;
        wakeup(s->peer);
    }
    while (s->qh) {
        struct umsg *m = s->qh;
        s->qh = m->next;
        umsg_free(m);
    }
    kfree(s);
}

static const struct fops unix_fops = { us_read, us_write, us_poll, us_release, S_IFSOCK, NULL, NULL };

/* FIONREAD: bytes queued for this socket (stream: all; datagram: the first message). */
size_t unix_nread(struct file *f)
{
    struct usock *s = f->priv;
    if (!s)
        return 0;
    if (s->type == SOCK_STREAM_K || !s->qh)
        return s->qbytes;
    return s->qh->len - s->qh->off;
}
