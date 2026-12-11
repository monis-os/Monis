/* Sockets: file descriptors for TCP streams, UDP datagrams and raw ICMP. */
#include "net.h"
#include "fs.h"
#include "mm.h"
#include "lib.h"
#include "sched.h"
#include "arch.h"

#define DGRAM_MAX 32

struct dgram {
    struct dgram *next;
    uint32_t src;
    uint16_t sport, len;
    uint8_t data[];
};

struct socket {
    struct socket *next;
    int type, proto;
    uint16_t lport;                 /* host order, 0 = not bound yet */
    uint32_t rip;
    uint16_t rport;
    bool connected, listening;
    struct tcb *tcb;
    struct dgram *qh, *qt;
    int qn;
    bool nonblock, fnb, err_rep;
    uint32_t optbits;
    uint32_t timeout_ms;
};

static struct socket *socks;
static uint16_t next_port;

static bool udp_port_used(uint16_t port)
{
    for (struct socket *s = socks; s; s = s->next)
        if (s->type == SOCK_DGRAM && s->lport == port)
            return true;
    return false;
}

static uint16_t ephemeral_port(void)
{
    if (next_port < 49152)
        next_port = (uint16_t)(49152 + net_random() % 16000);
    for (int i = 0; i < 16384; i++) {
        uint16_t p = next_port++;
        if (next_port < 49152)
            next_port = 49152;
        if (!tcp_port_used(p) && !udp_port_used(p))
            return p;
    }
    return 0;
}

int sock_create(int domain, int type, int proto, struct file **out)
{
    if (domain != AF_INET)
        return -EAFNOSUPPORT;
    if ((type == SOCK_STREAM && proto && proto != IPPROTO_TCP) ||
        (type == SOCK_DGRAM && proto && proto != IPPROTO_UDP) ||
        (type == SOCK_RAW && proto != IPPROTO_ICMP))
        return -EPROTONOSUPPORT;
    if (type != SOCK_STREAM && type != SOCK_DGRAM && type != SOCK_RAW)
        return -EINVAL;
    struct socket *s = kzalloc(sizeof *s);
    struct file *f = kzalloc(sizeof *f);
    if (!s || !f) {
        kfree(s);
        kfree(f);
        return -ENOMEM;
    }
    s->type = type;
    s->proto = proto;
    s->next = socks;
    socks = s;
    f->sock = s;
    f->refs = 1;
    f->flags = O_RDWR;
    *out = f;
    return 0;
}

/* Sleeps until the network wakes the socket; -EAGAIN if non-blocking or past the deadline. */
static int sock_wait(struct socket *s, uint64_t deadline, bool nb)
{
    if (nb || s->nonblock || s->fnb || (deadline && timer_ticks() >= deadline))
        return -EAGAIN;
    if (current->killed)
        return -EINTR;
    if (signal_check_interrupt_ret2(-EINTR, false))
        return -EINTR;
    current->wake_tick = deadline;
    sleep_on(s);
    current->wake_tick = 0;
    return 0;
}

static uint64_t deadline_of(struct socket *s)
{
    return s->timeout_ms ? timer_ticks() + s->timeout_ms : 0;
}

void sock_set_fnb(struct socket *s, bool nb) { s->fnb = nb; }
int sock_type(struct socket *s) { return s->type; }
uint32_t *sock_optbits(struct socket *s) { return &s->optbits; }

int sock_connect(struct socket *s, const struct sockaddr_in *sa)
{
    if (sa->sin_family != AF_INET)
        return -EAFNOSUPPORT;
    if (s->type != SOCK_STREAM) {
        if (!s->lport && s->type == SOCK_DGRAM && (net_ip() || !s->lport)) {
            if (!(s->lport = ephemeral_port()))
                return -EADDRINUSE;
        }
        s->rip = sa->sin_addr;
        s->rport = ntohs(sa->sin_port);
        s->connected = true;
        return 0;
    }
    if (!s->tcb) {
        if (!net_ip() && !net_is_local(sa->sin_addr))
            return -ENETUNREACH;
        if (!s->lport && !(s->lport = ephemeral_port()))
            return -EADDRINUSE;
        s->rip = sa->sin_addr;
        s->rport = ntohs(sa->sin_port);
        s->tcb = tcp_open(s->rip, s->rport, s->lport, s);
        if (!s->tcb)
            return -ENOMEM;
    }
    uint64_t deadline = deadline_of(s);
    for (;;) {
        int st = tcp_status(s->tcb);
        if (st == 0) {
            s->connected = true;
            return 0;
        }
        if (st < 0)
            return st;
        if (s->nonblock || s->fnb)
            return -EINPROGRESS;
        int r = sock_wait(s, deadline, false);
        if (r == -EAGAIN)
            return -ETIMEDOUT;
        if (r < 0)
            return r;
    }
}

int sock_listen(struct socket *s, int backlog)
{
    if (s->type != SOCK_STREAM)
        return -95;                            /* EOPNOTSUPP */
    if (s->listening)
        return 0;
    if (s->tcb)
        return -EINVAL;
    if (!s->lport && !(s->lport = ephemeral_port()))
        return -EADDRINUSE;
    s->tcb = tcp_listen(s->lport, backlog, s);
    if (!s->tcb)
        return -ENOMEM;
    s->listening = true;
    return 0;
}

int sock_accept(struct socket *s, struct file **out, struct sockaddr_in *peer, bool nb)
{
    if (s->type != SOCK_STREAM || !s->listening)
        return -EINVAL;
    for (;;) {
        struct tcb *c = tcp_accept(s->tcb);
        if (c) {
            struct file *nf;
            int e = sock_create(AF_INET, SOCK_STREAM, 0, &nf);
            if (e) {
                tcp_set_chan(c, NULL);
                tcp_close(c);
                return e;
            }
            struct socket *ns = nf->sock;
            uint32_t lip;
            tcp_addrs(c, &lip, &ns->rip, &ns->rport);
            ns->lport = s->lport;
            ns->tcb = c;
            ns->connected = true;
            tcp_set_chan(c, ns);
            if (peer) {
                memset(peer, 0, sizeof *peer);
                peer->sin_family = AF_INET;
                peer->sin_port = htons(ns->rport);
                peer->sin_addr = ns->rip;
            }
            *out = nf;
            return 0;
        }
        int w = sock_wait(s, deadline_of(s), nb);
        if (w < 0)
            return w;
    }
}

/* Linux semantics: a second connect() reports EALREADY / EISCONN / the pending error. */
int sock_connect_lx(struct socket *s, const struct sockaddr_in *sa)
{
    if (s->type == SOCK_STREAM && s->tcb) {
        int st = tcp_status(s->tcb);
        if (st == 1)
            return -EALREADY;
        if (st == 0)
            return -EISCONN;
        s->err_rep = true;
        return st;
    }
    if (s->type == SOCK_DGRAM && sa->sin_family == AF_INET && !net_ip())
        return -ENETUNREACH;
    return sock_connect(s, sa);
}

int sock_bind(struct socket *s, const struct sockaddr_in *sa)
{
    if (sa->sin_family != AF_INET)
        return -EAFNOSUPPORT;
    if (s->lport || s->tcb)
        return -EINVAL;
    uint16_t port = ntohs(sa->sin_port);
    if (!port)
        port = ephemeral_port();
    else if (tcp_port_used(port) || udp_port_used(port))
        return -EADDRINUSE;
    if (!port)
        return -EADDRINUSE;
    s->lport = port;
    return 0;
}

#define MSG_PEEK_K     0x2
#define MSG_DONTWAIT_K 0x40

ssize_t sock_send(struct socket *s, const void *buf, size_t n, int flags, const struct sockaddr_in *sa)
{
    bool nb = flags & MSG_DONTWAIT_K;
    if (s->type == SOCK_STREAM) {
        if (!s->tcb)
            return -ENOTCONN;
        size_t done = 0;
        while (done < n) {
            ssize_t r = tcp_send(s->tcb, (const uint8_t *)buf + done, n - done);
            if (r > 0) {
                done += (size_t)r;
                continue;
            }
            if (r != -EAGAIN)
                return done ? (ssize_t)done : r;
            int w = sock_wait(s, 0, nb);
            if (w < 0)
                return done ? (ssize_t)done : w;
        }
        return (ssize_t)done;
    }
    uint32_t dst;
    uint16_t dport;
    if (sa) {
        if (sa->sin_family != AF_INET)
            return -EAFNOSUPPORT;
        dst = sa->sin_addr;
        dport = ntohs(sa->sin_port);
    } else if (s->connected) {
        dst = s->rip;
        dport = s->rport;
    } else {
        return -EDESTADDRREQ;
    }
    if (!net_ip())
        return -ENETUNREACH;
    if (s->type == SOCK_RAW) {
        int r = ip_send(dst, IPPROTO_ICMP, buf, n);
        return r < 0 ? r : (ssize_t)n;
    }
    if (!s->lport && !(s->lport = ephemeral_port()))
        return -EADDRINUSE;
    return udp_send(s->lport, dst, dport, buf, n);
}

ssize_t sock_sendto(struct socket *s, const void *buf, size_t n, const struct sockaddr_in *sa)
{
    return sock_send(s, buf, n, 0, sa);
}

ssize_t sock_recv(struct socket *s, void *buf, size_t n, int flags, struct sockaddr_in *sa)
{
    uint64_t deadline = deadline_of(s);
    bool nb = flags & MSG_DONTWAIT_K;
    if (s->type == SOCK_STREAM) {
        if (!s->tcb)
            return -ENOTCONN;
        for (;;) {
            ssize_t r = (flags & MSG_PEEK_K) ? tcp_peek(s->tcb, buf, n) : tcp_recv(s->tcb, buf, n);
            if (r != -EAGAIN) {
                if (sa && r >= 0) {
                    memset(sa, 0, sizeof *sa);
                    sa->sin_family = AF_INET;
                    sa->sin_port = htons(s->rport);
                    sa->sin_addr = s->rip;
                }
                return r;
            }
            int w = sock_wait(s, deadline, nb);
            if (w < 0)
                return w;
        }
    }
    while (!s->qh) {
        int w = sock_wait(s, deadline, nb);
        if (w < 0)
            return w;
    }
    struct dgram *d = s->qh;
    size_t c = MIN(n, (size_t)d->len);
    memcpy(buf, d->data, c);
    if (sa) {
        memset(sa, 0, sizeof *sa);
        sa->sin_family = AF_INET;
        sa->sin_port = htons(d->sport);
        sa->sin_addr = d->src;
    }
    if (!(flags & MSG_PEEK_K)) {
        s->qh = d->next;
        if (!s->qh)
            s->qt = NULL;
        s->qn--;
        kfree(d);
    }
    return (ssize_t)c;
}

ssize_t sock_recvfrom(struct socket *s, void *buf, size_t n, struct sockaddr_in *sa)
{
    return sock_recv(s, buf, n, 0, sa);
}

/* Readiness for poll/epoll (WP-208): IN when data is buffered or the peer closed,
 * OUT when connected with send-buffer space (or a datagram socket), ERR/HUP on failure. */
uint32_t sock_poll(struct socket *s)
{
    if (s->type == SOCK_STREAM) {
        if (!s->tcb)
            return K_POLLOUT | K_POLLHUP;
        uint32_t m = tcp_poll(s->tcb);
        if (s->err_rep)
            m &= ~(uint32_t)K_POLLERR;
        return m;
    }
    return K_POLLOUT | (s->qh ? K_POLLIN : 0);
}

int sock_error(struct socket *s)
{
    if (s->tcb && !s->err_rep) {
        int e = tcp_error(s->tcb);
        if (e < 0) {
            s->err_rep = true;
            return -e;
        }
    }
    return 0;
}

int sock_getname(struct socket *s, bool peer, struct sockaddr_in *sa)
{
    memset(sa, 0, sizeof *sa);
    sa->sin_family = AF_INET;
    if (peer) {
        if (s->type == SOCK_STREAM ? !(s->tcb && tcp_status(s->tcb) == 0) : !s->connected)
            return -ENOTCONN;
        sa->sin_port = htons(s->rport);
        sa->sin_addr = s->rip;
        return 0;
    }
    sa->sin_port = htons(s->lport);
    if (s->tcb && !s->listening) {
        uint32_t rip;
        uint16_t rp;
        tcp_addrs(s->tcb, &sa->sin_addr, &rip, &rp);
    } else {
        sa->sin_addr = (!s->listening && s->connected) ? net_ip() : 0;
    }
    return 0;
}

int sock_shutdown(struct socket *s, int how)
{
    if (s->type != SOCK_STREAM)
        return s->connected ? 0 : -ENOTCONN;
    if (!s->tcb)
        return -ENOTCONN;
    if (how == 0)
        return 0;
    return tcp_shutdown_wr(s->tcb);
}

uint32_t sock_nread(struct socket *s)
{
    if (s->type == SOCK_STREAM)
        return s->tcb ? tcp_nread(s->tcb) : 0;
    return s->qh ? s->qh->len : 0;
}

int sock_setopt(struct socket *s, int opt, uint64_t val)
{
    switch (opt) {
    case SO_RCVTIMEO_MS:
        s->timeout_ms = (uint32_t)MIN(val, 3600000u);
        return 0;
    case SO_NONBLOCK:
        s->nonblock = val != 0;
        return 0;
    }
    return -EINVAL;
}

void sock_close(struct socket *s)
{
    for (struct socket **pp = &socks; *pp; pp = &(*pp)->next)
        if (*pp == s) {
            *pp = s->next;
            break;
        }
    if (s->tcb)
        tcp_close(s->tcb);
    while (s->qh) {
        struct dgram *d = s->qh;
        s->qh = d->next;
        kfree(d);
    }
    kfree(s);
}

static void enqueue(struct socket *s, uint32_t src, uint16_t sport, const uint8_t *data, size_t len)
{
    if (s->qn >= DGRAM_MAX)
        return;
    struct dgram *d = kmalloc(sizeof *d + len);
    if (!d)
        return;
    d->next = NULL;
    d->src = src;
    d->sport = sport;
    d->len = (uint16_t)len;
    memcpy(d->data, data, len);
    if (s->qt)
        s->qt->next = d;
    else
        s->qh = d;
    s->qt = d;
    s->qn++;
    wakeup(s);
}

void sock_udp_input(uint32_t src, uint16_t sport, uint16_t dport, const uint8_t *data, size_t len)
{
    for (struct socket *s = socks; s; s = s->next)
        if (s->type == SOCK_DGRAM && s->lport == dport &&
            (!s->connected || (s->rip == src && s->rport == sport))) {
            enqueue(s, src, sport, data, len);
            return;
        }
}

void sock_icmp_input(uint32_t src, const uint8_t *data, size_t len)
{
    for (struct socket *s = socks; s; s = s->next)
        if (s->type == SOCK_RAW)
            enqueue(s, src, 0, data, len);
}
