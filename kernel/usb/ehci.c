/* EHCI (USB 2.0) host controller driver. Polling only, asynchronous schedule
 * only: enough for control and bulk transfers to high-speed devices such as
 * USB sticks and the rate-matching hubs inside Intel chipsets. */
#include "usb.h"
#include "pci.h"
#include "hw.h"
#include "mm.h"
#include "lib.h"
#include "arch.h"
#include "smp.h"
#include "multiboot2.h"
#include "sched.h"

#define MAX_HC      4
#define NQH         42          /* 96-byte queue heads in one page */

/* operational registers, as 32-bit indices */
#define R_USBCMD      0
#define R_USBSTS      1
#define R_USBINTR     2
#define R_CTRLDSSEG   4
#define R_PERIODIC    5
#define R_ASYNC       6
#define R_CONFIGFLAG  16
#define R_PORTSC      17

#define CMD_RUN       (1u << 0)
#define CMD_HCRESET   (1u << 1)
#define CMD_ASE       (1u << 5)
#define STS_HALTED    (1u << 12)

#define PORT_CCS      (1u << 0)
#define PORT_CSC      (1u << 1)
#define PORT_PE       (1u << 2)
#define PORT_PEC      (1u << 3)
#define PORT_OCC      (1u << 5)
#define PORT_RESET    (1u << 8)
#define PORT_LS_MASK  (3u << 10)
#define PORT_LS_K     (1u << 10)
#define PORT_POWER    (1u << 12)
#define PORT_OWNER    (1u << 13)
#define PORT_RWC      (PORT_CSC | PORT_PEC | PORT_OCC)

#define PTR_T         1u
#define PTR_QH        (1u << 1)

#define TOK_ACTIVE    (1u << 7)
#define TOK_HALTED    (1u << 6)
#define TOK_BUFERR    (1u << 5)
#define TOK_BABBLE    (1u << 4)
#define TOK_XACT      (1u << 3)
#define TOK_IOC       (1u << 15)
#define PID_OUT       0u
#define PID_IN        1u
#define PID_SETUP     2u

/* 64-bit capable layout; 32-bit controllers simply ignore the extra dwords. */
struct qtd {
    volatile uint32_t next, alt_next, token;
    volatile uint32_t buf[5];
    volatile uint32_t buf_hi[5];
    uint32_t pad[3];
};

struct qh {
    volatile uint32_t horiz, ep_char, ep_caps, cur;
    volatile uint32_t next, alt_next, token;
    volatile uint32_t buf[5];
    volatile uint32_t buf_hi[5];
    uint32_t pad[7];
};

_Static_assert(sizeof(struct qtd) == 64, "qtd must be 64 bytes");
_Static_assert(sizeof(struct qh) == 96, "qh must be 96 bytes");

struct usb_ep {
    struct ehci *hc;
    struct qh *qh;
};

struct ehci {
    struct pci_dev pci;
    volatile uint8_t *cap;
    volatile uint32_t *op;
    int nports;
    struct qh *qhs;
    uint32_t qhs_phys;
    int qh_used;
    struct usb_ep eps[NQH];
    struct qtd *qtds;
    uint32_t qtds_phys;
    uint8_t *dma;
    uint32_t dma_phys;
    struct usb_ep *ep_default;
    uint8_t next_addr;
    char name[16];
    bool dead;
    /* WP-270: recovery. A timed-out transfer stops the controller and sets need_recover; the class driver then calls
     * ehci_recover(), which resets the controller and replays the enumeration. The give-up policy (3 recoveries within
     * 60 s) lives in the storage driver, per device. */
    bool need_recover;
    uint32_t timeouts, halts, recoveries, tmo_mult;
    uint64_t hang_until;                        /* fault injection: the device answers nothing until then */
};

/* WP-270: fault injection for the recovery tests. Kernel options:
 *   usbfault=N        the Nth bulk transfer never starts (its qTD chain is not linked)
 *   usbfault=every:N  every Nth bulk transfer never starts
 *   usbhang=S         at the fault the device stops answering for S seconds instead (without usbfault: the 25th transfer)
 *   usbbkl            poll bulk transfers WITHOUT the Big Kernel Lock (the WP-247 behaviour; off by default since WP-270)
 * ehci_inject_next() arms the next bulk transfer from the self-test. */
static int inj_n, inj_every, inj_count, inj_next, inj_hang_s;
static bool inj_parsed, opt_bkl_drop;

static int parse_num(const char *p)
{
    int n = 0;
    while (*p >= '0' && *p <= '9')
        n = n * 10 + (*p++ - '0');
    return n;
}

static void inj_parse(void)
{
    char v[24];
    inj_parsed = true;
    opt_bkl_drop = cmdline_has("usbbkl");
    if (cmdline_get("usbhang", v, sizeof v))
        inj_hang_s = parse_num(v);
    if (cmdline_get("usbfault", v, sizeof v)) {
        if (!strncmp(v, "every:", 6))
            inj_every = parse_num(v + 6);
        else
            inj_n = parse_num(v);
    }
    if (inj_hang_s && !inj_n && !inj_every)
        inj_n = 25;
}

static bool inj_hit(void)
{
    if (!inj_parsed)
        inj_parse();
    inj_count++;
    if (inj_next) {
        inj_next = 0;
        return true;
    }
    return (inj_n && inj_count == inj_n) || (inj_every && inj_count % inj_every == 0);
}

void ehci_inject_next(void)
{
    inj_next = 1;
}

static void hc_delay(uint32_t ms)
{
    mdelay(ms);
}

static struct ehci hcs[MAX_HC];
static int nhc;

static uint32_t qh_phys(struct ehci *h, struct qh *q)
{
    return h->qhs_phys + (uint32_t)((uint8_t *)q - (uint8_t *)h->qhs);
}

static uint32_t qtd_phys(struct ehci *h, struct qtd *t)
{
    return h->qtds_phys + (uint32_t)((uint8_t *)t - (uint8_t *)h->qtds);
}

static bool wait_reg(volatile uint32_t *reg, uint32_t mask, uint32_t want, uint64_t timeout_us)
{
    uint64_t end = tsc_now_us() + timeout_us;
    while ((*reg & mask) != want) {
        if (tsc_now_us() > end)
            return false;
        cpu_relax();
    }
    return true;
}

/* Take the controller away from the BIOS (which drives it for USB boot). */
static void bios_handoff(struct ehci *h)
{
    uint32_t hcc = *(volatile uint32_t *)(h->cap + 8);
    uint8_t eecp = (uint8_t)(hcc >> 8);
    for (int guard = 0; eecp >= 0x40 && guard < 16; guard++) {
        uint32_t v = pci_read32(&h->pci, eecp);
        if ((v & 0xFF) == 1) {                          /* USBLEGSUP */
            if (v & (1u << 16)) {
                pci_write8(&h->pci, (uint8_t)(eecp + 3), 1);
                uint64_t end = tsc_now_us() + 1000000;
                while ((pci_read32(&h->pci, eecp) & (1u << 16)) && tsc_now_us() < end)
                    mdelay(1);
                if (pci_read32(&h->pci, eecp) & (1u << 16))
                    pci_write8(&h->pci, (uint8_t)(eecp + 2), 0);   /* the BIOS did not answer: take it */
            }
            pci_write32(&h->pci, (uint8_t)(eecp + 4), 0);         /* no more legacy SMIs */
        }
        eecp = (uint8_t)(v >> 8);
    }
}

struct usb_ep *ehci_ep_open(struct ehci *h, uint8_t addr, uint8_t num, uint16_t mps, bool control)
{
    if (h->qh_used >= NQH)
        return NULL;
    int i = h->qh_used++;
    struct qh *q = &h->qhs[i];
    memset((void *)q, 0, sizeof *q);
    q->ep_char = (uint32_t)addr | ((uint32_t)(num & 0xF) << 8) | (2u << 12) |
                 (control ? (1u << 14) : 0) | ((uint32_t)mps << 16);
    q->ep_caps = 1u << 30;
    q->next = PTR_T;
    q->alt_next = PTR_T;
    q->token = 0;
    struct qh *head = &h->qhs[0];
    q->horiz = head->horiz;
    __sync_synchronize();
    head->horiz = qh_phys(h, q) | PTR_QH;
    __sync_synchronize();
    h->eps[i].hc = h;
    h->eps[i].qh = q;
    return &h->eps[i];
}

struct usb_ep *ehci_default_ep(struct ehci *h)
{
    return h->ep_default;
}

const char *ehci_name(struct ehci *h)
{
    return h->name;
}

uint8_t ehci_next_address(struct ehci *h)
{
    return h->next_addr < 127 ? h->next_addr++ : 0;
}

void ehci_ep_reset_toggle(struct usb_ep *ep)
{
    ep->qh->token &= ~(1u << 31);
}

static void td_fill(struct ehci *h, struct qtd *t, struct qtd *next, uint32_t pid, uint32_t toggle,
                    uint32_t phys, size_t len, bool ioc)
{
    memset((void *)t, 0, sizeof *t);
    t->next = next ? qtd_phys(h, next) : PTR_T;
    t->alt_next = PTR_T;
    t->buf[0] = phys;
    for (int i = 1; i < 5; i++)
        t->buf[i] = (phys & ~0xFFFu) + (uint32_t)i * 0x1000u;
    __sync_synchronize();
    t->token = (toggle << 31) | ((uint32_t)len << 16) | (ioc ? TOK_IOC : 0) | (3u << 10) |
               (pid << 8) | TOK_ACTIVE;
}

/* Decodes a qTD / overlay token for the failure dump. */
static void tok_text(char *b, size_t n, uint32_t t)
{
    ksnprintf(b, n, "%08x[%s%s%s%s%s%s%s pid %u cerr %u left %u dt %u]", t, (t & TOK_ACTIVE) ? "ACTIVE " : "",
              (t & TOK_HALTED) ? "HALT " : "", (t & TOK_BUFERR) ? "BUFERR " : "", (t & TOK_BABBLE) ? "BABBLE " : "",
              (t & TOK_XACT) ? "XACT " : "", (t & 4) ? "MISSED " : "", (t & 2) ? "SPLIT " : "", (t >> 8) & 3,
              (t >> 10) & 3, (t >> 16) & 0x7FFF, t >> 31);
}

/* WP-270: everything needed to understand the FIRST failures. The first three dumps are kept in a ring that /proc/usbstat
 * prints, so later spam in the kernel log cannot push them out. */
#define NDUMP  3
#define DUMPSZ 1500
static char dump_ring[NDUMP][DUMPSZ];
static int ndump;
char usb_last_error[100];
uint32_t usb_fail_total;

#define ADD(...) do { if (w < (int)sizeof b - 1) { w += ksnprintf(b + w, sizeof b - (size_t)w, __VA_ARGS__); \
                                                     if (w > (int)sizeof b - 1) w = (int)sizeof b - 1; } } while (0)

static void xfer_diag(struct ehci *h, struct usb_ep *ep, struct qtd *first, struct qtd *last, const char *what,
                      uint64_t waited_us, bool bkl_was_dropped)
{
    struct qh *q = ep->qh;
    char b[DUMPSZ], t[112];
    int w = 0;
    uint32_t n = ++usb_fail_total;
    ksnprintf(usb_last_error, sizeof usb_last_error, "%s: %s after %lu ms (op %02x lba %lu len %u, %s phase)", h->name, what,
              (unsigned long)(waited_us / 1000), usb_cmdctx.op, (unsigned long)usb_cmdctx.lba, usb_cmdctx.len,
              usb_cmdctx.phase ? usb_cmdctx.phase : "-");
    if (n > NDUMP) {
        kprintf("USB: failure %u: %s\n", n, usb_last_error);
        return;
    }
    ADD("USB failure #%u: %s: %s after %lu ms on CPU %d, BKL %s\n", n, h->name, what, (unsigned long)(waited_us / 1000),
        this_cpu()->id, bkl_was_dropped ? "dropped while polling" : "held");
    ADD("  SCSI op %02x lba %lu len %u, BOT phase %s\n", usb_cmdctx.op, (unsigned long)usb_cmdctx.lba, usb_cmdctx.len,
        usb_cmdctx.phase ? usb_cmdctx.phase : "-");
    ADD("  USBCMD %08x USBSTS %08x FRINDEX %08x PORTSC", h->op[R_USBCMD], h->op[R_USBSTS], h->op[3]);
    for (int i = 0; i < h->nports && i < 8; i++)
        ADD(" %d:%08x", i + 1, h->op[R_PORTSC + i]);
    ADD("\n");
    tok_text(t, sizeof t, q->token);
    ADD("  qh ch=%08x caps=%08x cur=%08x next=%08x alt=%08x token %s\n", q->ep_char, q->ep_caps, q->cur, q->next,
        q->alt_next, t);
    int shown = 0;
    for (struct qtd *x = first; x <= last && shown < 6; x++, shown++) {
        tok_text(t, sizeof t, x->token);
        ADD("  qtd %ld next=%08x alt=%08x token %s\n", (long)(x - first), x->next, x->alt_next, t);
    }
    ADD("  counters: %u timeouts, %u halts, %u recoveries\n", h->timeouts, h->halts, h->recoveries);
    memcpy(dump_ring[ndump++], b, (size_t)w + 1);
    for (char *p = b; *p;) {
        char *e = p;
        while (*e && *e != '\n')
            e++;
        char c = *e;
        *e = 0;
        kprintf("%s\n", p);
        *e = c;
        p = c ? e + 1 : e;
    }
}

int ehci_dump_text(char *buf, size_t cap)
{
    size_t w = 0;
    for (int i = 0; i < ndump && w + 1 < cap; i++)
        w += (size_t)ksnprintf(buf + w, cap - w, "%s", dump_ring[i]);
    return (int)w;
}

/* Runs the qTD chain first..last (consecutive in the qTD page) on an endpoint. The BKL stays held (see run_bulk). */
static int run(struct usb_ep *ep, struct qtd *first, struct qtd *last, uint64_t timeout_us)
{
    struct ehci *h = ep->hc;
    struct qh *q = ep->qh;
    if (h->dead || h->need_recover)
        return USB_ERROR;
    q->alt_next = PTR_T;
    q->next = qtd_phys(h, first);
    __sync_synchronize();
    q->token &= (1u << 31);                     /* keep the toggle, clear any halt */
    __sync_synchronize();

    uint64_t t0 = tsc_now_us(), end = t0 + timeout_us;
    int res = 0;
    for (;;) {
        __sync_synchronize();
        for (struct qtd *t = first; t <= last; t++) {
            uint32_t tok = t->token;
            if (tok & TOK_HALTED) {
                q->next = PTR_T;
                res = (tok & (TOK_BABBLE | TOK_XACT | TOK_BUFERR)) ? USB_ERROR : USB_STALL;
                break;
            }
        }
        if (res)
            break;
        if (!(last->token & TOK_ACTIVE)) {
            res = USB_OK;
            break;
        }
        if (tsc_now_us() > end) {
            h->op[R_USBCMD] &= ~CMD_RUN;        /* stop it so it cannot touch the buffers any more */
            wait_reg(&h->op[R_USBSTS], STS_HALTED, STS_HALTED, 20000);
            res = USB_TIMEOUT;
            break;
        }
        cpu_relax();
        tlb_flush_if_pending();
    }
    if (res == USB_TIMEOUT) {
        h->timeouts++;
        h->need_recover = true;
        xfer_diag(h, ep, first, last, "control transfer timed out", tsc_now_us() - t0, false);
    } else if (res == USB_ERROR) {
        h->halts++;
        xfer_diag(h, ep, first, last, "control transfer failed", tsc_now_us() - t0, false);
    }
    return res;
}

int ehci_control(struct usb_dev *d, uint8_t reqtype, uint8_t req, uint16_t value, uint16_t index,
                 void *data, uint16_t len)
{
    struct ehci *h = d->hc;
    if (len > 2048)
        return USB_ERROR;
    bool in = reqtype & 0x80;
    uint8_t *setup = h->dma;
    setup[0] = reqtype;
    setup[1] = req;
    setup[2] = (uint8_t)value;
    setup[3] = (uint8_t)(value >> 8);
    setup[4] = (uint8_t)index;
    setup[5] = (uint8_t)(index >> 8);
    setup[6] = (uint8_t)len;
    setup[7] = (uint8_t)(len >> 8);
    uint8_t *buf = h->dma + 1024;
    uint32_t buf_phys = h->dma_phys + 1024;
    if (!in && len)
        memcpy(buf, data, len);

    struct qtd *s = &h->qtds[0], *dt = &h->qtds[1], *st = &h->qtds[2];
    td_fill(h, st, NULL, (in && len) ? PID_OUT : PID_IN, 1, buf_phys, 0, true);
    if (len) {
        td_fill(h, dt, st, in ? PID_IN : PID_OUT, 1, buf_phys, len, false);
        dt->alt_next = qtd_phys(h, st);         /* a short IN goes straight to the status stage */
    }
    td_fill(h, s, len ? dt : st, PID_SETUP, 0, h->dma_phys, 8, false);

    int r = run(d->ep0, s, st, 3000000);
    if (r != USB_OK)
        return r;
    int got = 0;
    if (len)
        got = (int)len - (int)((dt->token >> 16) & 0x7FFF);
    if (in && got > 0)
        memcpy(data, buf, (size_t)got);
    return got;
}

/* WP-226: a bulk transfer of up to ~1 MiB over any list of 4 KiB pages as a chain of qTDs (five
 * page pointers = 20 KiB each). `pages` holds physical page addresses (below 4 GiB); the data
 * starts `offset` bytes into pages[0]. Completion is the queue head going idle, which also covers
 * a short packet (the controller then skips the rest of the chain). Returns the bytes moved. */
#define BULK_FIRST_QTD 8
#define BULK_MAX_QTDS  (64 - BULK_FIRST_QTD)

/* The qTD write-back lands after the queue head overlay already looks idle (spec 4.10.3): the chain is only settled
 * when no qTD is still marked active, except the ones behind a short packet, which the controller skipped on purpose. */
static bool chain_settled(struct qtd *first, struct qtd *last)
{
    bool short_seen = false;
    for (struct qtd *t = first; t <= last; t++) {
        uint32_t tk = t->token;
        if (tk & TOK_ACTIVE)
            return short_seen;
        if ((tk >> 16) & 0x7FFF)
            short_seen = true;
    }
    return true;
}

static int run_bulk(struct usb_ep *ep, struct qtd *first, struct qtd *last, uint64_t timeout_us)
{
    struct ehci *h = ep->hc;
    struct qh *q = ep->qh;
    if (h->dead || h->need_recover)
        return USB_ERROR;
    uint64_t t0 = tsc_now_us();
    uint64_t defer_until = 0;                   /* fault injection: link the chain only at this time (0 = at once) */
    bool never = false;
    if (inj_hit()) {
        if (inj_hang_s)
            h->hang_until = t0 + (uint64_t)inj_hang_s * 1000000;
        else
            never = true;                       /* the chain never starts */
    }
    if (h->hang_until && t0 < h->hang_until)
        defer_until = h->hang_until;
    uint64_t end = t0 + timeout_us * (h->tmo_mult ? h->tmo_mult : 1);
    if (never)
        end = t0 + 1500000;                     /* injected faults do not need the full production timeout */
    bool linked = !never && !defer_until;
    q->alt_next = PTR_T;
    q->next = linked ? qtd_phys(h, first) : PTR_T;
    __sync_synchronize();
    q->token &= (1u << 31);                     /* keep the toggle, clear any halt */
    __sync_synchronize();

    /* WP-270: the wait holds the Big Kernel Lock by default (as before WP-247); the BKL watchdog is told the wait is
     * legitimate. `usbbkl` restores the WP-247 lock-free poll for comparison. */
    uint32_t depth = opt_bkl_drop ? bkl_drop() : 0;
    if (!opt_bkl_drop)
        bkl_watch_hold(1);
    uint32_t tok = 0;
    int state = 0;                              /* 0 running, 1 halted, 2 done, 3 timed out */
    for (;;) {
        __sync_synchronize();
        tok = q->token;
        if (tok & TOK_HALTED) {
            state = 1;
            break;
        }
        if (!(tok & TOK_ACTIVE) && (q->next & PTR_T) && !(first->token & TOK_ACTIVE)) {
            state = 2;                          /* idle: the chain is done, or ended on a short packet */
            break;
        }
        uint64_t now = tsc_now_us();
        if (!linked && !never && now >= defer_until) {
            linked = true;
            q->next = qtd_phys(h, first);
            __sync_synchronize();
        }
        if (now > end) {
            h->op[R_USBCMD] &= ~CMD_RUN;        /* never finishes: stop the controller so it cannot DMA into the buffers */
            wait_reg(&h->op[R_USBSTS], STS_HALTED, STS_HALTED, 20000);
            state = 3;
            break;
        }
        cpu_relax();
        tlb_flush_if_pending();
        irq_window();                           /* WP-242: keep the compositor and input alive during bulk reads */
    }
    if (state == 2) {
        uint64_t sx = tsc_now_us() + 500;
        while (!chain_settled(first, last) && tsc_now_us() < sx)
            cpu_relax();
    }
    if (opt_bkl_drop)
        bkl_retake(depth);
    else
        bkl_watch_hold(-1);
    uint64_t waited = tsc_now_us() - t0;
    if (state == 1) {
        bool err = tok & (TOK_BABBLE | TOK_XACT | TOK_BUFERR);
        q->next = PTR_T;
        if (err) {
            h->halts++;
            xfer_diag(h, ep, first, last, "bulk transfer halted", waited, depth != 0);
        }
        return err ? USB_ERROR : USB_STALL;
    }
    if (state == 2) {
        h->tmo_mult = 1;
        return USB_OK;
    }
    h->timeouts++;
    h->need_recover = true;
    h->tmo_mult = h->tmo_mult >= 2 ? 4 : 2;     /* a device that stalled once gets a longer leash on the retry */
    xfer_diag(h, ep, first, last, "bulk transfer timed out", waited, depth != 0);
    return USB_TIMEOUT;
}

int ehci_bulk(struct usb_ep *ep, bool in, const uint64_t *pages, size_t offset, size_t len)
{
    struct ehci *h = ep->hc;
    if (!len || offset >= PAGE_SIZE)
        return USB_ERROR;
    size_t done = 0, pg = 0, off = offset;
    uint32_t lens[BULK_MAX_QTDS];
    int nq = 0;
    struct qtd *dummy = &h->qtds[BULK_FIRST_QTD - 1];
    memset((void *)dummy, 0, sizeof *dummy);
    dummy->next = PTR_T;
    dummy->alt_next = PTR_T;
    while (done < len) {
        if (nq >= BULK_MAX_QTDS)
            return USB_ERROR;
        struct qtd *t = &h->qtds[BULK_FIRST_QTD + nq];
        size_t n = MIN(5 * PAGE_SIZE - off, len - done);
        size_t np = (off + n + PAGE_SIZE - 1) / PAGE_SIZE;
        bool last = done + n == len;
        memset((void *)t, 0, sizeof *t);
        t->alt_next = qtd_phys(h, dummy);       /* a short packet ends the transfer instead of feeding the next qTD */
        t->next = last ? PTR_T : qtd_phys(h, t + 1);
        for (size_t i = 0; i < np; i++) {
            if (pages[pg + i] >= 0x100000000ULL)
                return USB_ERROR;
            t->buf[i] = (uint32_t)pages[pg + i] + (i == 0 ? (uint32_t)off : 0);
        }
        t->token = ((uint32_t)n << 16) | (last ? TOK_IOC : 0) | (3u << 10) | ((in ? PID_IN : PID_OUT) << 8);
        lens[nq++] = (uint32_t)n;
        done += n;
        pg += 5;
        off = 0;
    }
    struct qtd *first = &h->qtds[BULK_FIRST_QTD], *lastq = &h->qtds[BULK_FIRST_QTD + nq - 1];
    __sync_synchronize();
    for (struct qtd *t = first; t <= lastq; t++)
        t->token |= TOK_ACTIVE;
    uint64_t timeout = 5000000 + (uint64_t)(len >> 10) * 5000;
    int r = run_bulk(ep, first, lastq, timeout);
    if (r != USB_OK)
        return r;
    size_t moved = 0;
    for (int i = 0; i < nq; i++) {
        uint32_t tok = first[i].token;
        if (tok & TOK_ACTIVE)
            break;                              /* skipped after a short packet */
        uint32_t rem = (tok >> 16) & 0x7FFF;
        moved += lens[i] - rem;
        if (rem)
            break;
    }
    return (int)moved;
}

/* Resets a root port; true if a high-speed device is now enabled on it. */
static bool reset_root_port(struct ehci *h, int i)
{
    volatile uint32_t *p = &h->op[R_PORTSC + i];
    uint32_t v = *p;
    if (!(v & PORT_CCS))
        return false;
    if ((v & PORT_LS_MASK) == PORT_LS_K) {      /* low-speed: belongs to a companion controller */
        *p = (v & ~PORT_RWC) | PORT_OWNER;
        return false;
    }
    *p = (v & ~(PORT_RWC | PORT_PE)) | PORT_RESET;
    mdelay(50);
    *p = *p & ~(PORT_RWC | PORT_RESET);
    wait_reg(p, PORT_RESET, 0, 5000);
    mdelay(5);
    v = *p;
    if (!(v & PORT_PE)) {                       /* full-speed: companion controller */
        *p = (v & ~PORT_RWC) | PORT_OWNER;
        return false;
    }
    *p = v;                                     /* writing the change bits back clears them */
    return true;
}

bool ehci_reset_port(struct ehci *h, int i)
{
    return i >= 0 && i < h->nports && reset_root_port(h, i);
}

/* Programs the registers and starts the schedule (used at boot and after a controller reset). */
static bool hc_start(struct ehci *h)
{
    uint32_t hcs = *(volatile uint32_t *)(h->cap + 4);
    uint32_t hcc = *(volatile uint32_t *)(h->cap + 8);
    h->op[R_USBINTR] = 0;
    if (hcc & 1)
        h->op[R_CTRLDSSEG] = 0;
    h->op[R_PERIODIC] = 0;
    h->op[R_ASYNC] = qh_phys(h, &h->qhs[0]);
    h->op[R_USBCMD] = (8u << 16) | CMD_ASE | CMD_RUN;
    if (!wait_reg(&h->op[R_USBSTS], STS_HALTED, 0, 20000))
        return false;
    h->op[R_CONFIGFLAG] = 1;                    /* route every port to this controller */
    hc_delay(5);
    if (hcs & (1u << 4)) {
        for (int i = 0; i < h->nports; i++)
            h->op[R_PORTSC + i] = (h->op[R_PORTSC + i] & ~PORT_RWC) | PORT_POWER;
        hc_delay(20);
    }
    return true;
}

int usb_ehci_replay(struct ehci *h);

/* WP-252: a transfer timed out (the controller was stopped). Reset the controller, bring the bus back the way the
 * enumeration left it (same addresses, same configuration), so the endpoint handles held by the class drivers stay
 * valid. Called with the BKL by the storage driver, which holds its device lock. False = gave up (3 recoveries in
 * 60 s, or the controller will not restart). */
bool ehci_recover(struct ehci *h)
{
    if (h->dead)
        return false;
    h->recoveries++;
    kprintf("USB: %s: recovery %u (controller reset, bus replay) on CPU %d\n", h->name, h->recoveries, this_cpu()->id);
    bkl_watch_hold(1);
    h->op[R_USBCMD] &= ~CMD_RUN;
    wait_reg(&h->op[R_USBSTS], STS_HALTED, STS_HALTED, 20000);
    h->op[R_USBCMD] |= CMD_HCRESET;
    if (!wait_reg(&h->op[R_USBCMD], CMD_HCRESET, 0, 500000)) {
        h->dead = true;
        bkl_watch_hold(-1);
        kprintf("USB: %s: controller reset did not finish, giving up\n", h->name);
        return false;
    }
    for (int i = 1; i < h->qh_used; i++) {      /* every endpoint starts over: no transfer, no halt, toggle 0 */
        struct qh *q = &h->qhs[i];
        q->next = PTR_T;
        q->alt_next = PTR_T;
        q->token = 0;
        q->cur = 0;
    }
    h->need_recover = false;
    if (!hc_start(h)) {
        h->dead = true;
        bkl_watch_hold(-1);
        kprintf("USB: %s: controller did not restart, giving up\n", h->name);
        return false;
    }
    int n = usb_ehci_replay(h);
    bkl_watch_hold(-1);
    kprintf("USB: %s: recovery done, %d device(s) back\n", h->name, n);
    return !h->need_recover;
}

bool ehci_need_recover(struct ehci *h)
{
    return h->need_recover;
}

void ehci_stats(uint64_t *timeouts, uint64_t *halts, uint64_t *recoveries, int *dead)
{
    *timeouts = *halts = *recoveries = 0;
    *dead = 0;
    for (int i = 0; i < nhc; i++) {
        *timeouts += hcs[i].timeouts;
        *halts += hcs[i].halts;
        *recoveries += hcs[i].recoveries;
        *dead += hcs[i].dead;
    }
}

static bool hc_setup(struct ehci *h)
{
    uint64_t bar = pci_bar(&h->pci, 0);
    if (!bar || (bar & 1) || bar >= 0x100000000ULL)
        return false;
    h->cap = mmio_map(bar, 0x1000);
    if (!h->cap)
        return false;
    h->op = (volatile uint32_t *)(h->cap + h->cap[0]);
    uint32_t hcs = *(volatile uint32_t *)(h->cap + 4);
    uint32_t hcc = *(volatile uint32_t *)(h->cap + 8);
    h->nports = (int)(hcs & 0xF);
    pci_enable_dma(&h->pci);
    bios_handoff(h);

    h->op[R_USBINTR] = 0;
    h->op[R_USBCMD] &= ~CMD_RUN;
    wait_reg(&h->op[R_USBSTS], STS_HALTED, STS_HALTED, 20000);
    h->op[R_USBCMD] |= CMD_HCRESET;
    if (!wait_reg(&h->op[R_USBCMD], CMD_HCRESET, 0, 500000))
        return false;

    uint64_t p1 = dma_alloc_page(), p2 = dma_alloc_page(), p3 = dma_alloc_page();
    if (!p1 || !p2 || !p3)
        return false;
    h->qhs = P2V(p1);
    h->qhs_phys = (uint32_t)p1;
    h->qtds = P2V(p2);
    h->qtds_phys = (uint32_t)p2;
    h->dma = P2V(p3);
    h->dma_phys = (uint32_t)p3;

    /* The async list head: a queue head that points to itself. */
    struct qh *head = &h->qhs[0];
    h->qh_used = 1;
    head->horiz = qh_phys(h, head) | PTR_QH;
    head->ep_char = (1u << 15) | (2u << 12) | (64u << 16);
    head->ep_caps = 1u << 30;
    head->next = PTR_T;
    head->alt_next = PTR_T;
    head->token = TOK_HALTED;

    if (!hc_start(h))
        return false;
    h->next_addr = 1;
    h->ep_default = ehci_ep_open(h, 0, 0, 64, true);
    return h->ep_default != NULL;
}

void ehci_init_all(void)
{
    struct pci_dev found[MAX_HC];
    int n = pci_find_class(0x0C, 0x03, 0x20, found, MAX_HC);
    if (n == 0) {
        boot_warn("USB: no USB 2.0 (EHCI) controller found");
        return;
    }
    for (int i = 0; i < n && nhc < MAX_HC; i++) {
        struct ehci *h = &hcs[nhc];
        memset(h, 0, sizeof *h);
        h->pci = found[i];
        pci_claim(&found[i], "ehci");
        ksnprintf(h->name, sizeof h->name, "ehci@%02x:%02x.%x", found[i].bus, found[i].slot, found[i].func);
        if (!hc_setup(h)) {
            boot_warn("USB: EHCI controller %02x:%02x.%x did not start", found[i].bus, found[i].slot, found[i].func);
            continue;
        }
        nhc++;
        boot_ok("USB: EHCI controller %02x:%02x.%x, %d ports", found[i].bus, found[i].slot,
                found[i].func, h->nports);
        for (int p = 0; p < h->nports; p++) {
            if (reset_root_port(h, p)) {
                mdelay(10);
                usb_enumerate(h, 0, NULL, (uint8_t)(p + 1));
            }
        }
    }
}
