/* USB device enumeration and the hub class driver. */
#include "usb.h"
#include "hw.h"
#include "lib.h"
#include "audio.h"

#define MAX_DEVS 16

static struct usb_dev devs[MAX_DEVS];
static int ndevs;
static uint8_t cfgbuf[1024];

int usb_device_count(void)
{
    return ndevs;
}

static int get_descriptor(struct usb_dev *d, uint8_t type, uint8_t index, void *buf, uint16_t len)
{
    return ehci_control(d, 0x80, 6, (uint16_t)((type << 8) | index), 0, buf, len);
}

static bool port_status(struct usb_dev *hub, int port, uint32_t *st)
{
    uint8_t b[4];
    if (ehci_control(hub, 0xA3, 0, 0, (uint16_t)port, b, 4) < 4)
        return false;
    *st = (uint32_t)b[0] | ((uint32_t)b[1] << 8) | ((uint32_t)b[2] << 16) | ((uint32_t)b[3] << 24);
    return true;
}

static void hub_attach(struct usb_dev *hub)
{
    if (hub->depth >= 4)
        return;
    uint8_t hd[16];
    if (ehci_control(hub, 0xA0, 6, 0x2900, 0, hd, sizeof hd) < 7) {
        boot_warn("USB: cannot read the hub descriptor");
        return;
    }
    int nports = hd[2];
    int power_ms = hd[5] * 2;
    for (int p = 1; p <= nports; p++)
        ehci_control(hub, 0x23, 3, 8, (uint16_t)p, NULL, 0);           /* SET_FEATURE(PORT_POWER) */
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
        ehci_control(hub, 0x23, 3, 4, (uint16_t)p, NULL, 0);           /* SET_FEATURE(PORT_RESET) */
        bool done = false;
        for (int i = 0; i < 50 && !done; i++) {
            mdelay(10);
            done = port_status(hub, p, &st) && (st & (1u << 20));      /* C_PORT_RESET */
        }
        ehci_control(hub, 0x23, 1, 20, (uint16_t)p, NULL, 0);          /* clear C_PORT_RESET */
        ehci_control(hub, 0x23, 1, 16, (uint16_t)p, NULL, 0);          /* clear C_PORT_CONNECTION */
        if (!done || !port_status(hub, p, &st) || !(st & 2))
            continue;
        if (!(st & (1u << 10))) {
            kprintf("USB: full/low-speed device on hub port %d ignored\n", p);
            continue;
        }
        mdelay(10);
        usb_enumerate(hub->hc, hub->depth + 1);
    }
}

/* A device was just reset: it answers at address 0 at high speed. */
int usb_enumerate(struct ehci *h, int depth)
{
    if (ndevs >= MAX_DEVS)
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
            return -1;
        }
    }
    uint16_t mps = dd[7] ? dd[7] : 64;
    uint8_t addr = ehci_next_address(h);
    if (!addr || ehci_control(&tmp, 0x00, 5, addr, 0, NULL, 0) < 0)
        return -1;
    mdelay(5);

    struct usb_dev *d = &devs[ndevs];
    memset(d, 0, sizeof *d);
    d->hc = h;
    d->addr = addr;
    d->mps0 = mps;
    d->depth = (uint8_t)depth;
    d->ep0 = ehci_ep_open(h, addr, 0, mps, true);
    if (!d->ep0 || get_descriptor(d, 1, 0, dd, 18) < 18)
        return -1;
    ndevs++;
    d->vendor = (uint16_t)(dd[8] | (dd[9] << 8));
    d->product = (uint16_t)(dd[10] | (dd[11] << 8));
    d->dev_class = dd[4];

    if (get_descriptor(d, 2, 0, cfgbuf, 9) < 9)
        return -1;
    int total = cfgbuf[2] | (cfgbuf[3] << 8);
    if (total > (int)sizeof cfgbuf)
        total = (int)sizeof cfgbuf;
    total = get_descriptor(d, 2, 0, cfgbuf, (uint16_t)total);
    if (total < 9)
        return -1;
    if (ehci_control(d, 0x00, 9, cfgbuf[5], 0, NULL, 0) < 0)          /* SET_CONFIGURATION */
        return -1;

    bool is_hub = d->dev_class == 9;
    int icls = -1, isub = -1, iproto = -1;
    uint8_t iface = 0, ep_in = 0, ep_out = 0, msd_iface = 0;
    uint16_t mps_in = 512, mps_out = 512;
    for (int off = 0; off + 2 <= total && cfgbuf[off] >= 2; off += cfgbuf[off]) {
        uint8_t type = cfgbuf[off + 1];
        if (type == 4 && off + 9 <= total) {
            iface = cfgbuf[off + 2];
            icls = cfgbuf[off + 5];
            isub = cfgbuf[off + 6];
            iproto = cfgbuf[off + 7];
            if (icls == 9)
                is_hub = true;
        } else if (type == 5 && off + 7 <= total && icls == 8 && isub == 6 && iproto == 0x50) {
            uint8_t ea = cfgbuf[off + 2], attr = cfgbuf[off + 3];
            uint16_t m = (uint16_t)(cfgbuf[off + 4] | (cfgbuf[off + 5] << 8));
            if ((attr & 3) == 2) {
                msd_iface = iface;
                if (ea & 0x80) {
                    ep_in = ea;
                    mps_in = m;
                } else {
                    ep_out = ea;
                    mps_out = m;
                }
            }
        }
    }

    if (is_hub) {
        boot_ok("USB: hub %04x:%04x", d->vendor, d->product);
        hub_attach(d);
    } else if (ep_in && ep_out) {
        msd_attach(d, msd_iface, ep_in, mps_in, ep_out, mps_out);
        audio_sound(SND_USB_IN);                                    /* WP-228: silent until a sound card exists */
    } else {
        kprintf("USB: device %04x:%04x (class %u) has no driver\n", d->vendor, d->product, d->dev_class);
    }
    return 0;
}
