/* TCP: active opens, in-order delivery, retransmission with exponential
 * backoff, slow start, fast retransmit and orderly close. Segments that
 * arrive out of order are dropped; the peer sends them again. */
#include "net.h"
#include "mm.h"
#include "lib.h"
#include "sched.h"
#include "arch.h"
#include "multiboot2.h"

#define F_FIN 0x01
#define F_SYN 0x02
#define F_RST 0x04
#define F_PSH 0x08
#define F_ACK 0x10

#define BUF       65536u            /* send buffer */
#define BUF_MASK  (BUF - 1)
#define RBUF      262144u           /* receive buffer (WP-296: window scaling, out-of-order data) */
#define RBUF_MASK (RBUF - 1)
#define RCV_SHIFT 2                 /* window scale we offer: up to 65535 << 2 = 256 KiB */
#define NOOO      4                 /* tracked out-of-order ranges */
#define RTO_INIT 1000
#define RTO_MAX  16000

enum { CLOSED, SYN_SENT, ESTABLISHED, FIN_WAIT_1, FIN_WAIT_2, CLOSE_WAIT, CLOSING, LAST_ACK, TIME_WAIT, LISTEN, SYN_RCVD };

struct tcp_hdr {
    uint16_t sport, dport;
    uint32_t seq, ack;
    uint8_t off, flags;
    uint16_t win, csum, urg;
} __attribute__((packed));

struct tcb {
    struct tcb *next;
    int state;
    uint32_t lip, rip;
    uint16_t lport, rport;
    uint32_t iss, snd_una, snd_nxt, snd_wnd;
    uint32_t rcv_nxt, adv_wnd;
    uint32_t mss, cwnd, ssthresh;
    uint8_t rcv_shift, snd_shift;   /* window scale: ours (applied once the peer offered one too) / the peer's */
    bool sack_ok, fin_ooo, rtt_on;
    uint32_t fin_ooo_seq, rtt_seq, srtt, rttvar, rto_est, ack_pend;
    uint64_t rtt_t;
    int nooo;
    struct { uint32_t s, e; } ooo[NOOO];   /* received beyond rcv_nxt: [s, e), newest first */
    uint8_t *sbuf;                  /* bytes from snd_una on: sent-but-unacked, then unsent */
    uint32_t shead, slen;
    uint8_t *rbuf;                  /* received, not yet read */
    uint32_t rhead, rlen;
    bool fin_queued, fin_sent, fin_rcvd;
    uint32_t fin_seq;
    int err;
    uint64_t rtx_at, deadline;
    uint32_t rto;
    int retries, dupacks;
    uint32_t st_seg, st_ooo, st_old, st_zero;   /* WP-296 receive statistics */
    void *chan;                    /* the socket to wake; NULL once its owner closed it */
    struct tcb *parent;            /* passive open: the listener this connection waits on until accept() */
    int backlog;                   /* LISTEN: connections allowed to wait */
    bool ws_ok;                    /* SYN_RCVD: the peer offered window scaling */
};

static struct tcb *tcbs;

static bool seq_lt(uint32_t a, uint32_t b) { return (int32_t)(a - b) < 0; }
static bool seq_le(uint32_t a, uint32_t b) { return (int32_t)(a - b) <= 0; }

static void wake(struct tcb *t)
{
    if (t->chan)
        wakeup(t->chan);
}

static uint32_t rcv_window(const struct tcb *t)
{
    uint32_t w = MIN(RBUF - t->rlen, 65535u << t->rcv_shift);
    return w & ~((1u << t->rcv_shift) - 1);
}

/* Sends one segment; off/len select bytes of the send buffer (off from shead). */
static void segment(struct tcb *t, uint32_t seq, uint8_t flags, uint32_t off, uint32_t len)
{
    uint8_t b[TCP_HDR + 40 + TCP_MSS];
    struct tcp_hdr *h = (struct tcp_hdr *)b;
    size_t hl = TCP_HDR;
    if (flags & F_SYN) {                       /* MSS option */
        b[20] = 2;
        b[21] = 4;
        b[22] = TCP_MSS >> 8;
        b[23] = TCP_MSS & 0xFF;
        b[24] = 4;                             /* SACK permitted */
        b[25] = 2;
        b[26] = 1;                             /* NOP, window scale */
        b[27] = 3;
        b[28] = 3;
        b[29] = RCV_SHIFT;
        b[30] = b[31] = 1;
        hl += 12;
    } else if (!len && t->sack_ok && t->nooo && (flags & F_ACK) && !(flags & F_RST)) {
        int n = MIN(t->nooo, 3);               /* SACK blocks tell the sender what already arrived */
        b[20] = b[21] = 1;
        b[22] = 5;
        b[23] = (uint8_t)(2 + 8 * n);
        for (int i = 0; i < n; i++) {
            uint32_t s = htonl(t->ooo[i].s), e = htonl(t->ooo[i].e);
            memcpy(b + 24 + 8 * i, &s, 4);
            memcpy(b + 28 + 8 * i, &e, 4);
        }
        hl += 4 + 8 * (size_t)n;
    }
    h->sport = htons(t->lport);
    h->dport = htons(t->rport);
    h->seq = htonl(seq);
    h->ack = (flags & F_ACK) ? htonl(t->rcv_nxt) : 0;
    h->off = (uint8_t)((hl / 4) << 4);
    h->flags = flags;
    t->adv_wnd = rcv_window(t);
    if (flags & F_ACK)
        t->ack_pend = 0;
    h->win = htons((uint16_t)(t->adv_wnd >> t->rcv_shift));
    h->csum = 0;
    h->urg = 0;
    if (len) {
        uint32_t start = (t->shead + off) & BUF_MASK;
        uint32_t first = MIN(len, BUF - start);
        memcpy(b + hl, t->sbuf + start, first);
        memcpy(b + hl + first, t->sbuf, len - first);
    }
    h->csum = net_checksum(b, hl + len, net_pseudo(t->lip, t->rip, 6, hl + len));
    if (net_is_local(t->rip))
        net_loop_tcp(t->lip, t->rip, b, hl + len);
    else
        ip_send(t->rip, 6, b, hl + len);
}

static void send_ack(struct tcb *t)
{
    segment(t, t->snd_nxt, F_ACK, 0, 0);
}

static void send_rst(uint32_t src, uint32_t dst, const struct tcp_hdr *h, uint32_t dlen)
{
    struct tcb tmp;
    memset(&tmp, 0, sizeof tmp);
    tmp.lip = dst;
    tmp.rip = src;
    tmp.lport = ntohs(h->dport);
    tmp.rport = ntohs(h->sport);
    if (h->flags & F_ACK) {
        segment(&tmp, ntohl(h->ack), F_RST, 0, 0);
    } else {
        tmp.rcv_nxt = ntohl(h->seq) + dlen + !!(h->flags & F_SYN) + !!(h->flags & F_FIN);
        segment(&tmp, 0, F_RST | F_ACK, 0, 0);
    }
}

static void arm(struct tcb *t)
{
    if (!t->rtx_at)
        t->rtx_at = timer_ticks() + t->rto;
}

/* Sends whatever the windows allow, then the FIN once everything is out. */
static void output(struct tcb *t)
{
    if (t->state != ESTABLISHED && t->state != CLOSE_WAIT && t->state != FIN_WAIT_1 &&
        t->state != CLOSING && t->state != LAST_ACK)
        return;
    while (!t->fin_sent) {
        uint32_t flight = t->snd_nxt - t->snd_una;
        uint32_t unsent = t->slen - flight;
        if (!unsent) {
            if (t->fin_queued) {
                t->fin_seq = t->snd_nxt;
                t->fin_sent = true;
                segment(t, t->snd_nxt, F_FIN | F_ACK, 0, 0);
                t->snd_nxt++;
                arm(t);
            }
            return;
        }
        uint32_t wnd = MIN(t->snd_wnd, t->cwnd);
        if (!wnd && !flight)
            wnd = 1;                           /* probe a closed window */
        if (flight >= wnd)
            return;
        uint32_t n = MIN(MIN(unsent, t->mss), wnd - flight);
        segment(t, t->snd_nxt, F_ACK | F_PSH, flight, n);
        t->snd_nxt += n;
        if (!t->rtt_on) {
            t->rtt_on = true;
            t->rtt_seq = t->snd_nxt;
            t->rtt_t = timer_ticks();
        }
        arm(t);
    }
}

/* SYN-ACK options: MSS, window scale (-1 = not offered), SACK permitted. */
static void parse_opts(const uint8_t *o, size_t n, uint32_t *mss, int *ws, bool *sack)
{
    *mss = 536;
    *ws = -1;
    *sack = false;
    for (size_t i = 0; i < n;) {
        if (o[i] == 0)
            break;
        if (o[i] == 1) {
            i++;
            continue;
        }
        if (i + 1 >= n || o[i + 1] < 2)
            break;
        if (o[i] == 2 && o[i + 1] == 4 && i + 3 < n) {
            uint32_t m = (uint32_t)o[i + 2] << 8 | o[i + 3];
            *mss = MAX(64u, MIN(m, (uint32_t)TCP_MSS));
        } else if (o[i] == 3 && o[i + 1] == 3 && i + 2 < n) {
            *ws = MIN(o[i + 2], 14);
        } else if (o[i] == 4) {
            *sack = true;
        }
        i += o[i + 1];
    }
}

bool tcp_port_used(uint16_t port)
{
    for (struct tcb *t = tcbs; t; t = t->next)
        if (t->lport == port)
            return true;
    return false;
}

struct tcb *tcp_open(uint32_t dst, uint16_t dport, uint16_t lport, void *chan)
{
    struct tcb *t = kzalloc(sizeof *t);
    if (!t)
        return NULL;
    t->sbuf = kmalloc(BUF);
    t->rbuf = kmalloc(RBUF);
    if (!t->sbuf || !t->rbuf) {
        kfree(t->sbuf);
        kfree(t->rbuf);
        kfree(t);
        return NULL;
    }
    t->lip = (dst & 0xFF) == 127 ? dst : net_ip();     /* a loopback connection comes from the same address */
    t->rip = dst;
    t->lport = lport;
    t->rport = dport;
    t->chan = chan;
    t->iss = net_random();
    t->snd_una = t->iss;
    t->snd_nxt = t->iss + 1;
    t->mss = 536;
    t->cwnd = 10 * 536;
    t->ssthresh = 65535;
    t->rto = t->rto_est = RTO_INIT;
    t->state = SYN_SENT;
    t->next = tcbs;
    tcbs = t;
    segment(t, t->iss, F_SYN, 0, 0);
    t->rtx_at = timer_ticks() + t->rto;
    return t;
}

struct tcb *tcp_listen(uint16_t lport, int backlog, void *chan)
{
    struct tcb *t = kzalloc(sizeof *t);
    if (!t)
        return NULL;
    t->state = LISTEN;
    t->lport = lport;
    t->chan = chan;
    t->backlog = backlog < 1 ? 1 : backlog > 16 ? 16 : backlog;
    t->next = tcbs;
    tcbs = t;
    return t;
}

struct tcb *tcp_accept(struct tcb *l)
{
    for (struct tcb *t = tcbs; t; t = t->next)
        if (t->parent == l && t->state != SYN_RCVD) {
            t->parent = NULL;
            return t;
        }
    return NULL;
}

void tcp_set_chan(struct tcb *t, void *chan) { t->chan = chan; }

void tcp_addrs(const struct tcb *t, uint32_t *lip, uint32_t *rip, uint16_t *rport)
{
    *lip = t->lip;
    *rip = t->rip;
    *rport = t->rport;
}

/* Answers a SYN (again, if it was retransmitted); the window in a SYN segment is never scaled. */
static void synack(struct tcb *c)
{
    c->rcv_shift = 0;
    segment(c, c->iss, F_SYN | F_ACK, 0, 0);
    c->rcv_shift = c->ws_ok ? RCV_SHIFT : 0;
    c->rtx_at = timer_ticks() + c->rto;
}

/* A SYN reached a listening port: start a connection that waits in the listener's queue. */
static void accept_syn(struct tcb *l, uint32_t src, uint32_t dst, const uint8_t *p, size_t hl)
{
    const struct tcp_hdr *h = (const struct tcp_hdr *)p;
    int waiting = 0;
    for (struct tcb *x = tcbs; x; x = x->next)
        if (x->parent == l)
            waiting++;
    if (waiting >= l->backlog)
        return;                                /* queue full: the peer sends the SYN again */
    struct tcb *c = kzalloc(sizeof *c);
    if (!c)
        return;
    c->sbuf = kmalloc(BUF);
    c->rbuf = kmalloc(RBUF);
    if (!c->sbuf || !c->rbuf) {
        kfree(c->sbuf);
        kfree(c->rbuf);
        kfree(c);
        return;
    }
    int ws;
    parse_opts(p + TCP_HDR, hl - TCP_HDR, &c->mss, &ws, &c->sack_ok);
    c->ws_ok = ws >= 0;
    c->snd_shift = ws >= 0 ? (uint8_t)ws : 0;
    c->lip = dst;
    c->rip = src;
    c->lport = l->lport;
    c->rport = ntohs(h->sport);
    c->chan = l->chan;
    c->parent = l;
    c->iss = net_random();
    c->snd_una = c->iss;
    c->snd_nxt = c->iss + 1;
    c->rcv_nxt = ntohl(h->seq) + 1;
    c->snd_wnd = ntohs(h->win);
    c->cwnd = 10 * c->mss;
    c->ssthresh = 65535;
    c->rto = c->rto_est = RTO_INIT;
    c->state = SYN_RCVD;
    c->next = tcbs;
    tcbs = c;
    synack(c);
}

int tcp_status(struct tcb *t)
{
    if (t->state == SYN_SENT)
        return 1;
    if (t->err)
        return t->err;
    if (t->state == CLOSED)
        return -ECONNRESET;
    return 0;
}

ssize_t tcp_recv(struct tcb *t, void *buf, size_t n)
{
    if (t->rlen) {
        uint32_t c = (uint32_t)MIN(n, (size_t)t->rlen);
        uint32_t first = MIN(c, RBUF - t->rhead);
        memcpy(buf, t->rbuf + t->rhead, first);
        memcpy((uint8_t *)buf + first, t->rbuf, c - first);
        t->rhead = (t->rhead + c) & RBUF_MASK;
        t->rlen -= c;
        /* tell the peer once the window has opened up noticeably */
        if ((t->state == ESTABLISHED || t->state == FIN_WAIT_1 || t->state == FIN_WAIT_2) &&
            rcv_window(t) >= t->adv_wnd + 2 * t->mss)
            send_ack(t);
        return c;
    }
    if (t->fin_rcvd)
        return 0;
    if (t->err)
        return t->err;
    if (t->state == CLOSED)
        return 0;
    return -EAGAIN;
}

ssize_t tcp_send(struct tcb *t, const void *buf, size_t n)
{
    if (t->err)
        return t->err;
    if (t->state == SYN_SENT)
        return -EAGAIN;
    if ((t->state != ESTABLISHED && t->state != CLOSE_WAIT) || t->fin_queued)
        return -EPIPE;
    uint32_t space = BUF - t->slen;
    if (!space)
        return -EAGAIN;
    uint32_t c = (uint32_t)MIN(n, (size_t)space);
    uint32_t pos = (t->shead + t->slen) & BUF_MASK;
    uint32_t first = MIN(c, BUF - pos);
    memcpy(t->sbuf + pos, buf, first);
    memcpy(t->sbuf, (const uint8_t *)buf + first, c - first);
    t->slen += c;
    output(t);
    return c;
}

void tcp_close(struct tcb *t)
{
    if (t->st_seg > 100)
        kprintf("tcp: :%u seg=%u ooo=%u old=%u nospace=%u\n", t->lport, t->st_seg, t->st_ooo,
                t->st_old, t->st_zero);
    t->chan = NULL;
    switch (t->state) {
    case LISTEN:
        for (struct tcb *c = tcbs; c; c = c->next)
            if (c->parent == t) {              /* connections nobody accepted */
                c->parent = NULL;
                c->chan = NULL;
                c->state = CLOSED;
                c->rtx_at = 0;
            }
        t->state = CLOSED;
        break;
    case SYN_RCVD:
        t->state = CLOSED;
        t->rtx_at = 0;
        break;
    case SYN_SENT:
        t->state = CLOSED;
        t->rtx_at = 0;
        break;
    case ESTABLISHED:
        t->state = FIN_WAIT_1;
        t->fin_queued = true;
        output(t);
        break;
    case CLOSE_WAIT:
        t->state = LAST_ACK;
        t->fin_queued = true;
        output(t);
        break;
    }
}

/* ---- readiness / shutdown helpers for the Linux socket layer (WP-208) ---- */
#define TP_IN    0x001
#define TP_OUT   0x004
#define TP_ERR   0x008
#define TP_HUP   0x010
#define TP_RDHUP 0x2000

uint32_t tcp_poll(struct tcb *t)
{
    uint32_t m = 0;
    if (t->state == LISTEN) {
        for (struct tcb *c = tcbs; c; c = c->next)
            if (c->parent == t && c->state != SYN_RCVD)
                return TP_IN;
        return 0;
    }
    if (t->state == SYN_SENT || t->state == SYN_RCVD)
        return 0;
    if (t->err)
        m |= TP_ERR | TP_HUP | TP_IN | TP_OUT;
    if (t->rlen)
        m |= TP_IN;
    if (t->fin_rcvd)
        m |= TP_IN | TP_RDHUP;
    if (t->state == CLOSED)
        m |= TP_HUP | TP_IN;
    if ((t->state == ESTABLISHED || t->state == CLOSE_WAIT) && !t->fin_queued && BUF - t->slen >= 2048)
        m |= TP_OUT;
    if (t->fin_rcvd && (t->state == LAST_ACK || t->state == CLOSING || t->state == TIME_WAIT))
        m |= TP_HUP;
    return m;
}

int tcp_error(struct tcb *t) { return t->err; }
uint32_t tcp_nread(struct tcb *t) { return t->rlen; }

ssize_t tcp_peek(struct tcb *t, void *buf, size_t n)
{
    if (t->rlen) {
        uint32_t c = (uint32_t)MIN(n, (size_t)t->rlen);
        uint32_t first = MIN(c, RBUF - t->rhead);
        memcpy(buf, t->rbuf + t->rhead, first);
        memcpy((uint8_t *)buf + first, t->rbuf, c - first);
        return c;
    }
    return tcp_recv(t, buf, n);
}

/* shutdown(SHUT_WR): send the FIN but keep the socket (and its receive side) open. */
int tcp_shutdown_wr(struct tcb *t)
{
    switch (t->state) {
    case ESTABLISHED:
        t->state = FIN_WAIT_1;
        t->fin_queued = true;
        output(t);
        break;
    case CLOSE_WAIT:
        t->state = LAST_ACK;
        t->fin_queued = true;
        output(t);
        break;
    case SYN_SENT:
        return -ENOTCONN;
    }
    return 0;
}

static void timeout(struct tcb *t, uint64_t now)
{
    t->rtx_at = 0;
    if (++t->retries > (t->state == SYN_SENT || t->state == SYN_RCVD ? 5 : 10)) {
        t->err = -ETIMEDOUT;
        t->state = CLOSED;
        wake(t);
        return;
    }
    t->rto = MIN(t->rto * 2, (uint32_t)RTO_MAX);
    t->rtt_on = false;                         /* Karn: no sample from retransmitted data */
    if (t->state == SYN_RCVD) {
        synack(t);
        return;
    }
    if (t->state == SYN_SENT) {
        segment(t, t->iss, F_SYN, 0, 0);
        t->rtx_at = now + t->rto;
        return;
    }
    t->ssthresh = MAX((t->snd_nxt - t->snd_una) / 2, 2 * t->mss);
    t->cwnd = t->mss;
    t->snd_nxt = t->snd_una;                   /* go back and send it all again */
    t->fin_sent = false;
    output(t);
}

void tcp_timer(uint64_t now)
{
    for (struct tcb **pp = &tcbs; *pp;) {
        struct tcb *t = *pp;
        if ((t->state == TIME_WAIT || (t->state == FIN_WAIT_2 && !t->chan)) && now >= t->deadline)
            t->state = CLOSED;
        if (t->ack_pend && t->state != CLOSED)       /* delayed ACK (at most one timer period) */
            send_ack(t);
        if (t->rtx_at && now >= t->rtx_at && t->state != CLOSED)
            timeout(t, now);
        if (t->state == CLOSED && (!t->chan || t->parent)) {
            *pp = t->next;
            kfree(t->sbuf);
            kfree(t->rbuf);
            kfree(t);
            continue;
        }
        pp = &t->next;
    }
}

/* Out-of-order ranges (sequence space, [s, e)): kept newest first so SACK reports them in that order. */
static void ooo_drop(struct tcb *t, int i)
{
    for (; i + 1 < t->nooo; i++)
        t->ooo[i] = t->ooo[i + 1];
    t->nooo--;
}

static void ooo_add(struct tcb *t, uint32_t s, uint32_t e)
{
    for (int i = 0; i < t->nooo;) {            /* absorb every range this one touches */
        if (seq_le(s, t->ooo[i].e) && seq_le(t->ooo[i].s, e)) {
            if (seq_lt(t->ooo[i].s, s))
                s = t->ooo[i].s;
            if (seq_lt(e, t->ooo[i].e))
                e = t->ooo[i].e;
            ooo_drop(t, i);
            i = 0;
        } else {
            i++;
        }
    }
    if (t->nooo == NOOO)
        t->nooo--;                             /* forget the oldest; the peer resends it */
    for (int i = t->nooo; i > 0; i--)
        t->ooo[i] = t->ooo[i - 1];
    t->ooo[0].s = s;
    t->ooo[0].e = e;
    t->nooo++;
}

/* After rcv_nxt advanced: pull in the ranges it has reached (their bytes are already in the ring). */
static void ooo_merge(struct tcb *t)
{
    for (int i = 0; i < t->nooo;) {
        if (seq_le(t->ooo[i].s, t->rcv_nxt)) {
            if (seq_lt(t->rcv_nxt, t->ooo[i].e)) {
                uint32_t n = t->ooo[i].e - t->rcv_nxt;
                t->rlen += n;
                t->rcv_nxt += n;
            }
            ooo_drop(t, i);
            i = 0;
        } else {
            i++;
        }
    }
}

/* WP-296 test knob: "netloss=N" on the kernel command line drops every Nth received
 * TCP data segment, to exercise loss recovery under QEMU (where the link never loses). */
static int loss_n = -1;
static uint32_t loss_cnt;

void tcp_input(uint32_t src, uint32_t dst, const uint8_t *p, size_t len)
{
    if (len < TCP_HDR || net_checksum(p, len, net_pseudo(src, dst, 6, len)) != 0)
        return;
    if (loss_n < 0) {
        char v[16];
        int n = 0;
        if (cmdline_get("netloss", v, sizeof v))
            for (const char *c = v; *c >= '0' && *c <= '9'; c++)
                n = n * 10 + (*c - '0');
        loss_n = n;
    }
    if (loss_n && len > TCP_HDR + 20 && ++loss_cnt % (uint32_t)loss_n == 0)
        return;
    const struct tcp_hdr *h = (const struct tcp_hdr *)p;
    size_t hl = (size_t)(h->off >> 4) * 4;
    if (hl < TCP_HDR || hl > len)
        return;
    uint16_t sport = ntohs(h->sport), dport = ntohs(h->dport);
    uint32_t seq = ntohl(h->seq), ack = ntohl(h->ack);
    uint8_t fl = h->flags;
    const uint8_t *data = p + hl;
    uint32_t dlen = (uint32_t)(len - hl);

    struct tcb *t = tcbs;
    while (t && !(t->lport == dport && t->rport == sport && t->rip == src && t->state != CLOSED))
        t = t->next;
    if (!t) {
        if ((fl & F_SYN) && !(fl & (F_ACK | F_RST))) {
            struct tcb *l = tcbs;
            while (l && !(l->state == LISTEN && l->lport == dport))
                l = l->next;
            if (l) {
                accept_syn(l, src, dst, p, hl);
                return;
            }
        }
        if (!(fl & F_RST))
            send_rst(src, dst, h, dlen);
        return;
    }

    if (t->state == SYN_RCVD) {
        if (fl & F_RST) {
            t->state = CLOSED;
            t->rtx_at = 0;
            return;
        }
        if (fl & F_SYN) {                      /* the SYN again: our SYN-ACK was lost */
            synack(t);
            return;
        }
        if (!(fl & F_ACK) || ack != t->iss + 1) {
            if (!(fl & F_RST))
                send_rst(src, dst, h, dlen);
            return;
        }
        t->snd_una = ack;
        t->snd_wnd = (uint32_t)ntohs(h->win) << t->snd_shift;
        t->state = ESTABLISHED;
        t->rtx_at = 0;
        t->retries = 0;
        t->rto = RTO_INIT;
        wake(t);                               /* the listener's accept() */
        /* the same segment may already carry data: handled below */
    } else if (t->state == SYN_SENT) {
        if ((fl & F_ACK) && ack != t->iss + 1) {
            if (!(fl & F_RST))
                send_rst(src, dst, h, dlen);
            return;
        }
        if (fl & F_RST) {
            if (fl & F_ACK) {
                t->err = -ECONNREFUSED;
                t->state = CLOSED;
                t->rtx_at = 0;
                wake(t);
            }
            return;
        }
        if (!(fl & F_SYN) || !(fl & F_ACK))
            return;
        t->rcv_nxt = seq + 1;
        t->snd_una = ack;
        t->snd_wnd = ntohs(h->win);
        int ws;
        parse_opts(p + TCP_HDR, hl - TCP_HDR, &t->mss, &ws, &t->sack_ok);
        if (ws >= 0) {                         /* both sides scale, or nobody does */
            t->snd_shift = (uint8_t)ws;
            t->rcv_shift = RCV_SHIFT;
        }
        t->rto_est = RTO_INIT;
        t->cwnd = 10 * t->mss;
        t->state = ESTABLISHED;
        t->rtx_at = 0;
        t->retries = 0;
        t->rto = RTO_INIT;
        send_ack(t);
        wake(t);
        output(t);
        return;
    }

    if (fl & F_RST) {
        if (seq_le(t->rcv_nxt, seq) && seq_lt(seq, t->rcv_nxt + MAX(t->adv_wnd, 1u))) {
            if (t->state != TIME_WAIT && t->state != LAST_ACK)
                t->err = -ECONNRESET;
            t->state = CLOSED;
            t->rtx_at = 0;
            wake(t);
        }
        return;
    }
    if (fl & F_SYN) {                          /* our ACK of their SYN got lost */
        send_ack(t);
        return;
    }
    if (!(fl & F_ACK))
        return;

    uint32_t win = (uint32_t)ntohs(h->win) << t->snd_shift;
    if (seq_lt(t->snd_una, ack) && seq_le(ack, t->snd_nxt)) {
        if (t->rtt_on && seq_le(t->rtt_seq, ack)) {        /* RTT sample (RFC 6298) */
            uint32_t s = MAX(1u, (uint32_t)(timer_ticks() - t->rtt_t));
            if (!t->srtt) {
                t->srtt = s;
                t->rttvar = s / 2;
            } else {
                uint32_t d = s > t->srtt ? s - t->srtt : t->srtt - s;
                t->rttvar = (3 * t->rttvar + d) / 4;
                t->srtt = (7 * t->srtt + s) / 8;
            }
            t->rto_est = MIN(MAX(t->srtt + MAX(4 * t->rttvar, 20u), 200u), (uint32_t)RTO_MAX);
            t->rtt_on = false;
        }
        uint32_t acked = ack - t->snd_una;
        uint32_t data_acked = MIN(acked, t->slen);
        t->shead = (t->shead + data_acked) & BUF_MASK;
        t->slen -= data_acked;
        t->snd_una = ack;
        t->retries = 0;
        t->dupacks = 0;
        t->rto = t->rto_est;
        t->rtx_at = t->snd_una == t->snd_nxt ? 0 : timer_ticks() + t->rto;
        t->cwnd += t->cwnd < t->ssthresh ? t->mss : MAX(1u, t->mss * t->mss / t->cwnd);
        t->cwnd = MIN(t->cwnd, BUF);
        if (t->fin_sent && seq_lt(t->fin_seq, ack)) {          /* our FIN arrived */
            if (t->state == FIN_WAIT_1) {
                t->state = FIN_WAIT_2;
                t->deadline = timer_ticks() + 30000;
            } else if (t->state == CLOSING) {
                t->state = TIME_WAIT;
                t->deadline = timer_ticks() + 2000;
            } else if (t->state == LAST_ACK) {
                t->state = CLOSED;
            }
        }
        wake(t);
    } else if (ack == t->snd_una && !dlen && !(fl & F_FIN) && t->snd_nxt != t->snd_una && win == t->snd_wnd) {
        if (++t->dupacks == 3) {               /* fast retransmit */
            t->ssthresh = MAX((t->snd_nxt - t->snd_una) / 2, 2 * t->mss);
            t->cwnd = t->ssthresh;
            uint32_t n = MIN(t->mss, t->slen);
            if (n)
                segment(t, t->snd_una, F_ACK | F_PSH, 0, n);
        }
    } else if (seq_lt(t->snd_nxt, ack)) {
        send_ack(t);
        return;
    }
    t->snd_wnd = win;

    bool ack_now = false;
    if (dlen || (fl & F_FIN)) {
        ack_now = true;
        if (t->state == ESTABLISHED || t->state == FIN_WAIT_1 || t->state == FIN_WAIT_2) {
            t->st_seg++;
            if (seq_lt(t->rcv_nxt, seq))
                t->st_ooo++;
            else if (seq_lt(seq, t->rcv_nxt))
                t->st_old++;
            if (RBUF - t->rlen < dlen)
                t->st_zero++;
            if (seq_lt(seq, t->rcv_nxt)) {     /* skip what we already have */
                uint32_t skip = t->rcv_nxt - seq;
                if (skip > dlen) {
                    dlen = 0;
                    fl &= (uint8_t)~F_FIN;
                } else {
                    data += skip;
                    dlen -= skip;
                    seq = t->rcv_nxt;
                }
            }
            uint32_t off = seq - t->rcv_nxt;
            if (seq_lt(seq, t->rcv_nxt)) {
                /* a pure duplicate: just ACK it again */
            } else if (off < RBUF - t->rlen || (off == 0 && !dlen)) {
                /* in order (off == 0) or beyond a hole: either way the bytes go to their final
                 * place in the receive ring; out-of-order ranges are remembered and merged once
                 * the hole is filled (WP-296: the old code dropped them, so one lost packet
                 * cost a full retransmission round or a timeout). */
                uint32_t room = RBUF - t->rlen - off;
                uint32_t n = MIN(dlen, room);
                uint32_t pos = (t->rhead + t->rlen + off) & RBUF_MASK;
                uint32_t first = MIN(n, RBUF - pos);
                memcpy(t->rbuf + pos, data, first);
                memcpy(t->rbuf, data + first, n - first);
                if ((fl & F_FIN) && n == dlen) {
                    t->fin_ooo = true;
                    t->fin_ooo_seq = seq + dlen;
                }
                if (off == 0) {
                    t->rlen += n;
                    t->rcv_nxt += n;
                    ooo_merge(t);
                    if (n)
                        wake(t);
                    if (!t->nooo && !t->fin_ooo && n && ++t->ack_pend < 2)
                        ack_now = false;           /* delayed ACK: every second segment, or on the timer */
                } else if (n) {
                    ooo_add(t, seq, seq + n);
                }
                if (t->fin_ooo && t->rcv_nxt == t->fin_ooo_seq) {
                    t->fin_ooo = false;
                    t->rcv_nxt++;
                    t->fin_rcvd = true;
                    wake(t);
                    if (t->state == ESTABLISHED) {
                        t->state = CLOSE_WAIT;
                    } else if (t->state == FIN_WAIT_1) {
                        t->state = CLOSING;
                    } else {
                        t->state = TIME_WAIT;
                        t->deadline = timer_ticks() + 2000;
                    }
                }
            }
        }
    }
    if (ack_now)
        send_ack(t);
    output(t);
}
