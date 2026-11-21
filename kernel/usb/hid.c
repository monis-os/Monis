/* USB HID: boot keyboards, boot mice and report-protocol pointers (mice with a wheel, tablets).
 *
 * Reports arrive from the xHCI event handler (possibly inside a command wait), so hid_input() only
 * queues them; hid_drain() runs from the timer tick and turns them into the same events the PS/2
 * drivers produce: set 1 scancodes into keyboard_byte(), movement into gui_mouse(). */
#include "usb.h"
#include "drivers.h"
#include "gui.h"
#include "gfx.h"
#include "lib.h"
#include "arch.h"
#include "hw.h"

#define MAX_HID   8
#define QN        64
#define REP_MAX   32

enum { HK_KBD = 1, HK_BOOT_MOUSE, HK_POINTER };

struct fld {
    bool valid;
    bool rel;
    uint16_t off;                       /* bit offset in the report, after the report id byte if any */
    uint8_t size;
    int32_t lmin, lmax;
};

struct hid {
    bool active;
    uint8_t kind;
    struct usb_dev *dev;
    /* keyboard */
    uint8_t prev[8];
    uint8_t rep_key;
    uint64_t rep_next;
    /* report-protocol pointer */
    bool has_id;
    uint8_t id;
    struct fld x, y, wheel;
    uint16_t btn_off;
    uint8_t nbtn;
    uint8_t buttons;
};

static struct hid hids[MAX_HID];

static struct { struct hid *h; uint8_t len; uint8_t data[REP_MAX]; } q[QN];
static volatile unsigned qhead, qtail;

void hid_input(void *ctx, const uint8_t *data, int len)
{
    unsigned head = qhead;
    if (head - qtail >= QN || len <= 0)
        return;                                         /* queue full: drop the report */
    unsigned i = head % QN;
    q[i].h = ctx;
    q[i].len = (uint8_t)MIN(len, REP_MAX);
    memcpy(q[i].data, data, q[i].len);
    __sync_synchronize();
    qhead = head + 1;
}

/* ---- keyboard: HID usage ids to scancode set 1 (0x100 = with the 0xE0 prefix) ---- */

static const uint16_t usage_sc[0x65] = {
    [0x04] = 0x1E, 0x30, 0x2E, 0x20, 0x12, 0x21, 0x22, 0x23, 0x17, 0x24, 0x25, 0x26, 0x32,
    0x31, 0x18, 0x19, 0x10, 0x13, 0x1F, 0x14, 0x16, 0x2F, 0x11, 0x2D, 0x15, 0x2C,      /* a-z */
    [0x1E] = 0x02, 0x03, 0x04, 0x05, 0x06, 0x07, 0x08, 0x09, 0x0A, 0x0B,               /* 1-9, 0 */
    [0x28] = 0x1C, 0x01, 0x0E, 0x0F, 0x39, 0x0C, 0x0D, 0x1A, 0x1B, 0x2B, 0x2B, 0x27, 0x28, 0x29, 0x33, 0x34, 0x35,
    [0x39] = 0x3A,                                                                      /* caps lock */
    [0x3A] = 0x3B, 0x3C, 0x3D, 0x3E, 0x3F, 0x40, 0x41, 0x42, 0x43, 0x44, 0x57, 0x58,   /* F1-F12 */
    [0x47] = 0x46,                                                                      /* scroll lock */
    [0x49] = 0x152, 0x147, 0x149, 0x153, 0x14F, 0x151, 0x14D, 0x14B, 0x150, 0x148,     /* ins home pgup del end pgdn right left down up */
    [0x53] = 0x45, 0x135, 0x37, 0x4A, 0x4E, 0x11C,                                      /* numlock kp/ kp* kp- kp+ kpenter */
    [0x59] = 0x4F, 0x50, 0x51, 0x4B, 0x4C, 0x4D, 0x47, 0x48, 0x49, 0x52, 0x53,         /* kp1-9, kp0, kp. */
    [0x64] = 0x56,
};

static const uint16_t mod_sc[8] = { 0x1D, 0x2A, 0x38, 0x15B, 0x11D, 0x36, 0x138, 0x15C };

static void send_sc(uint16_t sc, bool release)
{
    if (sc & 0x100)
        keyboard_byte(0xE0);
    keyboard_byte((uint8_t)((sc & 0x7F) | (release ? 0x80 : 0)));
}

static void kbd_report(struct hid *h, const uint8_t *r, int len)
{
    if (len < 8)
        return;
    if (r[2] == 1 && r[3] == 1)
        return;                                         /* phantom state: too many keys */
    uint8_t pm = h->prev[0], nm = r[0];
    for (int i = 0; i < 8; i++)
        if ((pm ^ nm) & (1u << i))
            send_sc(mod_sc[i], !(nm & (1u << i)));
    for (int i = 2; i < 8; i++) {                       /* released */
        uint8_t k = h->prev[i];
        if (k < 4 || k >= 0x65)
            continue;
        bool still = false;
        for (int j = 2; j < 8; j++)
            still |= r[j] == k;
        if (!still && usage_sc[k]) {
            send_sc(usage_sc[k], true);
            if (h->rep_key == k)
                h->rep_key = 0;
        }
    }
    for (int i = 2; i < 8; i++) {                       /* pressed */
        uint8_t k = r[i];
        if (k < 4 || k >= 0x65)
            continue;
        bool was = false;
        for (int j = 2; j < 8; j++)
            was |= h->prev[j] == k;
        if (!was && usage_sc[k]) {
            send_sc(usage_sc[k], false);
            h->rep_key = k;
            h->rep_next = timer_ticks() + 500;
        }
    }
    memcpy(h->prev, r, 8);
}

/* ---- mice and pointers ---- */

static int accel(int d)
{
    return d; /* Raw 1:1 deltas; user-configurable sensitivity lives in gui.c (WINCTL_MOUSE_SENS) */
}

static int32_t get_bits(const uint8_t *r, int len, int off, int size, bool sign)
{
    uint32_t v = 0;
    for (int i = 0; i < size && i < 32; i++) {
        int b = off + i;
        if (b / 8 >= len)
            break;
        v |= (uint32_t)((r[b / 8] >> (b % 8)) & 1) << i;
    }
    if (sign && size < 32 && (v & (1u << (size - 1))))
        v |= ~0u << size;
    return (int32_t)v;
}

static uint8_t prev_dpi_btn;

static void check_dpi_buttons(uint8_t extra)
{
    uint8_t rising = extra & ~prev_dpi_btn;
    prev_dpi_btn = extra;
    if (rising & (1u << 0))      /* HID button 6 (index 5): DPI cycle / DPI+ */
        gui_cycle_mouse_sens(+1);
    else if (rising & (1u << 1)) /* HID button 7 (index 6): DPI- */
        gui_cycle_mouse_sens(-1);
}

static void boot_mouse_report(const uint8_t *r, int len)
{
    if (len < 3)
        return;
    check_dpi_buttons((r[0] >> 5) & 3u);
    gui_mouse(accel((int8_t)r[1]), accel((int8_t)r[2]), r[0] & 7);
    if (len >= 4 && (int8_t)r[3])
        gui_wheel(-(int8_t)r[3]);
}

static void pointer_report(struct hid *h, const uint8_t *r, int len)
{
    int base = 0;
    if (h->has_id) {
        if (len < 1 || r[0] != h->id)
            return;
        base = 8;
    }
    uint8_t b = 0, extra = 0;
    for (int i = 0; i < h->nbtn && i < 8; i++) {
        if (get_bits(r, len, base + h->btn_off + i, 1, false)) {
            if (i < 3)
                b |= (uint8_t)(1u << i);
            else if (i >= 5)
                extra |= (uint8_t)(1u << (i - 5));
        }
    }
    check_dpi_buttons(extra);
    int wheel = h->wheel.valid ? get_bits(r, len, base + h->wheel.off, h->wheel.size, true) : 0;
    if (h->x.rel) {
        int dx = get_bits(r, len, base + h->x.off, h->x.size, true);
        int dy = get_bits(r, len, base + h->y.off, h->y.size, true);
        gui_mouse(accel(dx), accel(dy), b);
    } else {
        int vx = get_bits(r, len, base + h->x.off, h->x.size, h->x.lmin < 0);
        int vy = get_bits(r, len, base + h->y.off, h->y.size, h->y.lmin < 0);
        int sw = fb_present() ? fb_width() : 1024, sh = fb_present() ? fb_height() : 768;
        int64_t rx = (int64_t)h->x.lmax - h->x.lmin + 1, ry = (int64_t)h->y.lmax - h->y.lmin + 1;
        int px = rx > 0 ? (int)(((int64_t)vx - h->x.lmin) * sw / rx) : 0;
        int py = ry > 0 ? (int)(((int64_t)vy - h->y.lmin) * sh / ry) : 0;
        gui_mouse_abs(px, py, b);
    }
    if (wheel)
        gui_wheel(-wheel);
    h->buttons = b;
}

/* A small report descriptor reader: finds X, Y, a wheel and the first buttons of the first report
 * that carries X and Y. Good enough for mice and tablets; anything stranger falls back to boot. */
static bool parse_pointer(struct hid *h, const uint8_t *d, int len)
{
    uint32_t usage_page = 0, rsize = 0, rcount = 0;
    int32_t lmin = 0, lmax = 0;
    uint32_t rid = 0;
    uint16_t pos[16];
    memset(pos, 0, sizeof pos);
    uint32_t usages[12];
    int nusage = 0;
    int32_t umin = -1, umax = -1;
    bool seen_id = false, found = false;
    uint32_t chosen = 0;
    struct fld x = { 0 }, y = { 0 }, w = { 0 };
    uint16_t btn_off = 0;
    int nbtn = 0;

    for (int i = 0; i < len;) {
        uint8_t b = d[i];
        if (b == 0xFE) {
            i += 3 + (i + 1 < len ? d[i + 1] : 0);
            continue;
        }
        int sz = b & 3;
        if (sz == 3)
            sz = 4;
        int type = (b >> 2) & 3, tag = b >> 4;
        if (i + 1 + sz > len)
            break;
        int32_t v = 0;
        for (int k = 0; k < sz; k++)
            v |= (int32_t)d[i + 1 + k] << (8 * k);
        int32_t sv = v;
        if (sz && sz < 4 && (v & (1 << (8 * sz - 1))))
            sv = v | (int32_t)(~0u << (8 * sz));
        i += 1 + sz;

        if (type == 1) {                                /* global */
            switch (tag) {
            case 0: usage_page = (uint32_t)v; break;
            case 1: lmin = sv; break;
            case 2: lmax = lmin >= 0 ? v : sv; break;
            case 7: rsize = (uint32_t)v; break;
            case 8:
                rid = (uint32_t)v & 0xFF;
                seen_id = true;
                break;
            case 9: rcount = (uint32_t)v; break;
            default: break;
            }
        } else if (type == 2) {                         /* local */
            if (tag == 0 && nusage < 12)
                usages[nusage++] = (uint32_t)v | (usage_page << 16);
            else if (tag == 1)
                umin = v;
            else if (tag == 2)
                umax = v;
        } else if (type == 0) {                         /* main */
            if (tag == 8) {                             /* Input */
                uint32_t id16 = rid < 16 ? rid : 15;
                bool constant = v & 1, variable = v & 2, relative = v & 4;
                for (uint32_t f = 0; f < rcount; f++) {
                    uint32_t u = 0;
                    if (nusage) {
                        u = usages[f < (uint32_t)nusage ? f : nusage - 1];
                    } else if (umin >= 0 && umax >= umin) {
                        u = (uint32_t)(umin + (int32_t)f) | (usage_page << 16);
                        if ((int32_t)f > umax - umin)
                            u = 0;
                    }
                    if (!constant && variable && (!found || chosen == rid)) {
                        struct fld fl = { true, relative, (uint16_t)(pos[id16] + f * rsize), (uint8_t)rsize, lmin, lmax };
                        if (u == 0x00010030 && !x.valid)
                            x = fl;
                        else if (u == 0x00010031 && !y.valid)
                            y = fl;
                        else if (u == 0x00010038 && !w.valid)
                            w = fl;
                        else if ((u >> 16) == 9 && nbtn < 8 && rsize == 1) {
                            if (!nbtn)
                                btn_off = fl.off;
                            if (fl.off == btn_off + nbtn)
                                nbtn++;
                        }
                        if (x.valid && y.valid && !found) {
                            found = true;
                            chosen = rid;
                        }
                    }
                }
                pos[id16] = (uint16_t)(pos[id16] + rcount * rsize);
            }
            if (tag == 8 || tag == 9 || tag == 0xB || tag == 0xA || tag == 0xC) {
                nusage = 0;
                umin = umax = -1;
            }
        }
    }
    if (!found || !x.size || !y.size)
        return false;
    h->x = x;
    h->y = y;
    h->wheel = w;
    h->btn_off = btn_off;
    h->nbtn = (uint8_t)nbtn;
    h->has_id = seen_id && chosen != 0;
    h->id = (uint8_t)chosen;
    return true;
}

/* ---- drain / repeat / attach ---- */

/* The panic screen, interrupts off: poll the controllers and look at keyboard reports only.
 * Returns 'r' or 'd' when that key was newly pressed, else 0. Takes no lock (xhci_poll only
 * try-locks the event ring) and touches nothing but the report queue. */
int hid_panic_poll(void)
{
    int key = 0;
    xhci_poll();
    while (qtail != qhead) {
        unsigned i = qtail % QN;
        struct hid *h = q[i].h;
        const uint8_t *r = q[i].data;
        int len = q[i].len;
        qtail++;
        if (!h || !h->active || h->kind != HK_KBD || len < 8)
            continue;
        for (int k = 2; k < 8; k++) {
            if (r[k] != 0x15 && r[k] != 0x07)
                continue;
            bool was = false;
            for (int j = 2; j < 8; j++)
                was |= h->prev[j] == r[k];
            if (!was)
                key = r[k] == 0x15 ? 'r' : 'd';
        }
        memcpy(h->prev, r, 8);
    }
    return key;
}

void hid_drain(void)
{
    while (qtail != qhead) {
        unsigned i = qtail % QN;
        struct hid *h = q[i].h;
        uint8_t buf[REP_MAX];
        int len = q[i].len;
        memcpy(buf, q[i].data, (size_t)len);
        qtail++;
        if (!h || !h->active)
            continue;
        if (h->kind == HK_KBD)
            kbd_report(h, buf, len);
        else if (h->kind == HK_BOOT_MOUSE)
            boot_mouse_report(buf, len);
        else
            pointer_report(h, buf, len);
    }
    uint64_t now = 0;
    for (int i = 0; i < MAX_HID; i++) {
        struct hid *h = &hids[i];
        if (!h->active || h->kind != HK_KBD || !h->rep_key)
            continue;
        if (!now)
            now = timer_ticks();
        if (now >= h->rep_next) {
            send_sc(usage_sc[h->rep_key], false);
            h->rep_next = now + 33;
        }
    }
}

void hid_detach(struct usb_dev *d)
{
    for (int i = 0; i < MAX_HID; i++) {
        if (hids[i].active && hids[i].dev == d) {
            if (hids[i].kind == HK_KBD && hids[i].rep_key)
                send_sc(usage_sc[hids[i].rep_key], true);
            hids[i].active = false;
            kprintf("USB HID: %s interface removed\n", d->path);
        }
    }
}

int hid_attach(struct usb_dev *d, uint8_t iface, uint8_t sub, uint8_t proto, struct usb_ep *ep, uint8_t ep_addr,
               uint8_t mps, const uint8_t *hid_desc, bool *used_ep)
{
    (void)ep_addr;
    if (used_ep)
        *used_ep = false;
    struct hid *h = NULL;
    for (int i = 0; i < MAX_HID && !h; i++)
        if (!hids[i].active)
            h = &hids[i];
    if (!h) {
        kprintf("USB HID: too many HID interfaces, ignoring one of %04x:%04x\n", d->vendor, d->product);
        return -1;
    }
    memset(h, 0, sizeof *h);
    h->dev = d;
    if (proto == 1) {
        h->kind = HK_KBD;
        if (sub == 1)
            usb_control(d, 0x21, 0x0B, 0, iface, NULL, 0);          /* SET_PROTOCOL(boot) */
        usb_control(d, 0x21, 0x0A, 0, iface, NULL, 0);              /* SET_IDLE(0): report changes only */
    } else {
        bool parsed = false;
        if (hid_desc && hid_desc[6] == 0x22) {
            static uint8_t rd[512];
            int rlen = hid_desc[7] | (hid_desc[8] << 8);
            if (rlen > (int)sizeof rd)
                rlen = (int)sizeof rd;
            int got = rlen > 0 ? usb_control(d, 0x81, 6, 0x2200, iface, rd, (uint16_t)rlen) : -1;
            if (got > 0)
                parsed = parse_pointer(h, rd, got);
        }
        if (parsed) {
            h->kind = HK_POINTER;
            usb_control(d, 0x21, 0x0B, 1, iface, NULL, 0);          /* SET_PROTOCOL(report): firmware may have left boot mode on */
            usb_control(d, 0x21, 0x0A, 0, iface, NULL, 0);
            kprintf("USB HID: %s pointer: x %s %u bits, y %s, wheel %s, %u buttons\n", d->path,
                    h->x.rel ? "relative" : "absolute", h->x.size, h->y.rel ? "relative" : "absolute",
                    h->wheel.valid ? "yes" : "no", h->nbtn);
        } else if (sub == 1 && proto == 2) {
            h->kind = HK_BOOT_MOUSE;
            usb_control(d, 0x21, 0x0B, 0, iface, NULL, 0);          /* SET_PROTOCOL(boot) */
            usb_control(d, 0x21, 0x0A, 0, iface, NULL, 0);
        } else {
            kprintf("USB HID: %s interface %u (subclass %u protocol %u) is not a keyboard or pointer\n", d->path,
                    iface, sub, proto);
            return -1;
        }
    }
    h->active = true;
    uint8_t len = mps > REP_MAX ? REP_MAX : mps;
    if (xhci_int_start(d, ep, h, len) < 0) {
        h->active = false;
        kprintf("USB HID: %s cannot start the interrupt endpoint\n", d->path);
        return -1;
    }
    if (used_ep)
        *used_ep = true;
    kprintf("USB HID: %s %s ready (%04x:%04x)\n", d->path,
            h->kind == HK_KBD ? "keyboard" : h->kind == HK_BOOT_MOUSE ? "boot mouse" : "pointer", d->vendor,
            d->product);
    return 0;
}
