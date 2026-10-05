/* USB mass storage: bulk-only transport with SCSI commands (USB sticks). */
#include "usb.h"
#include "blk.h"
#include "hw.h"
#include "mm.h"
#include "lib.h"
#include "arch.h"
#include <monis/abi.h>

#define CHUNK_SECTORS 32                        /* 16 KiB per SCSI command */
#define MAX_MSD 4

struct msd {
    struct usb_dev *dev;
    struct usb_ep *in, *out;
    uint8_t iface, ep_in_addr, ep_out_addr;
    uint32_t tag;
    uint64_t pages[4];                          /* data bounce buffer */
    uint64_t cmd_page;                          /* CBW at 0, CSW at 512, replies at 1024 */
    uint64_t blocks;
    uint32_t block_size;
};

static struct msd msds[MAX_MSD];
static int nmsd;

/* WP-226: transfer statistics, shown in /proc/usbstat and the boot log. */
static struct {
    uint64_t rbytes, rcmds, wbytes, wcmds, rus, wus, errs, retries;
} st;

int usb_stat_text(char *buf, size_t cap)
{
    uint64_t rkbs = st.rus ? st.rbytes * 1000000 / st.rus / 1024 : 0;       /* KiB per second */
    uint64_t cpm = st.rbytes ? st.rcmds * 1048576 / st.rbytes : 0;
    return ksnprintf(buf, cap,
                     "read_bytes:  %lu\nread_cmds:   %lu\nread_us:     %lu\nread_MBps:   %lu.%02lu\n"
                     "read_cmds_per_MiB: %lu\nwrite_bytes: %lu\nwrite_cmds:  %lu\nwrite_us:    %lu\n"
                     "errors:      %lu\nretries:     %lu\n",
                     (unsigned long)st.rbytes, (unsigned long)st.rcmds, (unsigned long)st.rus,
                     (unsigned long)(rkbs / 1024), (unsigned long)((rkbs % 1024) * 100 / 1024),
                     (unsigned long)cpm, (unsigned long)st.wbytes, (unsigned long)st.wcmds,
                     (unsigned long)st.wus, (unsigned long)st.errs, (unsigned long)st.retries);
}

void usb_stat_log(const char *when)
{
    char b[512];
    usb_stat_text(b, sizeof b);
    for (char *c = b; *c; c++)
        if (*c == '\n')
            *c = ' ';
    kprintf("USBSTAT (%s): %s\n", when, b);
}

/* One SCSI transfer owns the single set of bounce pages and qTDs: no preemption meanwhile. */
static inline uint64_t irq_off(void)
{
    uint64_t f = read_rflags();
    cli();
    return f;
}

static inline void irq_back(uint64_t f)
{
    if (f & 0x200)
        sti();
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
    ehci_control(m->dev, 0x02, 1, 0, addr, NULL, 0);          /* CLEAR_FEATURE(ENDPOINT_HALT) */
    ehci_ep_reset_toggle(ep);
}

static void reset_recovery(struct msd *m)
{
    ehci_control(m->dev, 0x21, 0xFF, 0, m->iface, NULL, 0);   /* Bulk-Only Mass Storage Reset */
    mdelay(10);
    clear_halt(m, m->in, m->ep_in_addr);
    clear_halt(m, m->out, m->ep_out_addr);
}

/* One bulk-only transaction. Small replies (<= 1 KiB) land in the command page. */
static int bot(struct msd *m, const uint8_t *cdb, uint8_t cdb_len, bool in, uint32_t len, bool small)
{
    uint8_t *cmd = P2V(m->cmd_page);
    memset(cmd, 0, 31);
    uint32_t tag = ++m->tag;
    put32(cmd, 0x43425355);
    put32(cmd + 4, tag);
    put32(cmd + 8, len);
    cmd[12] = in ? 0x80 : 0x00;
    cmd[14] = cdb_len;
    memcpy(cmd + 15, cdb, cdb_len);
    if (ehci_bulk(m->out, false, &m->cmd_page, 0, 31) != 31) {
        reset_recovery(m);
        return -EIO;
    }
    if (len) {
        struct usb_ep *ep = in ? m->in : m->out;
        int r = small ? ehci_bulk(ep, in, &m->cmd_page, 1024, len)
                      : ehci_bulk(ep, in, m->pages, 0, len);
        if (r == USB_STALL) {
            clear_halt(m, ep, in ? m->ep_in_addr : m->ep_out_addr);
        } else if (r < 0) {
            reset_recovery(m);
            return -EIO;
        }
    }
    int r = ehci_bulk(m->in, true, &m->cmd_page, 512, 13);
    if (r == USB_STALL) {
        clear_halt(m, m->in, m->ep_in_addr);
        r = ehci_bulk(m->in, true, &m->cmd_page, 512, 13);
    }
    uint8_t *csw = cmd + 512;
    if (r != 13 || get32(csw) != 0x53425355 || get32(csw + 4) != tag || csw[12] == 2) {
        reset_recovery(m);
        return -EIO;
    }
    return csw[12] == 0 ? 0 : -EIO;
}

static void request_sense(struct msd *m)
{
    uint8_t cdb[6] = { 0x03, 0, 0, 0, 18, 0 };
    bot(m, cdb, 6, true, 18, true);
}

static int rw(struct msd *m, bool write, uint64_t lba, uint32_t count)
{
    uint8_t cdb[10] = { write ? 0x2A : 0x28, 0,
                        (uint8_t)(lba >> 24), (uint8_t)(lba >> 16), (uint8_t)(lba >> 8), (uint8_t)lba,
                        0, (uint8_t)(count >> 8), (uint8_t)count, 0 };
    uint64_t t0 = tsc_now_us();
    int r = bot(m, cdb, 10, !write, count * 512, false);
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

static int msd_read(void *ctx, uint64_t lba, uint32_t count, void *buf)
{
    struct msd *m = ctx;
    uint8_t *out = buf;
    while (count) {
        uint32_t n = MIN(count, CHUNK_SECTORS);
        int r = -EIO;
        uint64_t fl = irq_off();
        for (int attempt = 0; attempt < 3 && r; attempt++) {
            r = rw(m, false, lba, n);
            if (r)
                request_sense(m);
        }
        if (!r)
            copy_from_pages(m, out, (size_t)n * 512);
        irq_back(fl);
        if (r)
            return r;
        out += (size_t)n * 512;
        lba += n;
        count -= n;
    }
    return 0;
}

static int msd_write(void *ctx, uint64_t lba, uint32_t count, const void *buf)
{
    struct msd *m = ctx;
    const uint8_t *in = buf;
    while (count) {
        uint32_t n = MIN(count, CHUNK_SECTORS);
        int r = -EIO;
        uint64_t fl = irq_off();
        copy_to_pages(m, in, (size_t)n * 512);
        for (int attempt = 0; attempt < 3 && r; attempt++) {
            r = rw(m, true, lba, n);
            if (r)
                request_sense(m);
        }
        irq_back(fl);
        if (r)
            return r;
        in += (size_t)n * 512;
        lba += n;
        count -= n;
    }
    return 0;
}

static void trim_copy(char *dst, const uint8_t *src, int n)
{
    int len = n;
    while (len > 0 && (src[len - 1] == ' ' || src[len - 1] == 0))
        len--;
    memcpy(dst, src, (size_t)len);
    dst[len] = 0;
}

int msd_attach(struct usb_dev *d, uint8_t iface, uint8_t ep_in, uint16_t mps_in,
               uint8_t ep_out, uint16_t mps_out)
{
    if (nmsd >= MAX_MSD)
        return -1;
    struct msd *m = &msds[nmsd];
    memset(m, 0, sizeof *m);
    m->dev = d;
    m->iface = iface;
    m->ep_in_addr = ep_in;
    m->ep_out_addr = ep_out;
    m->in = ehci_ep_open(d->hc, d->addr, ep_in & 0xF, mps_in, false);
    m->out = ehci_ep_open(d->hc, d->addr, ep_out & 0xF, mps_out, false);
    m->cmd_page = dma_alloc_page();
    for (int i = 0; i < 4; i++)
        m->pages[i] = dma_alloc_page();
    if (!m->in || !m->out || !m->cmd_page || !m->pages[0] || !m->pages[1] || !m->pages[2] || !m->pages[3]) {
        boot_warn("USB storage: out of resources");
        return -1;
    }

    uint8_t *reply = (uint8_t *)P2V(m->cmd_page) + 1024;
    char vendor[9] = "", product[17] = "";
    uint8_t inquiry[6] = { 0x12, 0, 0, 0, 36, 0 };
    if (bot(m, inquiry, 6, true, 36, true) == 0) {
        trim_copy(vendor, reply + 8, 8);
        trim_copy(product, reply + 16, 16);
    }
    uint8_t tur[6] = { 0 };
    bool ready = false;
    for (int i = 0; i < 20 && !ready; i++) {
        ready = bot(m, tur, 6, false, 0, true) == 0;
        if (!ready) {
            request_sense(m);
            mdelay(100);
        }
    }
    uint8_t cap[10] = { 0x25, 0, 0, 0, 0, 0, 0, 0, 0, 0 };
    if (!ready || bot(m, cap, 10, true, 8, true) != 0) {
        boot_warn("USB storage %s %s: not ready", vendor, product);
        return -1;
    }
    m->blocks = (uint64_t)get32be(reply) + 1;
    m->block_size = get32be(reply + 4);
    if (m->block_size != 512) {
        boot_warn("USB storage %s %s: %u-byte sectors are not supported", vendor, product, m->block_size);
        return -1;
    }
    nmsd++;
    char name[48];
    ksnprintf(name, sizeof name, "%s %s", vendor, product);
    blk_register(name, m->blocks, m, msd_read, msd_write);
    boot_ok("USB storage: %s, %lu MiB", name, (unsigned long)(m->blocks >> 11));
    return 0;
}
