/* USB mass storage: bulk-only transport with SCSI commands (USB sticks).
 *
 * WP-226: reads move up to 120 KiB per READ(10) (the size Linux uses on EHCI), straight into the
 * caller's pages (page cache) when they are DMA-able, otherwise through a bounce buffer. The
 * shared state (bounce pages, command page, qTDs) is guarded by a lock instead of switching
 * interrupts off for the whole transfer, so the timer, audio and input keep running. */
#include "usb.h"
#include "prof.h"
#include "blk.h"
#include "hw.h"
#include "mm.h"
#include "lib.h"
#include "arch.h"
#include "sched.h"
#include "fs.h"
#include "multiboot2.h"
#include <monis/abi.h>

#define MAX_SECTORS   240                       /* 120 KiB per command: 30 pages */
#define MIN_SECTORS   8                         /* the floor of the back-off: one page */
#define BOUNCE_PAGES  (MAX_SECTORS / 8)
#define MAX_MSD 4

struct msd {
    struct usb_dev *dev;
    struct usb_ep *in, *out;
    uint8_t iface, ep_in_addr, ep_out_addr;
    uint32_t tag;
    uint64_t pages[BOUNCE_PAGES];               /* data bounce buffer */
    uint64_t cmd_page;                          /* CBW at 0, CSW at 512, replies at 1024 */
    uint64_t blocks;
    uint32_t block_size;
    uint32_t max_sectors;                       /* current limit per command, halves after errors */
    bool failed;                                /* WP-270: recovery gave up: every command fails at once */
    bool quiet;                                 /* attach / REQUEST SENSE: class reset only, no controller recovery */
    uint64_t rec_t[3];                          /* times of the last three recoveries (us) */
};

struct usb_cmdctx usb_cmdctx;

bool usb_legacy_path;
static struct msd msds[MAX_MSD];
static int nmsd;

/* WP-226: transfer statistics, shown in /proc/usbstat and the boot log. */
static struct {
    uint64_t rbytes, rcmds, wbytes, wcmds, rus, wus, errs, retries, direct_cmds, backoffs, recov, given_up;
} st;

int usb_stat_text(char *buf, size_t cap)
{
    uint64_t eto, eh, erec;
    int edead;
    ehci_stats(&eto, &eh, &erec, &edead);
    uint64_t rkbs = st.rus ? st.rbytes * 1000000 / st.rus / 1024 : 0;       /* KiB per second */
    uint64_t cpm = st.rbytes ? st.rcmds * 1048576 / st.rbytes : 0;
    int w = ksnprintf(buf, cap,
                      "read_bytes:  %lu\nread_cmds:   %lu\nread_us:     %lu\nread_MBps:   %lu.%02lu\n"
                      "read_cmds_per_MiB: %lu\ndirect_dma_cmds: %lu\nwrite_bytes: %lu\nwrite_cmds:  %lu\n"
                      "write_us:    %lu\nerrors:      %lu\nretries:     %lu\nbackoffs:    %lu\n"
                      "timeouts:    %lu\nhalts:       %lu\nrecoveries:  %lu\ngave_up:     %lu\nehci_dead:   %d\n"
                      "failures:    %u\nlast_error:  %s\n",
                      (unsigned long)st.rbytes, (unsigned long)st.rcmds, (unsigned long)st.rus,
                      (unsigned long)(rkbs / 1024), (unsigned long)((rkbs % 1024) * 100 / 1024),
                      (unsigned long)cpm, (unsigned long)st.direct_cmds, (unsigned long)st.wbytes,
                      (unsigned long)st.wcmds, (unsigned long)st.wus, (unsigned long)st.errs,
                      (unsigned long)st.retries, (unsigned long)st.backoffs, (unsigned long)eto, (unsigned long)eh,
                      (unsigned long)st.recov, (unsigned long)st.given_up, edead, usb_fail_total,
                      usb_last_error[0] ? usb_last_error : "-");
    if (w < 0 || (size_t)w >= cap)
        return w;
    w += ehci_dump_text(buf + w, cap - (size_t)w);
    return w;
}

/* The native shell reads /proc/usbstat from the VFS: rewrite it about once a second, and only when something changed. */
void usb_stat_publish(void)
{
    static uint64_t last_us, last_sig;
    static char text[3600];
    uint64_t now = tsc_now_us();
    if (now - last_us < 1000000)
        return;
    last_us = now;
    uint64_t sig = st.rcmds + st.wcmds + st.errs + st.retries + st.recov + usb_fail_total + st.rbytes + st.wbytes;
    if (sig == last_sig && last_sig)
        return;
    last_sig = sig;
    int n = usb_stat_text(text, sizeof text);
    if (n > 0)
        vfs_write_file("/proc/usbstat", text, (size_t)(n < (int)sizeof text ? n : (int)sizeof text - 1));
}

void usb_stat_log(const char *when)
{
    char b[640];
    usb_stat_text(b, sizeof b);
    for (char *c = b; *c; c++)
        if (*c == '\n')
            *c = ' ';
    kprintf("USBSTAT (%s): %s\n", when, b);
}

/* One SCSI transfer owns the single set of bounce pages, command page and qTDs. The kernel is
 * not preempted while it runs, so the lock only matters if a transfer ever sleeps; it is cheap
 * and keeps reads and persistence writes from interleaving by construction. Interrupts stay on. */
static volatile int msd_busy;

static void msd_lock(void)
{
    while (__sync_lock_test_and_set(&msd_busy, 1)) {
        if (current && current->pid != 0)
            sleep_ms(1);
        else
            bkl_pause();                  /* WP-247: idle/boot context cannot sleep; let a waiter that dropped the BKL finish */
    }
}

int msd_busy_now(void)
{
    return msd_busy;
}

static void msd_unlock(void)
{
    __sync_lock_release(&msd_busy);
}

static void put32(uint8_t *p, uint32_t v)
{
    p[0] = (uint8_t)v;
    p[1] = (uint8_t)(v >> 8);
    p[2] = (uint8_t)(v >> 16);
    p[3] = (uint8_t)(v >> 24);
}

static uint32_t get32(const uint8_t *p)
{
    return (uint32_t)p[0] | ((uint32_t)p[1] << 8) | ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24);
}

static uint32_t get32be(const uint8_t *p)
{
    return ((uint32_t)p[0] << 24) | ((uint32_t)p[1] << 16) | ((uint32_t)p[2] << 8) | p[3];
}

static void copy_from_pages(struct msd *m, uint8_t *dst, size_t len)
{
    for (size_t off = 0; off < len; off += PAGE_SIZE)
        memcpy(dst + off, P2V(m->pages[off / PAGE_SIZE]), MIN(PAGE_SIZE, len - off));
}

static void copy_to_pages(struct msd *m, const uint8_t *src, size_t len)
{
    for (size_t off = 0; off < len; off += PAGE_SIZE)
        memcpy(P2V(m->pages[off / PAGE_SIZE]), src + off, MIN(PAGE_SIZE, len - off));
}

static void clear_halt(struct msd *m, struct usb_ep *ep, uint8_t addr)
{
    usb_ep_clear_halt(m->dev, ep, addr);                      /* CLEAR_FEATURE(ENDPOINT_HALT) + host side reset */
}

static void reset_recovery(struct msd *m)
{
    usb_control(m->dev, 0x21, 0xFF, 0, m->iface, NULL, 0);   /* Bulk-Only Mass Storage Reset */
    mdelay(10);
    clear_halt(m, m->in, m->ep_in_addr);
    clear_halt(m, m->out, m->ep_out_addr);
}

/* WP-270: a transfer failed on the wire (timeout, halt, bad CBW/CSW). Reset the host controller and replay the bus
 * (EHCI), then do the BOT reset recovery. Up to three recoveries within 60 s per device; the fourth marks the device failed
 * and every later command returns EIO at once, so nobody sleeps on it forever. */
static bool recover_device(struct msd *m, const char *why)
{
    if (m->failed)
        return false;
    if (m->quiet && !usb_hc_failed(m->dev)) {
        reset_recovery(m);
        return true;
    }
    uint64_t now = tsc_now_us();
    int recent = 0, oldest = 0;
    for (int i = 0; i < 3; i++) {
        if (m->rec_t[i] && now - m->rec_t[i] < 60000000)
            recent++;
        if (m->rec_t[i] < m->rec_t[oldest])
            oldest = i;
    }
    if (recent >= 3) {
        m->failed = true;
        st.given_up++;
        kprintf("USB storage: three recoveries within 60 s, giving up on this device (%s)\n", why);
        ksnprintf(usb_last_error, sizeof usb_last_error, "gave up after repeated failures, last: %s", why);
        return false;
    }
    m->rec_t[oldest] = now ? now : 1;
    st.recov++;
    kprintf("USB storage: recovering after %s (op %02x)\n", why, usb_cmdctx.op);
    usb_cmdctx.phase = "recovery";
    if (!usb_hc_recover(m->dev)) {
        m->failed = true;
        st.given_up++;
        kprintf("USB storage: the controller did not come back, giving up on this device\n");
        ksnprintf(usb_last_error, sizeof usb_last_error, "controller did not recover after %s", why);
        return false;
    }
    reset_recovery(m);
    return true;
}

/* One bulk-only transaction. The data phase uses `pages` from byte `poff` of the first page;
 * small replies (<= 1 KiB) land in the command page. A data phase that moves fewer bytes than
 * asked for counts as a failure of a data command (its content would be missing). */
static int bot(struct msd *m, const uint8_t *cdb, uint8_t cdb_len, bool in, uint32_t len,
               const uint64_t *pages, size_t poff)
{
    if (m->failed)
        return -EIO;
    uint8_t *cmd = P2V(m->cmd_page);
    memset(cmd, 0, 31);
    uint32_t tag = ++m->tag;
    put32(cmd, 0x43425355);
    put32(cmd + 4, tag);
    put32(cmd + 8, len);
    cmd[12] = in ? 0x80 : 0x00;
    cmd[14] = cdb_len;
    memcpy(cmd + 15, cdb, cdb_len);
    usb_cmdctx.op = cdb[0];
    usb_cmdctx.lba = cdb_len >= 10 ? get32be(cdb + 2) : 0;
    usb_cmdctx.len = len;
    usb_cmdctx.phase = "CBW";
    int cbw = usb_bulk(m->dev, m->out, false, &m->cmd_page, 0, 31);
    if (cbw != 31) {
        kprintf("USB: CBW failed (%d), op %02x len %u\n", cbw, cdb[0], len);
        recover_device(m, "CBW failure");
        return -EIO;
    }
    int got = 0;
    if (len) {
        struct usb_ep *ep = in ? m->in : m->out;
        usb_cmdctx.phase = "data";
        got = usb_bulk(m->dev, ep, in, pages, poff, len);
        if (got == USB_STALL) {
            clear_halt(m, ep, in ? m->ep_in_addr : m->ep_out_addr);
            got = 0;
        } else if (got < 0) {
            kprintf("USB: data phase failed (%d), op %02x len %u\n", got, cdb[0], len);
            recover_device(m, "data phase failure");
            return -EIO;
        }
    }
    usb_cmdctx.phase = "CSW";
    int r = usb_bulk(m->dev, m->in, true, &m->cmd_page, 512, 13);
    if (r == USB_STALL) {
        clear_halt(m, m->in, m->ep_in_addr);
        r = usb_bulk(m->dev, m->in, true, &m->cmd_page, 512, 13);
    }
    uint8_t *csw = cmd + 512;
    if (r != 13 || get32(csw) != 0x53425355 || get32(csw + 4) != tag || csw[12] == 2) {
        kprintf("USB: CSW bad (r=%d status=%u), op %02x len %u\n", r, csw[12], cdb[0], len);
        recover_device(m, "CSW failure");
        return -EIO;
    }
    if (csw[12] != 0)
        return -EIO;
    if (len && poff != 1024 && (uint32_t)got != len)    /* bulk data short without an error status */
        return -EIO;
    return 0;
}

static int bot_small(struct msd *m, const uint8_t *cdb, uint8_t cdb_len, bool in, uint32_t len)
{
    return bot(m, cdb, cdb_len, in, len, &m->cmd_page, 1024);
}

static void request_sense(struct msd *m)
{
    uint8_t cdb[6] = { 0x03, 0, 0, 0, 18, 0 };
    bool q = m->quiet;
    m->quiet = true;                                    /* a failing REQUEST SENSE must not burn the recovery budget */
    bot_small(m, cdb, 6, true, 18);
    m->quiet = q;
}

/* One READ(10)/WRITE(10) of `count` sectors with data in `pages` (page aligned, >= count/8 pages). */
static int rw(struct msd *m, bool write, uint64_t lba, uint32_t count, const uint64_t *pages)
{
    uint8_t cdb[10] = { write ? 0x2A : 0x28, 0,
                        (uint8_t)(lba >> 24), (uint8_t)(lba >> 16), (uint8_t)(lba >> 8), (uint8_t)lba,
                        0, (uint8_t)(count >> 8), (uint8_t)count, 0 };
    uint64_t t0 = tsc_now_us();
    int r = bot(m, cdb, 10, !write, count * 512, pages, 0);
    uint64_t dt = tsc_now_us() - t0;
    if (write) {
        st.wcmds++;
        st.wus += dt;
        if (!r)
            st.wbytes += (uint64_t)count * 512;
    } else {
        st.rcmds++;
        st.rus += dt;
        if (!r)
            st.rbytes += (uint64_t)count * 512;
    }
    if (r)
        st.errs++;
    return r;
}

/* rw() with up to three attempts; a command that keeps failing shrinks the command size for
 * everything that follows (some bridges choke on big transfers), down to one page. */
static int rw_retry(struct msd *m, bool write, uint64_t lba, uint32_t *count, const uint64_t *pages)
{
    for (;;) {
        int r = -EIO;
        for (int attempt = 0; attempt < 3 && r; attempt++) {
            r = rw(m, write, lba, *count, pages);
            if (r) {
                st.retries++;
                if (m->failed)
                    return r;
                request_sense(m);
                /* WP-270: the retry after a failed (and recovered) command moves less data: the whole chain is built again */
                if (attempt == 0 && *count > MIN_SECTORS && !(*count % 8)) {
                    *count = MAX(MIN_SECTORS, (*count / 2) & ~7u);
                    m->max_sectors = MIN(m->max_sectors, *count);
                    st.backoffs++;
                }
            }
        }
        if (!r || m->failed || *count <= MIN_SECTORS || *count % 8)
            return r;
        uint32_t half = MAX(MIN_SECTORS, (*count / 2) & ~7u);
        st.backoffs++;
        m->max_sectors = half;
        *count = half;
    }
}

static int msd_read(void *ctx, uint64_t lba, uint32_t count, void *buf)
{
    struct msd *m = ctx;
    uint8_t *out = buf;
    int r = 0;
    uint64_t pf0 = rdtsc(), pfb = count;
    msd_lock();
    while (count && !r) {
        uint32_t n = MIN(count, m->max_sectors);
        r = rw_retry(m, false, lba, &n, m->pages);       /* n may have shrunk */
        if (r)
            break;
        copy_from_pages(m, out, (size_t)n * 512);
        out += (size_t)n * 512;
        lba += n;
        count -= n;
    }
    msd_unlock();
    prof_named(PN_USBREAD, rdtsc() - pf0, pfb / 2);
    return r;
}

/* Whole pages straight into `frames` (physical page addresses, e.g. page-cache pages) when the
 * controller can address them, else through the bounce buffer. */
static int msd_read_pages(void *ctx, uint64_t lba, const uint64_t *frames, size_t npages)
{
    struct msd *m = ctx;
    int r = 0;
    uint64_t pf0 = rdtsc(), pfn = npages;
    msd_lock();
    while (npages && !r) {
        uint32_t pg = (uint32_t)MIN(npages, (size_t)(m->max_sectors / 8));
        bool direct = !usb_legacy_path;
        for (uint32_t k = 0; k < pg; k++)
            if ((!m->dev->dma64 && frames[k] >= 0x100000000ULL) || (frames[k] & (PAGE_SIZE - 1)))
                direct = false;
        uint32_t n = pg * 8;
        if (direct) {
            r = rw_retry(m, false, lba, &n, frames);
            if (!r)
                st.direct_cmds++;
        } else {
            r = rw_retry(m, false, lba, &n, m->pages);
            if (!r)
                for (uint32_t k = 0; k < n / 8; k++)
                    memcpy(P2V(frames[k]), P2V(m->pages[k]), PAGE_SIZE);
        }
        if (r)
            break;
        frames += n / 8;
        npages -= n / 8;
        lba += n;
    }
    msd_unlock();
    prof_named(PN_USBREAD, rdtsc() - pf0, pfn * 4);
    return r;
}

static int msd_write(void *ctx, uint64_t lba, uint32_t count, const void *buf)
{
    struct msd *m = ctx;
    const uint8_t *in = buf;
    int r = 0;
    msd_lock();
    while (count && !r) {
        uint32_t n = MIN(count, m->max_sectors);
        copy_to_pages(m, in, (size_t)n * 512);
        r = rw_retry(m, true, lba, &n, m->pages);
        if (r)
            break;
        in += (size_t)n * 512;
        lba += n;
        count -= n;
    }
    msd_unlock();
    return r;
}

static void trim_copy(char *dst, const uint8_t *src, int n)
{
    int len = n;
    while (len > 0 && (src[len - 1] == ' ' || src[len - 1] == 0))
        len--;
    memcpy(dst, src, (size_t)len);
    dst[len] = 0;
}

void msd_detach(struct usb_dev *d)
{
    for (int i = 0; i < nmsd; i++)
        if (msds[i].dev == d)
            kprintf("USB storage: %s removed (reads fail from now on)\n", d->path);
}

/* WP-270: boot option "usbtest": write and read back 64 KiB at the end of the stick, with faults injected into three of the
 * transfers (EHCI only: the chain never starts). Every command must survive the controller recovery and the retry, the data
 * must match, and plain write/read cycles afterwards must work on the recovered bus. "usbtest=fail" then injects a fourth
 * fault within the 60 s window: the device must give up (EIO at once), not hang. DESTROYS the last 2 MiB of the stick: only
 * for test sticks. */
static void fill_pat(uint8_t *w, int cycle)
{
    for (int i = 0; i < 65536; i++)
        w[i] = (uint8_t)(i * 7 + cycle * 13 + (i >> 8));
}

static void msd_selftest(struct msd *m)
{
    if (!m->dev->hc) {
        kprintf("USBTEST: SKIP (not an EHCI device)\n");
        return;
    }
    uint8_t *w = kmalloc(65536), *r = kmalloc(65536);
    if (!w || !r || m->blocks < 8192) {
        kprintf("USBTEST: SKIP (no memory or stick too small)\n");
        kfree(w);
        kfree(r);
        return;
    }
    char opt[16] = "";
    cmdline_get("usbtest", opt, sizeof opt);
    uint64_t to0, h0, rec0, to1, h1, rec1;
    int dead;
    ehci_stats(&to0, &h0, &rec0, &dead);
    int bad = 0;
    for (int cycle = 0; cycle < 15; cycle++) {
        uint64_t lba = m->blocks - 4096 + (uint64_t)cycle * 128;
        bool wf = cycle == 0 || cycle == 2, rf = cycle == 1;       /* faults: write, read, write */
        fill_pat(w, cycle);
        memset(r, 0, 65536);
        if (wf)
            ehci_inject_next();
        int rw1 = msd_write(m, lba, 128, w);
        if (rf)
            ehci_inject_next();
        int rr = msd_read(m, lba, 128, r);
        bool same = !memcmp(w, r, 65536);
        if (cycle < 4 || rw1 || rr || !same)
            kprintf("USBTEST: cycle %d: write %d, read %d, data %s%s\n", cycle, rw1, rr, same ? "ok" : "WRONG",
                    (wf || rf) ? " (fault injected)" : "");
        if (rw1 || rr || !same)
            bad++;
    }
    ehci_stats(&to1, &h1, &rec1, &dead);
    bool counted = to1 - to0 >= 3 && rec1 - rec0 >= 3 && !dead;
    kprintf("USBTEST: recovery %s (%lu timeouts, %lu recoveries, %d controller(s) dead)\n", !bad && counted ? "PASS" : "FAIL",
            (unsigned long)(to1 - to0), (unsigned long)(rec1 - rec0), dead);
    if (!strcmp(opt, "fail")) {
        fill_pat(w, 99);
        ehci_inject_next();
        int rw1 = msd_write(m, m->blocks - 4096, 128, w);          /* the fourth recovery within 60 s: give up */
        int rw2 = msd_read(m, m->blocks - 4096, 128, r);           /* and now everything fails at once */
        kprintf("USBTEST: giving up %s (write %d, read %d, failed=%d)\n", rw1 && rw2 && m->failed ? "PASS" : "FAIL", rw1,
                rw2, m->failed);
    }
    kprintf("USBTEST: %s\n", !bad && counted ? "PASS" : "FAIL");
    kfree(w);
    kfree(r);
}

int msd_attach(struct usb_dev *d, uint8_t iface, struct usb_ep *ep_in, uint8_t ep_in_addr,
               struct usb_ep *ep_out, uint8_t ep_out_addr)
{
    if (nmsd >= MAX_MSD)
        return -1;
    struct msd *m = &msds[nmsd];
    memset(m, 0, sizeof *m);
    m->dev = d;
    m->iface = iface;
    m->ep_in_addr = ep_in_addr;
    m->ep_out_addr = ep_out_addr;
    m->max_sectors = usb_legacy_path ? 32 : MAX_SECTORS;
    m->in = ep_in;
    m->out = ep_out;
    m->cmd_page = dma_alloc_page();
    bool ok = m->in && m->out && m->cmd_page;
    for (int i = 0; i < BOUNCE_PAGES && ok; i++) {
        m->pages[i] = dma_alloc_page();
        ok = m->pages[i] != 0;
    }
    if (!ok) {
        boot_warn("USB storage: out of resources");
        return -1;
    }

    msd_lock();
    m->quiet = true;                                    /* no controller recovery while the device is still being probed */
    uint8_t *reply = (uint8_t *)P2V(m->cmd_page) + 1024;
    char vendor[9] = "", product[17] = "";
    uint8_t inquiry[6] = { 0x12, 0, 0, 0, 36, 0 };
    if (bot_small(m, inquiry, 6, true, 36) == 0) {
        trim_copy(vendor, reply + 8, 8);
        trim_copy(product, reply + 16, 16);
    }
    uint8_t tur[6] = { 0 };
    bool ready = false;
    for (int i = 0; i < 20 && !ready; i++) {
        ready = bot_small(m, tur, 6, false, 0) == 0;
        if (!ready) {
            request_sense(m);
            mdelay(100);
        }
    }
    uint8_t cap[10] = { 0x25, 0, 0, 0, 0, 0, 0, 0, 0, 0 };
    if (!ready || bot_small(m, cap, 10, true, 8) != 0) {
        m->quiet = false;
        msd_unlock();
        boot_warn("USB storage %s %s: not ready", vendor, product);
        return -1;
    }
    m->blocks = (uint64_t)get32be(reply) + 1;
    m->block_size = get32be(reply + 4);
    m->quiet = false;
    msd_unlock();
    if (m->block_size != 512) {
        boot_warn("USB storage %s %s: %u-byte sectors are not supported", vendor, product, m->block_size);
        return -1;
    }
    nmsd++;
    char name[48];
    ksnprintf(name, sizeof name, "%s %s", vendor, product);
    int bi = blk_register(name, m->blocks, m, msd_read, msd_write);
    if (bi >= 0)
        blk_set_read_pages(bi, msd_read_pages);
    boot_ok("USB storage: %s, %lu MiB (up to %u KiB per command)", name, (unsigned long)(m->blocks >> 11),
            m->max_sectors / 2);
    if (cmdline_has("usbtest"))
        msd_selftest(m);
    return 0;
}
