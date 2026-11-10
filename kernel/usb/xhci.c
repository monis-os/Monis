/* xHCI (USB 3) host controller driver (WP-233).
 *
 * Own implementation from the xHCI 1.2 specification. Polled operation: the event ring is drained
 * from the timer tick (xhci_poll) and from the loops that wait for a command or transfer, which
 * complete one at a time (a controller-wide transfer lock). Nothing here needs an interrupt, but
 * every completion goes through ev_handle(), so an MSI/INTx handler can simply call xhci_poll().
 *
 * Layout: one 4 KiB page per transfer ring (255 TRBs + a link TRB), per device context, and for
 * the command ring, event ring, DCBAA and scratchpad array. All of it lives below 4 GiB, so a
 * controller without 64-bit addressing works too. Every exit path logs a reason, because real
 * hardware is debugged from photos of dmesg. */
#include "usb.h"
#include "pci.h"
#include "hw.h"
#include "mm.h"
#include "lib.h"
#include "arch.h"
#include "sched.h"

#define MAX_XHC     2
#define MAXSLOTS    32
#define RING_N      256                 /* TRBs per ring page; the last one is the link TRB */
#define RING_USE    (RING_N - 1)
#define MAX_BULK_TRB 200

/* capability registers */
#define CAP_HCSP1   0x04
#define CAP_HCSP2   0x08
#define CAP_HCSP3   0x0C
#define CAP_HCC1    0x10
#define CAP_DBOFF   0x14
#define CAP_RTSOFF  0x18

/* operational registers */
#define OP_CMD      0x00
#define OP_STS      0x04
#define OP_PGSZ     0x08
#define OP_CRCR     0x18
#define OP_DCBAAP   0x30
#define OP_CONFIG   0x38
#define OP_PORT     0x400

#define CMD_RUN     (1u << 0)
#define CMD_RESET   (1u << 1)
#define STS_HCH     (1u << 0)
#define STS_HSE     (1u << 2)
#define STS_CNR     (1u << 11)

/* port status and control */
#define PS_CCS      (1u << 0)
#define PS_PED      (1u << 1)
#define PS_PR       (1u << 4)
#define PS_PLS(v)   (((v) >> 5) & 0xF)
#define PS_PP       (1u << 9)
#define PS_SPEED(v) (((v) >> 10) & 0xF)
#define PS_CHG      (0x7Fu << 17)       /* CSC PEC WRC OCC PRC PLC CEC: write 1 to clear */
#define PS_PRC      (1u << 21)
#define PS_WRC      (1u << 19)
#define PS_WPR      (1u << 31)
/* the bits that must be written back unchanged (everything but PED and the change bits) */
#define PS_KEEP     ((1u << 0) | (1u << 3) | (0xFu << 5) | (1u << 9) | (0xFu << 10) | (3u << 14) | (7u << 25) | (1u << 30))

/* TRB types */
#define TRB_NORMAL  1
#define TRB_SETUP   2
#define TRB_DATA    3
#define TRB_STATUS  4
#define TRB_LINK    6
#define CMD_ENABLE_SLOT   9
#define CMD_DISABLE_SLOT  10
#define CMD_ADDRESS       11
#define CMD_CONFIGURE     12
#define CMD_EVALUATE      13
#define CMD_RESET_EP      14
#define CMD_STOP_EP       15
#define CMD_SET_DEQ       16
#define EV_TRANSFER       32
#define EV_CMD_DONE       33
#define EV_PORT_CHANGE    34

#define CC_SUCCESS  1
#define CC_STALL    6
#define CC_SHORT    13

struct xtrb {
    volatile uint32_t d0, d1, d2, d3;
};

struct xring {
    struct xtrb *trb;
    uint64_t phys;
    int enq;
    uint32_t cycle;
};

struct xep {
    struct xring ring;
    bool open;
    uint8_t type;                       /* USB_EP_BULK / USB_EP_INT / 0 = control */
    uint8_t dci;
    uint16_t mps;
    void *hid;                          /* interrupt endpoint feeding the HID/BT layer */
    void (*int_cb)(void *ctx, const uint8_t *data, int len);
    uint8_t *ibuf;
    uint64_t ibuf_phys;
    uint8_t ilen;
    volatile uint8_t err;               /* completion code of a failed interrupt transfer */
    uint8_t retries;
};

struct xslot {
    bool used;
    struct usb_dev *dev;
    uint64_t dctx_phys;
    uint8_t *dctx;
    struct xep ep[32];
};

struct xhci {
    struct pci_dev pci;
    volatile uint8_t *cap, *op, *rt, *db;
    uint32_t csz;                       /* context size: 32 or 64 */
    bool ac64;
    int nports, maxslots;
    uint8_t pmajor[256];                /* USB major version of each port (2 or 3) */
    uint8_t port_dev[256];              /* a device was enumerated on this root port */
    uint64_t port_ts[256];              /* tick of our last reset of the port: its change events are ours */
    struct xring cmdr;
    struct xtrb *evr;
    uint64_t evr_phys;
    int ev_deq;
    uint32_t ev_cycle;
    uint64_t *dcbaa;
    uint64_t dcbaa_phys;
    uint8_t *inctx;
    uint64_t inctx_phys;
    uint8_t *dma;                       /* control transfer bounce page */
    uint64_t dma_phys;
    struct xslot slot[MAXSLOTS + 1];
    volatile int evt_busy, xfer_busy;
    volatile bool running, dead;
    volatile int work;
    volatile uint32_t psc[8];           /* ports with a status change event */
    /* the one command in flight */
    struct { volatile int done; volatile uint8_t cc; volatile uint8_t slot; uint64_t trb; } cmd;
    /* the one synchronous transfer in flight */
    struct {
        struct xep *ep;
        int start, count, data_rel;
        bool control;
        volatile int done, data_seen;
        volatile uint8_t cc;
        volatile uint32_t resid, data_resid;
        volatile int rel;
    } cur;
    uint32_t lens[RING_N];              /* byte count of each TRB of the current bulk transfer */
    char name[16];
};

static struct xhci xhcs[MAX_XHC];
static int nxhc;

/* ---- small helpers ---- */

static inline uint32_t r32(volatile uint8_t *base, uint32_t off)
{
    return *(volatile uint32_t *)(base + off);
}

static inline void w32(volatile uint8_t *base, uint32_t off, uint32_t v)
{
    *(volatile uint32_t *)(base + off) = v;
}

static inline void w64(volatile uint8_t *base, uint32_t off, uint64_t v)
{
    w32(base, off, (uint32_t)v);
    w32(base, off + 4, (uint32_t)(v >> 32));
}

static bool wait32(volatile uint8_t *base, uint32_t off, uint32_t mask, uint32_t want, uint64_t timeout_us)
{
    uint64_t end = tsc_now_us() + timeout_us;
    while ((r32(base, off) & mask) != want) {
        if (tsc_now_us() > end)
            return false;
        cpu_relax();
    }
    return true;
}

void xhci_name_to(struct xhci *x, char *buf, size_t n)
{
    ksnprintf(buf, n, "%s", x->name);
}

static void *page_alloc(uint64_t *phys)
{
    uint64_t p = dma_alloc_page();
    if (!p)
        return NULL;
    *phys = p;
    return P2V(p);
}

static bool ring_init(struct xring *r)
{
    r->trb = page_alloc(&r->phys);
    if (!r->trb)
        return false;
    r->enq = 0;
    r->cycle = 1;
    /* the link TRB at the end points back to the start and toggles the cycle bit */
    r->trb[RING_USE].d0 = (uint32_t)r->phys;
    r->trb[RING_USE].d1 = (uint32_t)(r->phys >> 32);
    r->trb[RING_USE].d2 = 0;
    r->trb[RING_USE].d3 = (TRB_LINK << 10) | (1u << 1);
    return true;
}

static void ring_free(struct xring *r)
{
    if (r->trb)
        pmm_free(r->phys);
    memset(r, 0, sizeof *r);
}

/* Queues one TRB; flags carries everything but the cycle bit. Returns the TRB's physical address. */
static uint64_t ring_push(struct xring *r, uint32_t d0, uint32_t d1, uint32_t d2, uint32_t flags)
{
    struct xtrb *t = &r->trb[r->enq];
    uint64_t phys = r->phys + (uint64_t)r->enq * sizeof(struct xtrb);
    t->d0 = d0;
    t->d1 = d1;
    t->d2 = d2;
    __sync_synchronize();
    t->d3 = flags | r->cycle;
    r->enq++;
    if (r->enq == RING_USE) {
        struct xtrb *l = &r->trb[RING_USE];
        l->d3 = (TRB_LINK << 10) | (1u << 1) | (flags & (1u << 4)) | r->cycle;   /* chain follows the TD */
        r->enq = 0;
        r->cycle ^= 1;
    }
    return phys;
}

/* ---- contexts ---- */

static uint32_t *ictx(struct xhci *x, int idx)
{
    return (uint32_t *)(x->inctx + (size_t)idx * x->csz);
}

static uint32_t *dctx(struct xhci *x, struct xslot *s, int idx)
{
    return (uint32_t *)(s->dctx + (size_t)idx * x->csz);
}

/* ---- event ring ---- */

static void int_requeue(struct xhci *x, struct xslot *s, struct xep *ep, int slot)
{
    ring_push(&ep->ring, (uint32_t)ep->ibuf_phys, (uint32_t)(ep->ibuf_phys >> 32), ep->ilen,
              (TRB_NORMAL << 10) | (1u << 5) | (1u << 2));
    __sync_synchronize();
    w32(x->db, (uint32_t)slot * 4, ep->dci);
    (void)s;
}

static void ev_handle(struct xhci *x, volatile struct xtrb *e)
{
    uint32_t d2 = e->d2, d3 = e->d3;
    int type = (int)((d3 >> 10) & 63);
    uint64_t ptr = (uint64_t)e->d0 | ((uint64_t)e->d1 << 32);
    uint8_t cc = (uint8_t)(d2 >> 24);

    if (type == EV_TRANSFER) {
        int slot = (int)(d3 >> 24), epid = (int)((d3 >> 16) & 31);
        if (slot < 1 || slot > MAXSLOTS)
            return;
        struct xslot *s = &x->slot[slot];
        struct xep *ep = &s->ep[epid];
        if (!s->used || !ep->open)
            return;
        if (ep->hid) {
            if (cc == CC_SUCCESS || cc == CC_SHORT) {
                int n = (int)ep->ilen - (int)(d2 & 0xFFFFFF);
                if (ep->int_cb)
                    ep->int_cb(ep->hid, ep->ibuf, n < 0 ? 0 : n);
                else
                    hid_input(ep->hid, ep->ibuf, n < 0 ? 0 : n);
                int_requeue(x, s, ep, slot);
            } else {
                ep->err = cc;
                x->work = 1;
            }
            return;
        }
        if (x->cur.ep != ep || x->cur.done)
            return;
        int idx = (int)((ptr - ep->ring.phys) / sizeof(struct xtrb));
        if (ptr < ep->ring.phys || idx >= RING_USE)
            return;
        int rel = (idx - x->cur.start + RING_USE) % RING_USE;
        if (rel >= x->cur.count)
            return;                                         /* a stale event of an earlier transfer */
        if (x->cur.control && x->cur.data_rel >= 0 && rel == x->cur.data_rel &&
            (cc == CC_SUCCESS || cc == CC_SHORT)) {
            x->cur.data_resid = d2 & 0xFFFFFF;              /* data stage ended short: the status stage follows */
            x->cur.data_seen = 1;
            return;
        }
        x->cur.cc = cc;
        x->cur.resid = d2 & 0xFFFFFF;
        x->cur.rel = rel;
        __sync_synchronize();
        x->cur.done = 1;
    } else if (type == EV_CMD_DONE) {
        if (ptr == x->cmd.trb && !x->cmd.done) {
            x->cmd.cc = cc;
            x->cmd.slot = (uint8_t)(d3 >> 24);
            __sync_synchronize();
            x->cmd.done = 1;
        }
    } else if (type == EV_PORT_CHANGE) {
        int p = (int)(ptr >> 24) & 0xFF;
        x->psc[p >> 5] |= 1u << (p & 31);
        x->work = 1;
    }
}

static void poll_one(struct xhci *x)
{
    if (!x->running || x->dead)
        return;
    if (__sync_lock_test_and_set(&x->evt_busy, 1))
        return;
    int n = 0;
    for (;;) {
        volatile struct xtrb *e = &x->evr[x->ev_deq];
        if ((e->d3 & 1) != x->ev_cycle)
            break;
        __sync_synchronize();
        ev_handle(x, e);
        n++;
        if (++x->ev_deq == RING_N) {
            x->ev_deq = 0;
            x->ev_cycle ^= 1;
        }
        if (n >= 4 * RING_N)
            break;                                          /* a controller that never stops posting events */
    }
    if (n) {
        uint64_t erdp = x->evr_phys + (uint64_t)x->ev_deq * sizeof(struct xtrb);
        w64(x->rt, 0x38, erdp | (1u << 3));                 /* new dequeue pointer, clear Event Handler Busy */
        w32(x->rt, 0x20, 3);                                /* clear Interrupt Pending */
    }
    __sync_lock_release(&x->evt_busy);
}

void xhci_poll(void)
{
    for (int i = 0; i < nxhc; i++)
        poll_one(&xhcs[i]);
}

bool xhci_work_pending(void)
{
    for (int i = 0; i < nxhc; i++)
        if (xhcs[i].work)
            return true;
    return false;
}

/* ---- the controller lock, commands ---- */

static void lock(struct xhci *x)
{
    while (__sync_lock_test_and_set(&x->xfer_busy, 1)) {
        if (current && current->pid != 0)
            sleep_ms(1);
        else
            bkl_pause();                  /* WP-247: idle/boot context cannot sleep; let a waiter that dropped the BKL finish */
    }
}

static void unlock(struct xhci *x)
{
    __sync_lock_release(&x->xfer_busy);
}

static void controller_stop(struct xhci *x, const char *why)
{
    kprintf("xHCI %s: %s; controller stopped\n", x->name, why);
    x->dead = true;
    w32(x->op, OP_CMD, r32(x->op, OP_CMD) & ~CMD_RUN);
}

/* Runs one command and waits for its completion event. Returns the completion code, or -1. */
static int xcmd(struct xhci *x, uint32_t d0, uint32_t d1, uint32_t d2, uint32_t d3, uint8_t *slot_out)
{
    if (x->dead)
        return -1;
    x->cmd.done = 0;
    x->cmd.trb = ring_push(&x->cmdr, d0, d1, d2, d3);
    __sync_synchronize();
    w32(x->db, 0, 0);
    uint64_t end = tsc_now_us() + 2000000;
    while (!x->cmd.done) {
        poll_one(x);
        if (tsc_now_us() > end) {
            kprintf("xHCI %s: command type %u timed out (usbsts %08x)\n", x->name, (d3 >> 10) & 63,
                    r32(x->op, OP_STS));
            controller_stop(x, "command ring is not answering");
            return -1;
        }
        cpu_relax();
        irq_window();
    }
    if (slot_out)
        *slot_out = x->cmd.slot;
    return x->cmd.cc;
}

/* ---- transfers ---- */

static int cc_to_result(uint8_t cc)
{
    if (cc == CC_SUCCESS || cc == CC_SHORT)
        return USB_OK;
    return cc == CC_STALL ? USB_STALL : USB_ERROR;
}

/* After a failed transfer the endpoint is halted: Reset Endpoint, then point the dequeue pointer
 * at the next free TRB so that the following transfer starts clean. */
static void ep_recover(struct xhci *x, int slot, struct xep *ep)
{
    xcmd(x, 0, 0, 0, (CMD_RESET_EP << 10) | ((uint32_t)ep->dci << 16) | ((uint32_t)slot << 24), NULL);
    uint64_t deq = ep->ring.phys + (uint64_t)ep->ring.enq * sizeof(struct xtrb);
    xcmd(x, (uint32_t)deq | ep->ring.cycle, (uint32_t)(deq >> 32), 0,
         (CMD_SET_DEQ << 10) | ((uint32_t)ep->dci << 16) | ((uint32_t)slot << 24), NULL);
}

/* A transfer that never finished: stop the endpoint (so the controller leaves the buffers alone),
 * then resynchronise the dequeue pointer. */
static void ep_abort(struct xhci *x, int slot, struct xep *ep)
{
    int cc = xcmd(x, 0, 0, 0, (CMD_STOP_EP << 10) | ((uint32_t)ep->dci << 16) | ((uint32_t)slot << 24), NULL);
    if (cc != CC_SUCCESS && cc != 19 /* context state error: already stopped */) {
        kprintf("xHCI %s: stop endpoint failed (cc %d)\n", x->name, cc);
        controller_stop(x, "cannot stop a stuck endpoint");
        return;
    }
    uint64_t deq = ep->ring.phys + (uint64_t)ep->ring.enq * sizeof(struct xtrb);
    xcmd(x, (uint32_t)deq | ep->ring.cycle, (uint32_t)(deq >> 32), 0,
         (CMD_SET_DEQ << 10) | ((uint32_t)ep->dci << 16) | ((uint32_t)slot << 24), NULL);
}

/* Is the next event slot of the event ring already written by the controller? (read only) */
static bool ev_pending(struct xhci *x)
{
    volatile struct xtrb *e = &x->evr[x->ev_deq];
    return (e->d3 & 1) == x->ev_cycle;
}

static int wait_cur(struct xhci *x, struct usb_dev *d, struct xep *ep, uint64_t timeout_us, const char *what)
{
    uint64_t end = tsc_now_us() + timeout_us;
    while (!x->cur.done) {
        poll_one(x);
        if (d->gone)
            return USB_ERROR;
        if (tsc_now_us() > end) {
            kprintf("xHCI %s: %s timed out on slot %u ep %u (usbsts %08x)\n", x->name, what, d->slot, ep->dci,
                    r32(x->op, OP_STS));
            ep_abort(x, d->slot, ep);
            return USB_TIMEOUT;
        }
        if (x->cur.done)
            break;
        /* WP-247: wait for the next event WITHOUT the Big Kernel Lock. The loop only reads the completion flag,
         * the head of the event ring (hardware-written memory) and the clock; everything that changes controller
         * state (poll_one, abort) runs after the lock is back. The transfer stays ours through xfer_busy, other
         * transfers sleep in lock(); the BSP tick may drain the event ring meanwhile and set cur.done for us. */
        uint32_t depth = bkl_drop();
        while (!x->cur.done && !d->gone && !ev_pending(x) && tsc_now_us() <= end) {
            cpu_relax();
            tlb_flush_if_pending();
            irq_window();                               /* WP-242: keep the compositor and input alive during bulk reads */
        }
        bkl_retake(depth);
    }
    return USB_OK;
}

int xhci_control(struct usb_dev *d, uint8_t reqtype, uint8_t req, uint16_t value, uint16_t index,
                 void *data, uint16_t len)
{
    struct xhci *x = d->xhc;
    if (x->dead || d->gone || !d->slot)
        return USB_ERROR;
    if (len > 2048)
        return USB_ERROR;
    struct xep *ep = &x->slot[d->slot].ep[1];
    bool in = reqtype & 0x80;
    lock(x);
    uint8_t *buf = x->dma;
    uint64_t bp = x->dma_phys;
    if (!in && len)
        memcpy(buf, data, len);
    x->cur.ep = ep;
    x->cur.start = ep->ring.enq;
    x->cur.count = len ? 3 : 2;
    x->cur.data_rel = len ? 1 : -1;
    x->cur.control = true;
    x->cur.done = 0;
    x->cur.data_seen = 0;
    x->cur.data_resid = 0;
    x->cur.cc = 0;
    uint32_t trt = len ? (in ? 3u : 2u) : 0u;
    ring_push(&ep->ring, (uint32_t)reqtype | ((uint32_t)req << 8) | ((uint32_t)value << 16),
              (uint32_t)index | ((uint32_t)len << 16), 8, (TRB_SETUP << 10) | (1u << 6) | (trt << 16));
    if (len)
        ring_push(&ep->ring, (uint32_t)bp, (uint32_t)(bp >> 32), len,
                  (TRB_DATA << 10) | (in ? (1u << 16) : 0) | (1u << 2));
    ring_push(&ep->ring, 0, 0, 0, (TRB_STATUS << 10) | (1u << 5) | ((in && len) ? 0 : (1u << 16)));
    __sync_synchronize();
    w32(x->db, (uint32_t)d->slot * 4, 1);

    int r = wait_cur(x, d, ep, 2000000, "control transfer");
    int res;
    if (r != USB_OK) {
        res = r;
    } else {
        res = cc_to_result(x->cur.cc);
        if (res != USB_OK) {
            if (x->cur.cc != CC_STALL)
                kprintf("xHCI %s: control %02x/%02x on slot %u failed, cc %u\n", x->name, reqtype, req, d->slot,
                        x->cur.cc);
            ep_recover(x, d->slot, ep);
        } else if (len) {
            res = (int)len - (int)(x->cur.data_seen ? x->cur.data_resid : 0);
            if (res < 0)
                res = 0;
            if (in && res > 0)
                memcpy(data, buf, (size_t)res);
        } else {
            res = 0;
        }
    }
    x->cur.ep = NULL;
    unlock(x);
    return res;
}

int xhci_bulk(struct usb_dev *d, struct usb_ep *uep, bool in, const uint64_t *pages, size_t offset, size_t len)
{
    struct xhci *x = d->xhc;
    struct xep *ep = (struct xep *)uep;
    if (x->dead || d->gone || !ep || !len || offset >= PAGE_SIZE)
        return USB_ERROR;
    size_t ntrb = (offset + len + PAGE_SIZE - 1) / PAGE_SIZE;
    if (ntrb > MAX_BULK_TRB)
        return USB_ERROR;
    uint32_t mps = ep->mps ? ep->mps : 512;
    uint32_t total_pk = (uint32_t)((len + mps - 1) / mps);
    lock(x);
    x->cur.ep = ep;
    x->cur.start = ep->ring.enq;
    x->cur.count = (int)ntrb;
    x->cur.data_rel = -1;
    x->cur.control = false;
    x->cur.done = 0;
    x->cur.cc = 0;
    size_t done = 0, off = offset;
    for (size_t i = 0; i < ntrb; i++) {
        size_t n = MIN(PAGE_SIZE - off, len - done);
        bool last = done + n == len;
        uint64_t a = pages[i] + off;
        uint32_t sent = (uint32_t)((done + n) / mps);
        uint32_t td = last ? 0 : MIN(total_pk - sent, 31u);
        x->lens[i] = (uint32_t)n;
        ring_push(&ep->ring, (uint32_t)a, (uint32_t)(a >> 32), (uint32_t)n | (td << 17),
                  (TRB_NORMAL << 10) | (1u << 2) | (last ? (1u << 5) : (1u << 4)));
        done += n;
        off = 0;
    }
    __sync_synchronize();
    w32(x->db, (uint32_t)d->slot * 4, ep->dci);

    int r = wait_cur(x, d, ep, 5000000 + (uint64_t)(len >> 10) * 5000, "bulk transfer");
    int res;
    if (r != USB_OK) {
        res = r;
    } else {
        res = cc_to_result(x->cur.cc);
        if (res != USB_OK) {
            if (x->cur.cc != CC_STALL)
                kprintf("xHCI %s: bulk on slot %u ep %u failed, cc %u\n", x->name, d->slot, ep->dci, x->cur.cc);
            ep_recover(x, d->slot, ep);
        } else if (x->cur.cc == CC_SHORT) {
            size_t moved = 0;
            for (int i = 0; i <= x->cur.rel && i < (int)ntrb; i++)
                moved += x->lens[i];
            moved = moved > x->cur.resid ? moved - x->cur.resid : 0;
            res = (int)moved;
        } else {
            res = (int)len;
        }
    }
    x->cur.ep = NULL;
    unlock(x);
    return res;
}

/* ---- device slots ---- */

int xhci_alloc_device(struct usb_dev *d)
{
    struct xhci *x = d->xhc;
    uint8_t slot = 0;
    lock(x);
    int cc = xcmd(x, 0, 0, 0, CMD_ENABLE_SLOT << 10, &slot);
    if (cc != CC_SUCCESS || slot < 1 || slot > MAXSLOTS || x->slot[slot].used) {
        kprintf("xHCI %s: Enable Slot failed (cc %d, slot %u)\n", x->name, cc, slot);
        if (cc == CC_SUCCESS && slot)
            xcmd(x, 0, 0, 0, (CMD_DISABLE_SLOT << 10) | ((uint32_t)slot << 24), NULL);
        unlock(x);
        return -1;
    }
    struct xslot *s = &x->slot[slot];
    memset(s, 0, sizeof *s);
    s->dctx = page_alloc(&s->dctx_phys);
    struct xep *e0 = &s->ep[1];
    if (!s->dctx || !ring_init(&e0->ring)) {
        kprintf("xHCI %s: out of memory for slot %u\n", x->name, slot);
        if (s->dctx)
            pmm_free(s->dctx_phys);
        memset(s, 0, sizeof *s);
        xcmd(x, 0, 0, 0, (CMD_DISABLE_SLOT << 10) | ((uint32_t)slot << 24), NULL);
        unlock(x);
        return -1;
    }
    e0->open = true;
    e0->dci = 1;
    e0->mps = d->mps0;
    x->dcbaa[slot] = s->dctx_phys;

    memset(x->inctx, 0, PAGE_SIZE);
    uint32_t *c = ictx(x, 0);
    c[1] = 3;                                               /* add: slot + EP0 */
    uint32_t *sc = ictx(x, 1);
    sc[0] = (d->route & 0xFFFFF) | ((uint32_t)d->speed << 20) | (1u << 27);
    sc[1] = (uint32_t)d->rootport << 16;
    if (d->parent && (d->speed == 1 || d->speed == 2) && d->parent->speed == 3)
        sc[2] = d->parent->slot | ((uint32_t)d->parent_port << 8);       /* low/full speed behind a high speed hub: its TT */
    uint32_t *ec = ictx(x, 2);
    ec[1] = (3u << 1) | (4u << 3) | ((uint32_t)d->mps0 << 16);
    ec[2] = (uint32_t)e0->ring.phys | 1;
    ec[3] = (uint32_t)(e0->ring.phys >> 32);
    ec[4] = 8;
    __sync_synchronize();
    cc = xcmd(x, (uint32_t)x->inctx_phys, (uint32_t)(x->inctx_phys >> 32), 0,
              (CMD_ADDRESS << 10) | ((uint32_t)slot << 24), NULL);
    if (cc != CC_SUCCESS) {
        kprintf("xHCI %s: Address Device failed on slot %u (cc %d)\n", x->name, slot, cc);
        x->dcbaa[slot] = 0;
        ring_free(&e0->ring);
        pmm_free(s->dctx_phys);
        memset(s, 0, sizeof *s);
        xcmd(x, 0, 0, 0, (CMD_DISABLE_SLOT << 10) | ((uint32_t)slot << 24), NULL);
        unlock(x);
        return -1;
    }
    s->used = true;
    s->dev = d;
    d->slot = slot;
    d->ep0 = (struct usb_ep *)e0;
    d->dma64 = x->ac64;
    unlock(x);
    return 0;
}

/* Full speed devices start with an 8 byte EP0 guess; tell the controller the real size. */
int xhci_fix_ep0(struct usb_dev *d, uint16_t mps)
{
    struct xhci *x = d->xhc;
    struct xslot *s = &x->slot[d->slot];
    lock(x);
    memset(x->inctx, 0, PAGE_SIZE);
    ictx(x, 0)[1] = 2;                                      /* add: EP0 */
    memcpy(ictx(x, 2), dctx(x, s, 1), x->csz);
    uint32_t *ec = ictx(x, 2);
    ec[1] = (ec[1] & 0xFFFF) | ((uint32_t)mps << 16);
    __sync_synchronize();
    int cc = xcmd(x, (uint32_t)x->inctx_phys, (uint32_t)(x->inctx_phys >> 32), 0,
                  (CMD_EVALUATE << 10) | ((uint32_t)d->slot << 24), NULL);
    unlock(x);
    s->ep[1].mps = mps;
    d->mps0 = mps;
    if (cc != CC_SUCCESS)
        kprintf("xHCI %s: Evaluate Context (EP0 packet size %u) failed, cc %d\n", x->name, mps, cc);
    return cc == CC_SUCCESS ? 0 : -1;
}

/* Hub fields of the slot context: number of ports, think time, multiple TTs. */
int xhci_update_hub(struct usb_dev *d, int nports, int ttt, bool mtt)
{
    struct xhci *x = d->xhc;
    struct xslot *s = &x->slot[d->slot];
    lock(x);
    memset(x->inctx, 0, PAGE_SIZE);
    ictx(x, 0)[1] = 1;                                      /* add: slot */
    memcpy(ictx(x, 1), dctx(x, s, 0), x->csz);
    uint32_t *sc = ictx(x, 1);
    sc[0] |= (1u << 26) | (mtt ? (1u << 25) : 0);
    sc[1] = (sc[1] & 0x00FFFFFF) | ((uint32_t)nports << 24);
    sc[2] = (sc[2] & ~(3u << 16)) | ((uint32_t)(ttt & 3) << 16);
    __sync_synchronize();
    int cc = xcmd(x, (uint32_t)x->inctx_phys, (uint32_t)(x->inctx_phys >> 32), 0,
                  (CMD_EVALUATE << 10) | ((uint32_t)d->slot << 24), NULL);
    if (cc != CC_SUCCESS)
        cc = xcmd(x, (uint32_t)x->inctx_phys, (uint32_t)(x->inctx_phys >> 32), 0,
                  (CMD_CONFIGURE << 10) | ((uint32_t)d->slot << 24), NULL);
    unlock(x);
    if (cc != CC_SUCCESS)
        kprintf("xHCI %s: hub update on slot %u failed, cc %d\n", x->name, d->slot, cc);
    return cc == CC_SUCCESS ? 0 : -1;
}

struct usb_ep *xhci_ep_open(struct usb_dev *d, uint8_t epaddr, uint8_t type, uint16_t mps, uint8_t interval,
                            uint8_t burst)
{
    struct xhci *x = d->xhc;
    struct xslot *s = &x->slot[d->slot];
    bool in = epaddr & 0x80;
    int dci = (epaddr & 15) * 2 + (in ? 1 : 0);
    if (dci < 2 || dci > 31 || s->ep[dci].open)
        return NULL;
    struct xep *ep = &s->ep[dci];
    memset(ep, 0, sizeof *ep);
    if (!ring_init(&ep->ring)) {
        kprintf("xHCI %s: out of memory for an endpoint ring\n", x->name);
        return NULL;
    }
    ep->dci = (uint8_t)dci;
    ep->type = type;
    ep->mps = mps;

    uint32_t xtype = type == USB_EP_BULK ? (in ? 6u : 2u) : (in ? 7u : 3u);
    uint32_t ivl = 0;
    if (type == USB_EP_INT) {
        if (d->speed >= 3)
            ivl = interval ? (uint32_t)interval - 1 : 0;                    /* 2^(n) * 125 us */
        else {
            uint32_t ms = interval ? interval : 1, e = 3;
            while (e < 10 && (1u << (e - 3)) < ms)
                e++;
            ivl = e;                                                        /* frames to 125 us exponent */
        }
    }
    lock(x);
    memset(x->inctx, 0, PAGE_SIZE);
    ictx(x, 0)[1] = 1u | (1u << dci);
    memcpy(ictx(x, 1), dctx(x, s, 0), x->csz);
    uint32_t *sc = ictx(x, 1);
    uint32_t entries = sc[0] >> 27;
    if ((uint32_t)dci > entries)
        entries = (uint32_t)dci;
    sc[0] = (sc[0] & 0x07FFFFFF) | (entries << 27);
    uint32_t *ec = ictx(x, 1 + dci);
    ec[0] = ivl << 16;
    ec[1] = (3u << 1) | (xtype << 3) | ((uint32_t)burst << 8) | ((uint32_t)mps << 16);
    ec[2] = (uint32_t)ep->ring.phys | 1;
    ec[3] = (uint32_t)(ep->ring.phys >> 32);
    ec[4] = (type == USB_EP_INT ? (uint32_t)mps * (burst + 1u) : 1024u) | ((type == USB_EP_INT ? (uint32_t)mps * (burst + 1u) : 0u) << 16);
    __sync_synchronize();
    int cc = xcmd(x, (uint32_t)x->inctx_phys, (uint32_t)(x->inctx_phys >> 32), 0,
                  (CMD_CONFIGURE << 10) | ((uint32_t)d->slot << 24), NULL);
    unlock(x);
    if (cc != CC_SUCCESS) {
        kprintf("xHCI %s: Configure Endpoint %02x failed on slot %u (cc %d)\n", x->name, epaddr, d->slot, cc);
        ring_free(&ep->ring);
        return NULL;
    }
    ep->open = true;
    return (struct usb_ep *)ep;
}

/* Host side of CLEAR_FEATURE(ENDPOINT_HALT): reset the endpoint and restart its ring. */
void xhci_ep_reset(struct usb_dev *d, struct usb_ep *uep)
{
    struct xhci *x = d->xhc;
    if (x->dead || d->gone)
        return;
    lock(x);
    ep_recover(x, d->slot, (struct xep *)uep);
    unlock(x);
}

int xhci_int_start_cb(struct usb_dev *d, struct usb_ep *uep, void *ctx, uint8_t len,
                      void (*cb)(void *ctx, const uint8_t *data, int len))
{
    struct xhci *x = d->xhc;
    struct xep *ep = (struct xep *)uep;
    struct xslot *s = &x->slot[d->slot];
    if (!ep || !len)
        return -1;
    ep->ibuf = page_alloc(&ep->ibuf_phys);
    if (!ep->ibuf)
        return -1;
    ep->ilen = len;
    ep->hid = ctx;
    ep->int_cb = cb;
    lock(x);
    int_requeue(x, s, ep, d->slot);
    unlock(x);
    return 0;
}

int xhci_int_start(struct usb_dev *d, struct usb_ep *uep, void *ctx, uint8_t len)
{
    if (len > 64)
        return -1;
    return xhci_int_start_cb(d, uep, ctx, len, hid_input);
}

void xhci_free_device(struct usb_dev *d)
{
    struct xhci *x = d->xhc;
    if (!x || !d->slot)
        return;
    int slot = d->slot;
    struct xslot *s = &x->slot[slot];
    if (!s->used)
        return;
    lock(x);
    for (int i = 0; i < 32; i++) {
        s->ep[i].hid = NULL;
        s->ep[i].int_cb = NULL;
    }
    if (!x->dead)
        xcmd(x, 0, 0, 0, (CMD_DISABLE_SLOT << 10) | ((uint32_t)slot << 24), NULL);
    x->dcbaa[slot] = 0;
    for (int i = 0; i < 32; i++) {
        struct xep *ep = &s->ep[i];
        if (ep->ibuf)
            pmm_free(ep->ibuf_phys);
        ring_free(&ep->ring);
    }
    pmm_free(s->dctx_phys);
    memset(s, 0, sizeof *s);
    unlock(x);
    d->slot = 0;
}

/* ---- ports ---- */

static const char *pls_name(uint32_t pls)
{
    static const char *const n[] = { "U0", "U1", "U2", "U3", "Disabled", "RxDetect", "Inactive", "Polling",
                                     "Recovery", "HotReset", "Compliance", "TestMode", "?", "?", "?", "Resume" };
    return n[pls & 15];
}

/* Resets a root port that has a device on it; returns the speed id of the enabled port, or 0. */
static int port_reset(struct xhci *x, int p)
{
    uint32_t off = OP_PORT + 0x10u * (uint32_t)(p - 1);
    uint32_t v = r32(x->op, off);
    if (!(v & PS_CCS)) {
        kprintf("xHCI %s: port %d: nothing connected\n", x->name, p);
        return 0;
    }
    if (x->pmajor[p] == 3) {
        /* USB 3 links train on their own: wait for U0 */
        for (int i = 0; i < 100; i++) {
            v = r32(x->op, off);
            if ((v & PS_PED) && PS_PLS(v) == 0)
                break;
            if (PS_PLS(v) == 6 || PS_PLS(v) == 10)
                break;
            mdelay(5);
        }
        if (PS_PLS(v) == 6 || PS_PLS(v) == 10) {
            kprintf("xHCI %s: port %d link is %s, warm reset\n", x->name, p, pls_name(PS_PLS(v)));
            w32(x->op, off, (v & PS_KEEP) | PS_WPR);
            wait32(x->op, off, PS_WRC, PS_WRC, 500000);
            v = r32(x->op, off);
            w32(x->op, off, (v & PS_KEEP) | PS_WRC | PS_PRC | (v & PS_CHG));
            mdelay(20);
            v = r32(x->op, off);
        }
        if (!((v & PS_PED) && PS_PLS(v) == 0)) {
            /* not up by itself: a hot reset */
            w32(x->op, off, (v & PS_KEEP) | PS_PR);
            wait32(x->op, off, PS_PRC, PS_PRC, 500000);
            v = r32(x->op, off);
            w32(x->op, off, (v & PS_KEEP) | (v & PS_CHG));
            mdelay(10);
            v = r32(x->op, off);
        }
    } else {
        w32(x->op, off, (v & PS_KEEP) | PS_PR);
        if (!wait32(x->op, off, PS_PRC, PS_PRC, 500000)) {
            kprintf("xHCI %s: port %d reset did not finish (portsc %08x)\n", x->name, p, r32(x->op, off));
            return 0;
        }
        v = r32(x->op, off);
        w32(x->op, off, (v & PS_KEEP) | (v & PS_CHG));
        mdelay(10);
        v = r32(x->op, off);
    }
    w32(x->op, off, (v & PS_KEEP) | (v & PS_CHG));          /* acknowledge every change bit */
    v = r32(x->op, off);
    if (!(v & PS_CCS) || !(v & PS_PED)) {
        kprintf("xHCI %s: port %d not enabled after reset (portsc %08x, link %s)\n", x->name, p, v,
                pls_name(PS_PLS(v)));
        return 0;
    }
    int sp = (int)PS_SPEED(v);
    if (sp < 1 || sp > 5)
        sp = x->pmajor[p] == 3 ? 4 : 3;
    return sp;
}

int xhci_enumerate_port(struct xhci *x, int p)
{
    int speed = port_reset(x, p);
    x->port_ts[p] = timer_ticks();
    if (!speed)
        return -1;
    x->port_dev[p] = 1;
    int r = usb_enumerate_xhci(x, NULL, 0, (uint8_t)speed, (uint8_t)p);
    if (r < 0)
        kprintf("xHCI %s: port %d: device did not enumerate\n", x->name, p);
    return r;
}

/* Hot plug and error recovery, from a context that may spin. */
void xhci_deferred(void)
{
    for (int i = 0; i < nxhc; i++) {
        struct xhci *x = &xhcs[i];
        if (!x->work || x->dead)
            continue;
        x->work = 0;
        for (int p = 1; p <= x->nports && p < 256; p++) {
            if (!(x->psc[p >> 5] & (1u << (p & 31))))
                continue;
            x->psc[p >> 5] &= ~(1u << (p & 31));
            uint32_t off = OP_PORT + 0x10u * (uint32_t)(p - 1);
            uint32_t v = r32(x->op, off);
            w32(x->op, off, (v & PS_KEEP) | (v & PS_CHG));
            if (!(v & PS_CCS)) {
                if (x->port_dev[p]) {
                    kprintf("xHCI %s: port %d: device unplugged\n", x->name, p);
                    usb_remove_port(x, p);
                    x->port_dev[p] = 0;
                }
                continue;
            }
            if (x->port_dev[p] && (!(v & (1u << 17)) || timer_ticks() - x->port_ts[p] < 3000))
                continue;           /* a change on a port we own (link state, or a connect change caused by our own reset) */
            if (x->port_dev[p]) {
                kprintf("xHCI %s: port %d: device replaced\n", x->name, p);
                usb_remove_port(x, p);
                x->port_dev[p] = 0;
            }
            kprintf("xHCI %s: port %d: device plugged (portsc %08x)\n", x->name, p, v);
            mdelay(100);                                    /* debounce */
            if (r32(x->op, off) & PS_CCS)
                xhci_enumerate_port(x, p);
        }
        /* interrupt endpoints that stopped after an error */
        for (int sl = 1; sl <= MAXSLOTS; sl++) {
            struct xslot *s = &x->slot[sl];
            if (!s->used)
                continue;
            for (int e = 2; e < 32; e++) {
                struct xep *ep = &s->ep[e];
                if (!ep->open || !ep->hid || !ep->err)
                    continue;
                kprintf("xHCI %s: slot %d ep %d interrupt transfer failed (cc %u)\n", x->name, sl, e, ep->err);
                ep->err = 0;
                if (s->dev && s->dev->gone)
                    continue;
                if (++ep->retries > 5) {
                    kprintf("xHCI %s: slot %d ep %d gave up after repeated errors\n", x->name, sl, e);
                    continue;
                }
                lock(x);
                ep_recover(x, sl, ep);
                int_requeue(x, s, ep, sl);
                unlock(x);
            }
        }
    }
}

/* ---- controller setup ---- */

static void bios_handoff(struct xhci *x, uint32_t xecp)
{
    for (int guard = 0; xecp && guard < 64; guard++) {
        uint32_t off = xecp * 4;
        uint32_t v = r32(x->cap, off);
        if ((v & 0xFF) == 1) {                              /* USB Legacy Support */
            if (v & (1u << 16)) {
                kprintf("xHCI %s: firmware owns the controller, asking for it\n", x->name);
                w32(x->cap, off, v | (1u << 24));
                if (!wait32(x->cap, off, 1u << 16, 0, 1000000))
                    kprintf("xHCI %s: firmware did not let go within 1 s, taking over anyway\n", x->name);
                else
                    kprintf("xHCI %s: firmware handed the controller over\n", x->name);
            }
            uint32_t c = r32(x->cap, off + 4);
            c &= ~((7u << 1) | (0xFFu << 5) | (7u << 17));     /* no SMIs from this controller any more */
            c |= 7u << 29;                                      /* acknowledge pending ones */
            w32(x->cap, off + 4, c);
            w32(x->cap, off, r32(x->cap, off) | (1u << 24));
        } else if ((v & 0xFF) == 2) {                       /* Supported Protocol */
            uint32_t d2 = r32(x->cap, off + 8);
            int first = (int)(d2 & 0xFF), cnt = (int)((d2 >> 8) & 0xFF);
            int major = (int)(v >> 24);
            for (int p = first; p < first + cnt && p < 256; p++)
                x->pmajor[p] = (uint8_t)major;
            kprintf("xHCI %s: ports %d-%d are USB %d.%02x\n", x->name, first, first + cnt - 1, major,
                    (v >> 16) & 0xFF);
        }
        uint32_t nx = (v >> 8) & 0xFF;
        if (!nx)
            break;
        xecp += nx;
    }
}

static bool hc_setup(struct xhci *x)
{
    uint64_t bar = pci_bar(&x->pci, 0);
    if (!bar || (bar & 1)) {
        kprintf("xHCI %s: BAR0 is not memory (%lx)\n", x->name, (unsigned long)bar);
        return false;
    }
    uint64_t barsz = pci_bar_size(&x->pci, 0);
    if (barsz < 0x1000 || barsz > 0x100000) {
        kprintf("xHCI %s: BAR0 size %lx looks wrong, using 64 KiB\n", x->name, (unsigned long)barsz);
        barsz = 0x10000;
    }
    x->cap = mmio_map(bar, barsz);
    if (!x->cap) {
        kprintf("xHCI %s: cannot map BAR0 at %lx\n", x->name, (unsigned long)bar);
        return false;
    }
    kprintf("xHCI %s: BAR0 %lx, %lu KiB\n", x->name, (unsigned long)bar, (unsigned long)(barsz >> 10));
    pci_enable_dma(&x->pci);
    uint32_t cl = r32(x->cap, 0);
    uint32_t hcs1 = r32(x->cap, CAP_HCSP1), hcs2 = r32(x->cap, CAP_HCSP2), hcc = r32(x->cap, CAP_HCC1);
    if (cl == 0xFFFFFFFF || (cl & 0xFF) < 0x20) {
        kprintf("xHCI %s: registers read back %08x, giving up\n", x->name, cl);
        return false;
    }
    uint32_t dboff = r32(x->cap, CAP_DBOFF) & ~3u, rtsoff = r32(x->cap, CAP_RTSOFF) & ~0x1Fu;
    uint64_t opend = (cl & 0xFF) + 0x400 + 0x10ull * (hcs1 >> 24);
    uint64_t dbend = dboff + 4ull * ((hcs1 & 0xFF) + 1);
    kprintf("xHCI %s: caplength %x, runtime at %x, doorbells at %x\n", x->name, cl & 0xFF, rtsoff, dboff);
    /* Every register we touch must lie inside the mapping: a bad offset is a log line, not a panic. */
    if (opend > barsz || (uint64_t)rtsoff + 0x40 > barsz || dbend > barsz) {
        kprintf("xHCI %s: registers reach past the %lu KiB BAR, skipping this controller\n",
                x->name, (unsigned long)(barsz >> 10));
        return false;
    }
    x->op = x->cap + (cl & 0xFF);
    x->db = x->cap + dboff;
    x->rt = x->cap + rtsoff;
    x->csz = (hcc & (1u << 2)) ? 64 : 32;
    x->ac64 = hcc & 1;
    x->nports = (int)(hcs1 >> 24);
    x->maxslots = (int)(hcs1 & 0xFF);
    int nscratch = (int)(((hcs2 >> 21) & 0x1F) << 5 | ((hcs2 >> 27) & 0x1F));
    kprintf("xHCI %s: version %x.%02x, %d ports, %d slots, %s contexts, %s addressing, %d scratchpad pages\n",
            x->name, (cl >> 24) & 0xFF, (cl >> 16) & 0xFF, x->nports, x->maxslots, x->csz == 64 ? "64 byte" : "32 byte",
            x->ac64 ? "64 bit" : "32 bit", nscratch);
    if (x->nports > 255)
        x->nports = 255;

    /* Intel Panther Point can route its ports to xHCI instead of EHCI (XUSB2PR / USB3_PSSEN at PCI
     * config 0xD0 / 0xD8). We deliberately do not: EHCI is already running the boot stick on those
     * ports, and switching would unplug it. Comet Lake has no EHCI and these registers are unused. */
    if (x->pci.vendor == 0x8086)
        kprintf("xHCI %s: Intel controller, XUSB2PR %08x USB3_PSSEN %08x left as the firmware set them\n", x->name,
                pci_read32(&x->pci, 0xD0), pci_read32(&x->pci, 0xD8));
    bios_handoff(x, hcc >> 16);

    /* halt, reset */
    uint32_t cmd = r32(x->op, OP_CMD);
    if (!(r32(x->op, OP_STS) & STS_HCH)) {
        w32(x->op, OP_CMD, cmd & ~CMD_RUN);
        if (!wait32(x->op, OP_STS, STS_HCH, STS_HCH, 100000)) {
            kprintf("xHCI %s: controller does not halt (usbsts %08x)\n", x->name, r32(x->op, OP_STS));
            return false;
        }
    }
    w32(x->op, OP_CMD, CMD_RESET);
    if (!wait32(x->op, OP_CMD, CMD_RESET, 0, 1000000) || !wait32(x->op, OP_STS, STS_CNR, 0, 1000000)) {
        kprintf("xHCI %s: reset did not complete (usbcmd %08x usbsts %08x)\n", x->name, r32(x->op, OP_CMD),
                r32(x->op, OP_STS));
        return false;
    }
    if (!(r32(x->op, OP_PGSZ) & 1)) {
        kprintf("xHCI %s: 4 KiB pages not supported (pagesize %08x)\n", x->name, r32(x->op, OP_PGSZ));
        return false;
    }

    int en = MIN(x->maxslots, MAXSLOTS);
    w32(x->op, OP_CONFIG, (uint32_t)en);
    x->dcbaa = page_alloc(&x->dcbaa_phys);
    x->inctx = page_alloc(&x->inctx_phys);
    x->dma = page_alloc(&x->dma_phys);
    x->evr = page_alloc(&x->evr_phys);
    uint64_t erst_phys = 0;
    uint64_t *erst = page_alloc(&erst_phys);
    if (!x->dcbaa || !x->inctx || !x->dma || !x->evr || !erst || !ring_init(&x->cmdr)) {
        kprintf("xHCI %s: out of memory for the controller structures\n", x->name);
        return false;
    }
    if (nscratch) {
        if (nscratch > 512) {
            kprintf("xHCI %s: %d scratchpad pages is too many\n", x->name, nscratch);
            return false;
        }
        uint64_t arr_phys;
        uint64_t *arr = page_alloc(&arr_phys);
        if (!arr) {
            kprintf("xHCI %s: out of memory for the scratchpad\n", x->name);
            return false;
        }
        for (int i = 0; i < nscratch; i++) {
            uint64_t pg = dma_alloc_page();
            if (!pg) {
                kprintf("xHCI %s: out of memory for scratchpad page %d\n", x->name, i);
                return false;
            }
            arr[i] = pg;
        }
        x->dcbaa[0] = arr_phys;
    }
    w64(x->op, OP_DCBAAP, x->dcbaa_phys);
    w64(x->op, OP_CRCR, x->cmdr.phys | 1);
    erst[0] = x->evr_phys;
    erst[1] = RING_N;
    x->ev_deq = 0;
    x->ev_cycle = 1;
    w32(x->rt, 0x28, 1);                                    /* ERSTSZ */
    w64(x->rt, 0x38, x->evr_phys);                          /* ERDP */
    w64(x->rt, 0x30, erst_phys);                            /* ERSTBA: last, it arms the ring */
    w32(x->rt, 0x20, 3);                                    /* IMAN: clear pending, interrupts stay off */
    w32(x->op, OP_STS, r32(x->op, OP_STS));

    w32(x->op, OP_CMD, CMD_RUN);
    if (!wait32(x->op, OP_STS, STS_HCH, 0, 100000)) {
        kprintf("xHCI %s: controller does not start (usbsts %08x)\n", x->name, r32(x->op, OP_STS));
        return false;
    }
    x->running = true;
    return true;
}

static void hc_scan_ports(struct xhci *x)
{
    int nconn = 0;
    for (int p = 1; p <= x->nports; p++) {
        uint32_t off = OP_PORT + 0x10u * (uint32_t)(p - 1);
        uint32_t v = r32(x->op, off);
        if (!(v & PS_PP)) {
            w32(x->op, off, (v & PS_KEEP) | PS_PP);
            v = r32(x->op, off);
        }
    }
    mdelay(120);                                            /* power good, devices connect and USB 3 links start training */
    for (int p = 1; p <= x->nports; p++) {
        uint32_t off = OP_PORT + 0x10u * (uint32_t)(p - 1);
        uint32_t v = r32(x->op, off);
        w32(x->op, off, (v & PS_KEEP) | (v & PS_CHG));
        if (v & PS_CCS)
            nconn++;
    }
    kprintf("xHCI %s: %d device%s connected at start\n", x->name, nconn, nconn == 1 ? "" : "s");
    for (int p = 1; p <= x->nports; p++) {
        uint32_t v = r32(x->op, OP_PORT + 0x10u * (uint32_t)(p - 1));
        if (v & PS_CCS)
            xhci_enumerate_port(x, p);
    }
    memset((void *)x->psc, 0, sizeof x->psc);               /* the scan above covered anything that changed */
}

void xhci_init_all(void)
{
    struct pci_dev found[MAX_XHC];
    int n = pci_find_class(0x0C, 0x03, 0x30, found, MAX_XHC);
    if (n == 0) {
        kprintf("USB: no xHCI (USB 3) controller found\n");
        return;
    }
    for (int i = 0; i < n && nxhc < MAX_XHC; i++) {
        struct xhci *x = &xhcs[nxhc];
        memset(x, 0, sizeof *x);
        x->pci = found[i];
        ksnprintf(x->name, sizeof x->name, "xhci %02x:%02x.%x", found[i].bus, found[i].slot, found[i].func);
        pci_claim(&found[i], "xhci");
        kprintf("xHCI %s: %04x:%04x, class 0c0330\n", x->name, found[i].vendor, found[i].device);
        nxhc++;                                             /* counted first: usb.c looks controllers up by pointer */
        if (!hc_setup(x)) {
            x->dead = true;
            x->running = false;
            boot_warn("USB: xHCI controller %02x:%02x.%x did not start", found[i].bus, found[i].slot, found[i].func);
            continue;
        }
        boot_ok("USB: xHCI controller %02x:%02x.%x, %d ports", found[i].bus, found[i].slot, found[i].func, x->nports);
        hc_scan_ports(x);
    }
}
