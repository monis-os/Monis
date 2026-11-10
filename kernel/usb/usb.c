/* USB device enumeration and the hub class driver, over EHCI and xHCI (WP-233).
 *
 * The class drivers (msd.c, hid.c) call usb_control / usb_bulk / usb_ep_open and never learn which
 * host controller they run on. */
#include "usb.h"
#include "hw.h"
#include "lib.h"
#include "audio.h"
#include "fs.h"
#include "arch.h"
#include "smp.h"

#define MAX_DEVS 48

static struct usb_dev devs[MAX_DEVS];
static uint8_t cfgbuf[1024];
static bool in_deferred;

int usb_device_count(void)
{
    int n = 0;
    for (int i = 0; i < MAX_DEVS; i++)
        n += devs[i].present;
    return n;
}

int usb_dev_capacity(void)
{
    return MAX_DEVS;
}

struct usb_dev *usb_dev_at(int idx)
{
    if (idx < 0 || idx >= MAX_DEVS || !devs[idx].present || devs[idx].gone)
        return NULL;
    return &devs[idx];
}

const char *usb_speed_name(uint8_t speed)
{
    switch (speed) {
    case 1: return "12M";
    case 2: return "1.5M";
    case 3: return "480M";
    case 4: return "5G";
    case 5: return "10G";
    default: return "?";
    }
}

struct usb_dev *usb_dev_new(void)
{
    for (int i = 0; i < MAX_DEVS; i++) {
        if (!devs[i].present) {
            memset(&devs[i], 0, sizeof devs[i]);
            devs[i].present = true;
            return &devs[i];
        }
    }
    kprintf("USB: device table full (%d), ignoring a device\n", MAX_DEVS);
    return NULL;
}

/* WP-252: delay without the BKL (recovery replays the whole enumeration) */
static void usb_delay_ms(uint32_t ms)
{
    mdelay(ms);
}

bool usb_hc_failed(struct usb_dev *d)
{
    return d->hc && ehci_need_recover(d->hc);
}

bool usb_hc_recover(struct usb_dev *d)
{
    return d->hc ? ehci_recover(d->hc) : !d->gone;      /* xHCI recovers per endpoint in the class driver */
}

/* ---- host controller abstraction ---- */

int usb_control(struct usb_dev *d, uint8_t reqtype, uint8_t req, uint16_t value, uint16_t index,
                void *data, uint16_t len)
{
    if (d->gone)
        return USB_ERROR;
    return d->xhc ? xhci_control(d, reqtype, req, value, index, data, len)
                  : ehci_control(d, reqtype, req, value, index, data, len);
}

int usb_bulk(struct usb_dev *d, struct usb_ep *ep, bool in, const uint64_t *pages, size_t offset, size_t len)
{
    if (d->gone)
        return USB_ERROR;
    return d->xhc ? xhci_bulk(d, ep, in, pages, offset, len) : ehci_bulk(ep, in, pages, offset, len);
}

struct usb_ep *usb_ep_open(struct usb_dev *d, uint8_t epaddr, uint8_t type, uint16_t mps, uint8_t interval,
                           uint8_t burst)
{
    if (d->xhc)
        return xhci_ep_open(d, epaddr, type, mps, interval, burst);
    return ehci_ep_open(d->hc, d->addr, epaddr & 0xF, mps, false);
}

void usb_ep_clear_halt(struct usb_dev *d, struct usb_ep *ep, uint8_t epaddr)
{
    usb_control(d, 0x02, 1, 0, epaddr, NULL, 0);               /* CLEAR_FEATURE(ENDPOINT_HALT) */
    if (d->xhc)
        xhci_ep_reset(d, ep);
    else
        ehci_ep_reset_toggle(ep);
}

static int get_descriptor(struct usb_dev *d, uint8_t type, uint8_t index, void *buf, uint16_t len)
{
    return usb_control(d, 0x80, 6, (uint16_t)((type << 8) | index), 0, buf, len);
}

/* ---- /proc/usb: one line per device, for lsusb ---- */

void usb_publish(void)
{
    static char text[MAX_DEVS * 112];
    size_t len = 0;
    for (int i = 0; i < MAX_DEVS; i++) {
        struct usb_dev *d = &devs[i];
        if (!d->present || !d->vendor)
            continue;
        len += (size_t)ksnprintf(text + len, sizeof text - len, "%s %s %s %04x:%04x %02x %s %s\n", d->ctl, d->path,
                                 d->xhc ? usb_speed_name(d->speed) : "480M", d->vendor, d->product, d->dev_class,
                                 d->driver[0] ? d->driver : "-", d->name);
        if (len >= sizeof text - 112)
            break;
    }
    vfs_write_file("/proc/usb", text, len);
}

static void add_driver(struct usb_dev *d, const char *name)
{
    size_t n = strlen(d->driver);
    if (n && n + 1 < sizeof d->driver) {
        d->driver[n++] = ',';
        d->driver[n] = 0;
    }
    size_t room = sizeof d->driver - n - 1;
    size_t k = strlen(name);
    memcpy(d->driver + n, name, MIN(room, k));
    d->driver[n + MIN(room, k)] = 0;
}

static void read_name(struct usb_dev *d, uint8_t index)
{
    uint8_t b[64];
    if (!index)
        return;
    int got = usb_control(d, 0x80, 6, (uint16_t)((3 << 8) | index), 0x0409, b, sizeof b);
    if (got < 4 || b[1] != 3)
        return;
    int n = 0;
    for (int i = 2; i + 1 < got && n < (int)sizeof d->name - 1; i += 2)
        d->name[n++] = (b[i] >= 32 && b[i] < 127 && b[i + 1] == 0) ? (char)b[i] : '?';
    d->name[n] = 0;
    for (int i = 0; d->name[i]; i++)
        if (d->name[i] == ' ')
            d->name[i] = '_';
}

/* ---- hubs ---- */

static bool port_status(struct usb_dev *hub, int port, uint32_t *st)
{
    uint8_t b[4];
    if (usb_control(hub, 0xA3, 0, 0, (uint16_t)port, b, 4) < 4)
        return false;
    *st = (uint32_t)b[0] | ((uint32_t)b[1] << 8) | ((uint32_t)b[2] << 16) | ((uint32_t)b[3] << 24);
    return true;
}

static void hub_attach(struct usb_dev *hub, bool mtt)
{
    if (hub->depth >= 4) {
        kprintf("USB: hub nested too deep, ignored\n");
        return;
    }
    bool ss = hub->xhc && hub->speed >= 4;
    if (ss)
        usb_control(hub, 0x20, 12, hub->depth, 0, NULL, 0);          /* SET_HUB_DEPTH */
    uint8_t hd[16];
    if (usb_control(hub, 0xA0, 6, ss ? 0x2A00 : 0x2900, 0, hd, sizeof hd) < 7) {
        boot_warn("USB: cannot read the hub descriptor");
        return;
    }
    int nports = hd[2];
    int power_ms = hd[5] * 2;
    hub->nports = (uint8_t)nports;
    if (hub->xhc)
        xhci_update_hub(hub, nports, (hd[3] >> 5) & 3, mtt);
    kprintf("USB: hub %s with %d ports\n", hub->path, nports);
    for (int p = 1; p <= nports; p++)
        usb_control(hub, 0x23, 3, 8, (uint16_t)p, NULL, 0);            /* SET_FEATURE(PORT_POWER) */
    /* A hub that was just reset (we reset its root port) re-detects its downstream devices only
     * now: a USB stick behind an Intel rate-matching hub can take most of a second to show up. */
    mdelay((uint64_t)MAX(power_ms, 20) + 20);
    for (int w = 0; w < 50; w++) {
        bool any = false;
        for (int p = 1; p <= nports && !any; p++) {
            uint32_t st;
            any = port_status(hub, p, &st) && (st & 1);
        }
        if (any && w >= 25)
            break;
        mdelay(20);
    }

    for (int p = 1; p <= nports; p++) {
        uint32_t st;
        if (!port_status(hub, p, &st))
            continue;
        kprintf("USB: hub port %d status %08x\n", p, st);
        if (!(st & 1))
            continue;
        usb_control(hub, 0x23, 3, 4, (uint16_t)p, NULL, 0);            /* SET_FEATURE(PORT_RESET) */
        bool done = false;
        for (int i = 0; i < 50 && !done; i++) {
            mdelay(10);
            done = port_status(hub, p, &st) && (st & (1u << 20));      /* C_PORT_RESET */
        }
        usb_control(hub, 0x23, 1, 20, (uint16_t)p, NULL, 0);           /* clear C_PORT_RESET */
        usb_control(hub, 0x23, 1, 16, (uint16_t)p, NULL, 0);           /* clear C_PORT_CONNECTION */
        if (!done || !port_status(hub, p, &st) || !(st & 2)) {
            kprintf("USB: hub port %d did not come out of reset (status %08x)\n", p, st);
            continue;
        }
        if (hub->xhc) {
            uint8_t sp = ss ? 4 : (st & (1u << 10)) ? 3 : (st & (1u << 9)) ? 2 : 1;
            mdelay(10);
            usb_enumerate_xhci(hub->xhc, hub, (uint8_t)p, sp, hub->rootport);
            continue;
        }
        if (!(st & (1u << 10))) {
            kprintf("USB: full/low-speed device on hub port %d ignored\n", p);
            continue;
        }
        mdelay(10);
        usb_enumerate(hub->hc, hub->depth + 1, hub, (uint8_t)p);
    }
}

/* ---- the descriptors of a freshly addressed device ---- */

struct ifc {
    uint8_t num, cls, sub, proto;
    uint8_t nep;
    struct { uint8_t addr, attr, interval, burst; uint16_t mps; } ep[4];
    uint8_t hid[9];
    bool has_hid;
};

static int parse_config(const uint8_t *c, int total, struct ifc *ifs, int max)
{
    int n = 0;
    int cur = -1;
    for (int off = 0; off + 2 <= total && c[off] >= 2; off += c[off]) {
        uint8_t type = c[off + 1];
        if (type == 4 && off + 9 <= total) {
            cur = -1;
            if (c[off + 3] != 0 || n >= max)                          /* alternate settings: not used */
                continue;
            cur = n++;
            memset(&ifs[cur], 0, sizeof ifs[cur]);
            ifs[cur].num = c[off + 2];
            ifs[cur].cls = c[off + 5];
            ifs[cur].sub = c[off + 6];
            ifs[cur].proto = c[off + 7];
        } else if (type == 0x21 && cur >= 0 && off + 9 <= total) {
            memcpy(ifs[cur].hid, c + off, 9);
            ifs[cur].has_hid = true;
        } else if (type == 5 && cur >= 0 && off + 7 <= total && ifs[cur].nep < 4) {
            int k = ifs[cur].nep++;
            ifs[cur].ep[k].addr = c[off + 2];
            ifs[cur].ep[k].attr = c[off + 3];
            ifs[cur].ep[k].mps = (uint16_t)(c[off + 4] | (c[off + 5] << 8));
            ifs[cur].ep[k].interval = c[off + 6];
            ifs[cur].ep[k].burst = 0;
        } else if (type == 0x30 && cur >= 0 && ifs[cur].nep && off + 3 <= total) {
            ifs[cur].ep[ifs[cur].nep - 1].burst = c[off + 2];         /* SuperSpeed endpoint companion */
        }
    }
    return n;
}

/* The device answers at its address: read the descriptors, configure it and start its class driver. */
static int probe(struct usb_dev *d, uint8_t *dd)
{
    if (get_descriptor(d, 1, 0, dd, 18) < 18) {
        kprintf("USB: %s: cannot read the device descriptor\n", d->path);
        return -1;
    }
    d->vendor = (uint16_t)(dd[8] | (dd[9] << 8));
    d->product = (uint16_t)(dd[10] | (dd[11] << 8));
    d->dev_class = dd[4];
    if (d->xhc)
        read_name(d, dd[15]);

    if (get_descriptor(d, 2, 0, cfgbuf, 9) < 9)
        return -1;
    int total = cfgbuf[2] | (cfgbuf[3] << 8);
    if (total > (int)sizeof cfgbuf)
        total = (int)sizeof cfgbuf;
    total = get_descriptor(d, 2, 0, cfgbuf, (uint16_t)total);
    if (total < 9)
        return -1;
    uint8_t config_value = cfgbuf[5];
    d->config = config_value;

    struct ifc ifs[8];
    int nif = parse_config(cfgbuf, total, ifs, 8);

    bool is_hub = d->dev_class == 9;
    bool hub_mtt = false;
    struct ifc *msd = NULL;
    struct ifc *bt = NULL;
    struct ifc *hid[4];
    int nhid = 0;
    for (int i = 0; i < nif; i++) {
        struct ifc *f = &ifs[i];
        if (f->cls == 9) {
            is_hub = true;
            hub_mtt = f->proto == 2;
        } else if (f->cls == 8 && f->sub == 6 && f->proto == 0x50 && !msd) {
            msd = f;
        } else if (f->num == 0 && !bt && bt_is_device(d, f->cls, f->sub, f->proto)) {
            bt = f;
        } else if (f->cls == 3 && nhid < 4 && d->xhc) {
            hid[nhid++] = f;
        }
    }
    d->is_hub = is_hub;

    /* Endpoints first (the xHCI needs a Configure Endpoint for each), then SET_CONFIGURATION. */
    struct usb_ep *m_in = NULL, *m_out = NULL, *h_ep[4] = { NULL, NULL, NULL, NULL };
    struct usb_ep *bt_evt = NULL, *bt_acl_in = NULL, *bt_acl_out = NULL;
    uint8_t m_in_addr = 0, m_out_addr = 0, h_addr[4] = { 0 }, h_mps[4] = { 0 };
    uint8_t bt_evt_addr = 0, bt_evt_mps = 64;
    if (bt) {
        for (int k = 0; k < bt->nep; k++) {
            uint8_t et = bt->ep[k].attr & 3;
            uint8_t ea = bt->ep[k].addr;
            uint16_t emps = bt->ep[k].mps & 0x7FF;
            if (et == 3 && (ea & 0x80) && !bt_evt && d->xhc) {
                bt_evt_addr = ea;
                bt_evt_mps = (uint8_t)MIN(emps ? emps : 64, 255);
                bt_evt = usb_ep_open(d, ea, USB_EP_INT, emps ? emps : 64, bt->ep[k].interval, bt->ep[k].burst);
            } else if (et == 2 && (ea & 0x80) && !bt_acl_in) {
                bt_acl_in = usb_ep_open(d, ea, USB_EP_BULK, emps ? emps : 64, 0, bt->ep[k].burst);
            } else if (et == 2 && !(ea & 0x80) && !bt_acl_out) {
                bt_acl_out = usb_ep_open(d, ea, USB_EP_BULK, emps ? emps : 64, 0, bt->ep[k].burst);
            }
        }
    }
    if (msd) {
        uint16_t mi = 512, mo = 512;
        uint8_t bi = 0, bo = 0;
        for (int k = 0; k < msd->nep; k++) {
            if ((msd->ep[k].attr & 3) != 2)
                continue;
            if (msd->ep[k].addr & 0x80) {
                m_in_addr = msd->ep[k].addr;
                mi = msd->ep[k].mps;
                bi = msd->ep[k].burst;
            } else {
                m_out_addr = msd->ep[k].addr;
                mo = msd->ep[k].mps;
                bo = msd->ep[k].burst;
            }
        }
        if (m_in_addr && m_out_addr) {
            m_in = usb_ep_open(d, m_in_addr, USB_EP_BULK, mi, 0, bi);
            m_out = usb_ep_open(d, m_out_addr, USB_EP_BULK, mo, 0, bo);
        }
    }
    for (int i = 0; i < nhid; i++) {
        for (int k = 0; k < hid[i]->nep; k++) {
            if ((hid[i]->ep[k].attr & 3) == 3 && (hid[i]->ep[k].addr & 0x80)) {
                h_addr[i] = hid[i]->ep[k].addr;
                h_mps[i] = (uint8_t)MIN(hid[i]->ep[k].mps & 0x7FF, 64);
                h_ep[i] = usb_ep_open(d, h_addr[i], USB_EP_INT, hid[i]->ep[k].mps & 0x7FF,
                                      hid[i]->ep[k].interval, hid[i]->ep[k].burst);
                break;
            }
        }
    }
    if (usb_control(d, 0x00, 9, config_value, 0, NULL, 0) < 0) {         /* SET_CONFIGURATION */
        kprintf("USB: %s: SET_CONFIGURATION failed\n", d->path);
        return -1;
    }

    if (is_hub) {
        add_driver(d, "hub");
        boot_ok("USB: hub %04x:%04x on %s (%s)", d->vendor, d->product, d->path, d->ctl);
        hub_attach(d, hub_mtt);
        return 0;
    }
    bool any = false;
    if (msd && m_in && m_out) {
        any = true;
        if (msd_attach(d, msd->num, m_in, m_in_addr, m_out, m_out_addr) == 0) {
            add_driver(d, "msd");
        }
    }
    if (bt) {
        any = true;
        if (bt_attach(d, bt->num, bt_evt, bt_evt_addr, bt_evt_mps, bt_acl_in, bt_acl_out) == 0) {
            add_driver(d, "btusb");
        }
    }
    for (int i = 0; i < nhid; i++) {
        if (!h_ep[i])
            continue;
        bool used = false;
        if (hid_attach(d, hid[i]->num, hid[i]->sub, hid[i]->proto, h_ep[i], h_addr[i], h_mps[i],
                       hid[i]->has_hid ? hid[i]->hid : NULL, &used) == 0) {
            any = true;
            add_driver(d, hid[i]->proto == 1 ? "kbd" : hid[i]->proto == 2 ? "mouse" : "hid");
        }
    }
    if (!any)
        kprintf("USB: device %04x:%04x (class %u) on %s has no driver\n", d->vendor, d->product, d->dev_class,
                d->path);
    else
        audio_sound(SND_USB_IN);                 /* WP-228/293: once per device; hotplug only (boot sounds are filtered) */
    return 0;
}

/* ---- EHCI: a device was just reset: it answers at address 0 at high speed ---- */

int usb_enumerate(struct ehci *h, int depth, struct usb_dev *parent, uint8_t port)
{
    struct usb_dev *d = usb_dev_new();
    if (!d)
        return -1;
    struct usb_dev tmp;
    memset(&tmp, 0, sizeof tmp);
    tmp.hc = h;
    tmp.mps0 = 64;
    tmp.ep0 = ehci_default_ep(h);
    uint8_t dd[18];
    if (get_descriptor(&tmp, 1, 0, dd, 8) < 8) {
        mdelay(20);
        if (get_descriptor(&tmp, 1, 0, dd, 8) < 8) {
            kprintf("USB: a device did not answer\n");
            d->present = false;
            return -1;
        }
    }
    uint16_t mps = dd[7] ? dd[7] : 64;
    uint8_t addr = ehci_next_address(h);
    if (!addr || ehci_control(&tmp, 0x00, 5, addr, 0, NULL, 0) < 0) {
        d->present = false;
        return -1;
    }
    mdelay(5);

    d->hc = h;
    d->addr = addr;
    d->mps0 = mps;
    d->depth = (uint8_t)depth;
    d->speed = 3;
    d->parent = parent;
    d->parent_port = port;
    d->rootport = parent ? parent->rootport : port;
    ksnprintf(d->ctl, sizeof d->ctl, "%s", ehci_name(h));
    ksnprintf(d->path, sizeof d->path, "a%u", addr);
    d->ep0 = ehci_ep_open(h, addr, 0, mps, true);
    if (!d->ep0) {
        d->present = false;
        return -1;
    }
    int r = probe(d, dd);
    usb_publish();
    return r;
}

/* WP-252: after an EHCI controller reset every device sits at address 0 again: bring each one back, parents first
 * (devices are created parents first and never removed on EHCI): reset its port, SET_ADDRESS to the old address,
 * SET_CONFIGURATION, re-power a hub's ports. Class-driver state (endpoint queue heads) is untouched. */
int usb_ehci_replay(struct ehci *h)
{
    int ok = 0;
    for (int i = 0; i < MAX_DEVS; i++) {
        struct usb_dev *d = &devs[i];
        if (!d->present || d->xhc || d->hc != h || !d->addr)
            continue;
        if (!d->parent) {
            if (!ehci_reset_port(h, d->rootport - 1)) {
                kprintf("USB: replay: root port %d did not come back for %s\n", d->rootport, d->path);
                continue;
            }
            usb_delay_ms(10);
        } else {
            struct usb_dev *hub = d->parent;
            uint32_t st = 0;
            bool up = false;
            for (int w = 0; w < 100 && !up; w++) {
                up = port_status(hub, d->parent_port, &st) && (st & 1);
                if (!up)
                    usb_delay_ms(20);
            }
            if (!up) {
                kprintf("USB: replay: nothing on hub port %d for %s\n", d->parent_port, d->path);
                continue;
            }
            usb_control(hub, 0x23, 3, 4, d->parent_port, NULL, 0);                 /* PORT_RESET */
            bool done = false;
            for (int k = 0; k < 50 && !done; k++) {
                usb_delay_ms(10);
                done = port_status(hub, d->parent_port, &st) && (st & (1u << 20));
            }
            usb_control(hub, 0x23, 1, 20, d->parent_port, NULL, 0);
            usb_control(hub, 0x23, 1, 16, d->parent_port, NULL, 0);
            if (!done) {
                kprintf("USB: replay: hub port %d did not reset for %s\n", d->parent_port, d->path);
                continue;
            }
            usb_delay_ms(10);
        }
        struct usb_dev tmp;
        memset(&tmp, 0, sizeof tmp);
        tmp.hc = h;
        tmp.mps0 = 64;
        tmp.ep0 = ehci_default_ep(h);
        if (ehci_control(&tmp, 0x00, 5, d->addr, 0, NULL, 0) < 0) {
            kprintf("USB: replay: SET_ADDRESS failed for %s\n", d->path);
            continue;
        }
        usb_delay_ms(5);
        if (d->config && usb_control(d, 0x00, 9, d->config, 0, NULL, 0) < 0) {
            kprintf("USB: replay: SET_CONFIGURATION failed for %s\n", d->path);
            continue;
        }
        if (d->is_hub) {
            for (int p = 1; p <= d->nports; p++)
                usb_control(d, 0x23, 3, 8, (uint16_t)p, NULL, 0);                  /* PORT_POWER */
            usb_delay_ms(150);
        }
        ok++;
    }
    return ok;
}

/* ---- xHCI: a port was reset and is enabled at `speed` ---- */

int usb_enumerate_xhci(struct xhci *x, struct usb_dev *parent, uint8_t port, uint8_t speed, uint8_t rootport)
{
    struct usb_dev *d = usb_dev_new();
    if (!d)
        return -1;
    d->xhc = x;
    d->parent = parent;
    d->parent_port = port;
    d->speed = speed;
    d->rootport = rootport;
    d->depth = parent ? (uint8_t)(parent->depth + 1) : 0;
    d->route = parent ? (parent->route | ((uint32_t)(port > 15 ? 15 : port) << (4 * parent->depth))) : 0;
    d->mps0 = speed >= 4 ? 512 : speed == 3 ? 64 : 8;
    xhci_name_to(x, d->ctl, sizeof d->ctl);
    for (char *c = d->ctl; *c; c++)
        if (*c == ' ')
            *c = '@';
    if (parent)
        ksnprintf(d->path, sizeof d->path, "%s.%u", parent->path, port);
    else
        ksnprintf(d->path, sizeof d->path, "%u", rootport);
    if (xhci_alloc_device(d) < 0) {
        kprintf("USB: %s: device on port %s could not be addressed\n", d->ctl, d->path);
        d->present = false;
        return -1;
    }
    uint8_t dd[18];
    if (get_descriptor(d, 1, 0, dd, 8) < 8) {
        mdelay(20);
        if (get_descriptor(d, 1, 0, dd, 8) < 8) {
            kprintf("USB: %s: device on port %s does not answer (speed %s)\n", d->ctl, d->path,
                    usb_speed_name(speed));
            xhci_free_device(d);
            d->present = false;
            return -1;
        }
    }
    uint16_t mps = speed >= 4 ? (uint16_t)(1u << MIN(dd[7], 15)) : dd[7];
    if (mps && mps != d->mps0 && mps >= 8 && mps <= 1024)
        xhci_fix_ep0(d, mps);
    int r = probe(d, dd);
    if (r < 0) {
        kprintf("USB: %s: device on port %s (%04x:%04x) could not be set up\n", d->ctl, d->path, d->vendor,
                d->product);
        if (!d->vendor) {
            xhci_free_device(d);
            d->present = false;
        }
    } else {
        kprintf("USB: %s port %s: %04x:%04x class %02x at %s, driver %s\n", d->ctl, d->path, d->vendor, d->product,
                d->dev_class, usb_speed_name(speed), d->driver[0] ? d->driver : "none");
    }
    usb_publish();
    return r;
}

/* The device behind a root port went away: forget it and everything behind it. */
void usb_remove_port(struct xhci *x, int rootport)
{
    for (int i = 0; i < MAX_DEVS; i++) {
        struct usb_dev *d = &devs[i];
        if (!d->present || d->xhc != x || d->rootport != rootport)
            continue;
        d->gone = true;
        kprintf("USB: %s port %s: %04x:%04x removed\n", d->ctl, d->path, d->vendor, d->product);
    }
    bool gone = false;
    for (int i = 0; i < MAX_DEVS; i++) {
        struct usb_dev *d = &devs[i];
        if (!d->present || d->xhc != x || d->rootport != rootport)
            continue;
        gone = true;
        hid_detach(d);
        msd_detach(d);
        bt_detach(d);
        xhci_free_device(d);
        d->present = false;
    }
    if (gone)
        audio_sound(SND_USB_OUT);                /* WP-293: one sound per unplug, however many devices sat behind the port */
    usb_publish();
}

void usb_poll(void)
{
    xhci_poll();
    hid_drain();
    bt_drain();
    usb_stat_publish();
}

void usb_deferred(void)
{
    if (in_deferred || !xhci_work_pending())
        return;
    in_deferred = true;
    xhci_deferred();
    in_deferred = false;
}
