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

#define BUF      65536u
#define BUF_MASK (BUF - 1)
#define RTO_INIT 1000
#define RTO_MAX  16000

enum { CLOSED, SYN_SENT, ESTABLISHED, FIN_WAIT_1, FIN_WAIT_2, CLOSE_WAIT, CLOSING, LAST_ACK, TIME_WAIT };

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
    return MIN(BUF - t->rlen, 65535u);
}

/* Sends one segment; off/len select bytes of the send buffer (off from shead). */
static void segment(struct tcb *t, uint32_t seq, uint8_t flags, uint32_t off, uint32_t len)
{
    uint8_t b[TCP_HDR + 4 + TCP_MSS];
    struct tcp_hdr *h = (struct tcp_hdr *)b;
    size_t hl = TCP_HDR;
    if (flags & F_SYN) {                       /* MSS option */
        b[20] = 2;
        b[21] = 4;
        b[22] = TCP_MSS >> 8;
        b[23] = TCP_MSS & 0xFF;
        hl += 4;
    }
    h->sport = htons(t->lport);
    h->dport = htons(t->rport);
    h->seq = htonl(seq);
    h->ack = (flags & F_ACK) ? htonl(t->rcv_nxt) : 0;
    h->off = (uint8_t)((hl / 4) << 4);
    h->flags = flags;
    t->adv_wnd = rcv_window(t);
    h->win = htons((uint16_t)t->adv_wnd);
    h->csum = 0;
    h->urg = 0;
    if (len) {
        uint32_t start = (t->shead + off) & BUF_MASK;
        uint32_t first = MIN(len, BUF - start);
        memcpy(b + hl, t->sbuf + start, first);
        memcpy(b + hl + first, t->sbuf, len - first);
    }
    h->csum = net_checksum(b, hl + len, net_pseudo(t->lip, t->rip, 6, hl + len));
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
        arm(t);
    }
}

static uint32_t parse_mss(const uint8_t *o, size_t n)
{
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
            return MAX(64u, MIN(m, (uint32_t)TCP_MSS));
        }
        i += o[i + 1];
    }
    return 536;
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
    t->rbuf = kmalloc(BUF);
    if (!t->sbuf || !t->rbuf) {
        kfree(t->sbuf);
        kfree(t->rbuf);
        kfree(t);
        return NULL;
    }
    t->lip = net_ip();
    t->rip = dst;
    t->lport = lport;
    t->rport = dport;
    t->chan = chan;
    t->iss = net_random();
    t->snd_una = t->iss;
    t->snd_nxt = t->iss + 1;
    t->mss = 536;
    t->cwnd = 4 * 536;
    t->ssthresh = 65535;
    t->rto = RTO_INIT;
    t->state = SYN_SENT;
    t->next = tcbs;
    tcbs = t;
    segment(t, t->iss, F_SYN, 0, 0);
    t->rtx_at = timer_ticks() + t->rto;
    return t;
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
        uint32_t first = MIN(c, BUF - t->rhead);
        memcpy(buf, t->rbuf + t->rhead, first);
        memcpy((uint8_t *)buf + first, t->rbuf, c - first);
        t->rhead = (t->rhead + c) & BUF_MASK;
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
        kprintf("tcp: :%u seg=%u ooo-dropped=%u old=%u nospace=%u\n", t->lport, t->st_seg, t->st_ooo,
                t->st_old, t->st_zero);
    t->chan = NULL;
    switch (t->state) {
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
    if (t->state == SYN_SENT)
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
        uint32_t first = MIN(c, BUF - t->rhead);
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
    if (++t->retries > (t->state == SYN_SENT ? 5 : 10)) {
        t->err = -ETIMEDOUT;
        t->state = CLOSED;
        wake(t);
        return;
    }
    t->rto = MIN(t->rto * 2, (uint32_t)RTO_MAX);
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
        if (t->rtx_at && now >= t->rtx_at && t->state != CLOSED)
            timeout(t, now);
        if (t->state == CLOSED && !t->chan) {
            *pp = t->next;
            kfree(t->sbuf);
            kfree(t->rbuf);
            kfree(t);
            continue;
        }
        pp = &t->next;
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
        if (!(fl & F_RST))
            send_rst(src, dst, h, dlen);
        return;
    }

    if (t->state == SYN_SENT) {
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
        t->mss = parse_mss(p + TCP_HDR, hl - TCP_HDR);
        t->cwnd = 4 * t->mss;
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

    uint16_t win = ntohs(h->win);
    if (seq_lt(t->snd_una, ack) && seq_le(ack, t->snd_nxt)) {
        uint32_t acked = ack - t->snd_una;
        uint32_t data_acked = MIN(acked, t->slen);
        t->shead = (t->shead + data_acked) & BUF_MASK;
        t->slen -= data_acked;
        t->snd_una = ack;
        t->retries = 0;
        t->dupacks = 0;
        t->rto = RTO_INIT;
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
            if (BUF - t->rlen < dlen)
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
            if (seq == t->rcv_nxt) {
                uint32_t n = MIN(dlen, BUF - t->rlen);
                uint32_t pos = (t->rhead + t->rlen) & BUF_MASK;
                uint32_t first = MIN(n, BUF - pos);
                memcpy(t->rbuf + pos, data, first);
                memcpy(t->rbuf, data + first, n - first);
                t->rlen += n;
                t->rcv_nxt += n;
                if (n)
                    wake(t);
                if ((fl & F_FIN) && n == dlen) {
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
