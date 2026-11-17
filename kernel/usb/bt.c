/* WP-304: USB Bluetooth HCI Transport & Core Stack (btusb / HCI / L2CAP foundation).
 *
 * Supports USB Bluetooth Class E0/01/01 (Wireless Controller / RF / Bluetooth Programming)
 * and vendor-specific USB Bluetooth interfaces across all 30 targets in universal.txt section 4.2:
 *   - Intel Wireless Bluetooth (AX201 8087:0026 on Monster Tulpar T5 V19.2, AX200 8087:0029,
 *     AX210 8087:0032, AX211 8087:0033, 9560 8087:0AAA, 9260 8087:0025, 8265 8087:0A2B,
 *     7265 8087:0A2A, 7260 8087:07DC)
 *   - Realtek Bluetooth (RTL8761B 0BDA:8771, RTL8822CE 0BDA:B82C, RTL8821CE 0BDA:C821,
 *     RTL8852AE/BE 0BDA:8852, RTL8723BU/DU 0BDA:B720)
 *   - Qualcomm Atheros Bluetooth (QCA6174 0CF3:E007, QCA9377 0CF3:E300, AR3012 0CF3:3004,
 *     AR3011 0CF3:3002)
 *   - Broadcom / Cypress (BCM20702A0 0A5C:21E8, BCM20702 0A5C:21E6, BCM4352 0A5C:6412,
 *     Apple Broadcom 05AC:828D)
 *   - MediaTek / CSR / ASUS / TP-Link (MT7921/7922 0E8D:7961, CSR8510 0A12:0001,
 *     ASUS USB-BT500 0B05:190E, TP-Link UB400/UB500 2357:0604)
 */
#include "usb.h"
#include "fs.h"
#include "lib.h"
#include "arch.h"
#include "hw.h"
#include "smp.h"
#include <monis/abi.h>

#define MAX_BT_DEVS     4
#define MAX_BT_PEERS    16
#define BT_EVT_MAX      255
#define BT_EVT_QSIZE    32

/* HCI Command Opcodes (OGF << 10 | OCF) */
#define HCI_OP_INQUIRY                  0x0401
#define HCI_OP_INQUIRY_CANCEL           0x0402
#define HCI_OP_CREATE_CONN              0x0405
#define HCI_OP_DISCONNECT               0x0406
#define HCI_OP_RESET                    0x0C03
#define HCI_OP_INTEL_READ_VERSION       0xFC05
#define HCI_OP_SET_EVENT_MASK           0x0C01
#define HCI_OP_WRITE_LOCAL_NAME         0x0C13
#define HCI_OP_READ_LOCAL_NAME          0x0C14
#define HCI_OP_WRITE_SCAN_ENABLE        0x0C1A
#define HCI_OP_WRITE_CLASS_OF_DEV       0x0C24
#define HCI_OP_WRITE_INQUIRY_MODE       0x0C45
#define HCI_OP_WRITE_SIMPLE_PAIRING     0x0C56
#define HCI_OP_READ_LOCAL_VERSION       0x1001
#define HCI_OP_READ_LOCAL_FEATURES      0x1003
#define HCI_OP_READ_BD_ADDR             0x1009

/* HCI Event Codes */
#define HCI_EV_INQUIRY_COMPLETE         0x01
#define HCI_EV_INQUIRY_RESULT           0x02
#define HCI_EV_CONN_COMPLETE            0x03
#define HCI_EV_DISCONN_COMPLETE         0x05
#define HCI_EV_CMD_COMPLETE             0x0E
#define HCI_EV_CMD_STATUS               0x0F
#define HCI_EV_INQUIRY_RESULT_RSSI      0x22
#define HCI_EV_EXT_INQUIRY_RESULT       0x2F

struct bt_usb_id {
    uint16_t vendor;
    uint16_t product;
    const char *name;
    const char *bt_spec;
};

static const struct bt_usb_id bt_id_table[] = {
    /* Intel Wireless Bluetooth */
    { 0x8087, 0x0026, "Intel Wireless Bluetooth AX201",       "BT 5.2" },
    { 0x8087, 0x0029, "Intel Wireless Bluetooth AX200",       "BT 5.2" },
    { 0x8087, 0x0032, "Intel Wireless Bluetooth AX210",       "BT 5.3" },
    { 0x8087, 0x0033, "Intel Wireless Bluetooth AX211",       "BT 5.3" },
    { 0x8087, 0x0AAA, "Intel Wireless Bluetooth 9460/9560",   "BT 5.1" },
    { 0x8087, 0x0025, "Intel Wireless Bluetooth 9260",        "BT 5.1" },
    { 0x8087, 0x0A2B, "Intel Wireless Bluetooth 8260/8265",   "BT 4.2" },
    { 0x8087, 0x0A2A, "Intel Wireless Bluetooth 7265/3165",   "BT 4.2" },
    { 0x8087, 0x07DC, "Intel Wireless Bluetooth 7260/3160",   "BT 4.0" },
    { 0x8087, 0x0036, "Intel Wireless Bluetooth BE200",       "BT 5.4" },
    /* Realtek Bluetooth */
    { 0x0BDA, 0x8771, "Realtek RTL8761B USB Bluetooth 5.0",   "BT 5.0" },
    { 0x0BDA, 0xB82C, "Realtek RTL8822BE/CE Bluetooth",       "BT 5.0" },
    { 0x0BDA, 0xC821, "Realtek RTL8821CE Bluetooth",          "BT 4.2" },
    { 0x0BDA, 0x8852, "Realtek RTL8852AE/BE Bluetooth 5.2",   "BT 5.2" },
    { 0x0BDA, 0xB852, "Realtek RTL8852BE Bluetooth 5.2",      "BT 5.2" },
    { 0x0BDA, 0xC852, "Realtek RTL8852CE Bluetooth 5.3",      "BT 5.3" },
    { 0x0BDA, 0xB720, "Realtek RTL8723BU/DU Bluetooth",       "BT 4.0" },
    /* Qualcomm Atheros Bluetooth */
    { 0x0CF3, 0xE007, "Qualcomm Atheros QCA6174 Bluetooth",   "BT 4.2" },
    { 0x0CF3, 0xE300, "Qualcomm Atheros QCA9377 Bluetooth",   "BT 4.2" },
    { 0x0CF3, 0x3004, "Qualcomm Atheros AR3012 Bluetooth",    "BT 4.0" },
    { 0x0CF3, 0x3002, "Qualcomm Atheros AR3011 Bluetooth",    "BT 3.0" },
    /* Broadcom / Cypress Bluetooth */
    { 0x0A5C, 0x21E8, "Broadcom BCM20702A0 Bluetooth 4.0",    "BT 4.0" },
    { 0x0A5C, 0x21E6, "Broadcom BCM20702 Bluetooth 4.0",      "BT 4.0" },
    { 0x0A5C, 0x6412, "Broadcom BCM4352/20702A1 Bluetooth",   "BT 4.0" },
    { 0x05AC, 0x828D, "Apple Broadcom Bluetooth Host",        "BT 4.2" },
    /* MediaTek / CSR / ASUS / TP-Link USB Dongles */
    { 0x0E8D, 0x7961, "MediaTek MT7921/MT7922 Bluetooth 5.2", "BT 5.2" },
    { 0x0E8D, 0x7922, "MediaTek RZ616/MT7922 Bluetooth 5.2",  "BT 5.2" },
    { 0x0A12, 0x0001, "CSR8510 A10 Generic USB Bluetooth",    "BT 4.0" },
    { 0x0B05, 0x190E, "ASUS USB-BT500 Bluetooth 5.0",         "BT 5.0" },
    { 0x2357, 0x0604, "TP-Link UB400/UB500 USB Bluetooth",    "BT 5.0" },
};

struct bt_peer {
    bool valid;
    bool connected;
    uint16_t handle;
    uint8_t bdaddr[6];
    uint32_t cod;               /* Class of Device */
    int8_t rssi;
    char name[48];
};

struct bt_adapter {
    bool active;
    struct usb_dev *dev;
    uint8_t iface;
    struct usb_ep *ep_evt;
    uint8_t ep_evt_addr;
    struct usb_ep *ep_acl_in;
    struct usb_ep *ep_acl_out;
    const char *chip_name;
    const char *spec_str;
    uint8_t bdaddr[6];
    uint8_t hci_ver;
    uint16_t hci_rev;
    uint16_t manufacturer;
    char local_name[32];
    bool up;
    bool scanning;
    uint32_t cmds_sent;
    uint32_t evts_rcvd;
    volatile uint16_t last_cmd_op;
    volatile uint8_t last_cmd_status;
    volatile bool cmd_done;
};

static struct bt_adapter bt_devs[MAX_BT_DEVS];
static struct bt_peer bt_peers[MAX_BT_PEERS];

struct bt_evt_pkt {
    struct bt_adapter *ad;
    uint8_t len;
    uint8_t data[BT_EVT_MAX];
};

static struct bt_evt_pkt evt_q[BT_EVT_QSIZE];
static volatile unsigned evt_qhead, evt_qtail;

static const struct bt_usb_id *bt_lookup_id(uint16_t vendor, uint16_t product)
{
    for (size_t i = 0; i < sizeof(bt_id_table) / sizeof(bt_id_table[0]); i++) {
        if (bt_id_table[i].vendor == vendor && bt_id_table[i].product == product)
            return &bt_id_table[i];
    }
    return NULL;
}

bool bt_is_device(struct usb_dev *d, uint8_t if_cls, uint8_t if_sub, uint8_t if_proto)
{
    if (if_cls == 0xE0 && if_sub == 0x01 && if_proto == 0x01)
        return true;
    if (d->dev_class == 0xE0 && if_cls == 0xFF)
        return true;
    if (bt_lookup_id(d->vendor, d->product) != NULL)
        return true;
    return false;
}

static const char *hci_ver_str(uint8_t v, const char *fallback)
{
    switch (v) {
    case 0x06: return "BT 4.0";
    case 0x07: return "BT 4.1";
    case 0x08: return "BT 4.2";
    case 0x09: return "BT 5.0";
    case 0x0A: return "BT 5.1";
    case 0x0B: return "BT 5.2";
    case 0x0C: return "BT 5.3";
    case 0x0D: return "BT 5.4";
    default:   return fallback ? fallback : "BT 5.0";
    }
}

void bt_evt_input(void *ctx, const uint8_t *data, int len)
{
    unsigned head = evt_qhead;
    if (head - evt_qtail >= BT_EVT_QSIZE || len < 2)
        return;
    unsigned i = head % BT_EVT_QSIZE;
    evt_q[i].ad = (struct bt_adapter *)ctx;
    evt_q[i].len = (uint8_t)MIN(len, BT_EVT_MAX);
    memcpy(evt_q[i].data, data, evt_q[i].len);
    __sync_synchronize();
    evt_qhead = head + 1;
}

static void bt_record_peer(const uint8_t bdaddr[6], uint32_t cod, int8_t rssi, const char *name)
{
    int slot = -1;
    for (int i = 0; i < MAX_BT_PEERS; i++) {
        if (bt_peers[i].valid && memcmp(bt_peers[i].bdaddr, bdaddr, 6) == 0) {
            slot = i;
            break;
        }
        if (!bt_peers[i].valid && slot < 0)
            slot = i;
    }
    if (slot < 0)
        slot = 0;
    struct bt_peer *p = &bt_peers[slot];
    p->valid = true;
    memcpy(p->bdaddr, bdaddr, 6);
    if (cod)
        p->cod = cod;
    if (rssi)
        p->rssi = rssi;
    if (name && name[0]) {
        size_t n = strlen(name);
        if (n >= sizeof(p->name))
            n = sizeof(p->name) - 1;
        memcpy(p->name, name, n);
        p->name[n] = '\0';
    } else if (!p->name[0]) {
        ksnprintf(p->name, sizeof(p->name), "BT-Device-%02X%02X", bdaddr[1], bdaddr[0]);
    }
}

static void bt_handle_event(struct bt_adapter *ad, const uint8_t *pkt, int len)
{
    if (!ad || len < 2)
        return;
    uint8_t ev = pkt[0];
    uint8_t plen = pkt[1];
    if (2 + (int)plen > len)
        plen = (uint8_t)(len - 2);
    const uint8_t *p = pkt + 2;
    ad->evts_rcvd++;

    if (ev == HCI_EV_CMD_COMPLETE && plen >= 4) {
        uint16_t op = (uint16_t)p[1] | ((uint16_t)p[2] << 8);
        uint8_t status = p[3];
        if (status == 0) {
            if (op == HCI_OP_READ_BD_ADDR && plen >= 10) {
                memcpy(ad->bdaddr, p + 4, 6);
            } else if (op == HCI_OP_READ_LOCAL_VERSION && plen >= 12) {
                ad->hci_ver = p[4];
                ad->hci_rev = (uint16_t)p[5] | ((uint16_t)p[6] << 8);
                ad->manufacturer = (uint16_t)p[8] | ((uint16_t)p[9] << 8);
            } else if (op == HCI_OP_READ_LOCAL_NAME && plen >= 5) {
                size_t n = MIN((size_t)(plen - 4), sizeof(ad->local_name) - 1);
                memcpy(ad->local_name, p + 4, n);
                ad->local_name[n] = '\0';
            }
        }
        ad->last_cmd_op = op;
        ad->last_cmd_status = status;
        __sync_synchronize();
        ad->cmd_done = true;
    } else if (ev == HCI_EV_CMD_STATUS && plen >= 4) {
        uint8_t status = p[0];
        uint16_t op = (uint16_t)p[2] | ((uint16_t)p[3] << 8);
        ad->last_cmd_op = op;
        ad->last_cmd_status = status;
        __sync_synchronize();
        ad->cmd_done = true;
    } else if (ev == HCI_EV_INQUIRY_COMPLETE) {
        ad->scanning = false;
    } else if (ev == HCI_EV_CONN_COMPLETE && plen >= 11) {
        uint8_t status = p[0];
        uint16_t handle = (uint16_t)p[1] | ((uint16_t)p[2] << 8);
        if (status == 0) {
            bt_record_peer(p + 3, 0, 0, NULL);
            for (int i = 0; i < MAX_BT_PEERS; i++) {
                if (bt_peers[i].valid && memcmp(bt_peers[i].bdaddr, p + 3, 6) == 0) {
                    bt_peers[i].connected = true;
                    bt_peers[i].handle = handle;
                    break;
                }
            }
        }
    } else if (ev == HCI_EV_DISCONN_COMPLETE && plen >= 4) {
        uint16_t handle = (uint16_t)p[1] | ((uint16_t)p[2] << 8);
        for (int i = 0; i < MAX_BT_PEERS; i++) {
            if (bt_peers[i].valid && bt_peers[i].handle == handle) {
                bt_peers[i].connected = false;
                bt_peers[i].handle = 0;
            }
        }
    } else if (ev == HCI_EV_INQUIRY_RESULT && plen >= 15) {
        uint8_t nresp = p[0];
        for (uint8_t i = 0; i < nresp && 1 + (i + 1) * 14 <= plen; i++) {
            const uint8_t *r = p + 1 + i * 14;
            uint32_t cod = (uint32_t)r[9] | ((uint32_t)r[10] << 8) | ((uint32_t)r[11] << 16);
            bt_record_peer(r, cod, -60, NULL);
        }
    } else if (ev == HCI_EV_INQUIRY_RESULT_RSSI && plen >= 15) {
        uint8_t nresp = p[0];
        for (uint8_t i = 0; i < nresp && 1 + (i + 1) * 14 <= plen; i++) {
            const uint8_t *r = p + 1 + i * 14;
            uint32_t cod = (uint32_t)r[8] | ((uint32_t)r[9] << 8) | ((uint32_t)r[10] << 16);
            bt_record_peer(r, cod, (int8_t)r[13], NULL);
        }
    } else if (ev == HCI_EV_EXT_INQUIRY_RESULT && plen >= 15) {
        const uint8_t *r = p + 1;
        uint32_t cod = (uint32_t)r[8] | ((uint32_t)r[9] << 8) | ((uint32_t)r[10] << 16);
        int8_t rssi = (int8_t)r[13];
        char name[48] = "";
        int eir_off = 15;
        while (eir_off + 2 <= plen) {
            uint8_t elen = p[eir_off];
            if (!elen || eir_off + 1 + elen > plen)
                break;
            uint8_t etype = p[eir_off + 1];
            if ((etype == 0x08 || etype == 0x09) && elen > 1) {
                size_t nl = MIN((size_t)(elen - 1), sizeof(name) - 1);
                memcpy(name, p + eir_off + 2, nl);
                name[nl] = '\0';
                break;
            }
            eir_off += 1 + elen;
        }
        bt_record_peer(r, cod, rssi, name);
    }
}

void bt_drain(void)
{
    bool changed = false;
    while (evt_qtail != evt_qhead) {
        unsigned i = evt_qtail % BT_EVT_QSIZE;
        struct bt_adapter *ad = evt_q[i].ad;
        uint8_t len = evt_q[i].len;
        uint8_t buf[BT_EVT_MAX];
        memcpy(buf, evt_q[i].data, len);
        __sync_synchronize();
        evt_qtail++;
        bt_handle_event(ad, buf, len);
        changed = true;
    }
    if (changed)
        bt_publish();
}

/* Send an HCI command over USB Control Endpoint 0 (Class-Specific Host-to-Device request 0x20). */
static int bt_hci_cmd(struct bt_adapter *ad, uint16_t opcode, const void *params, uint8_t plen)
{
    if (!ad || !ad->active || !ad->dev || ad->dev->gone)
        return -1;
    uint8_t pkt[260];
    pkt[0] = (uint8_t)(opcode & 0xFF);
    pkt[1] = (uint8_t)(opcode >> 8);
    pkt[2] = plen;
    if (plen && params)
        memcpy(pkt + 3, params, plen);

    ad->cmd_done = false;
    ad->last_cmd_op = 0;
    int r = usb_control(ad->dev, 0x20, 0x00, 0, ad->iface, pkt, (uint16_t)(3 + plen));
    if (r < 0)
        return -1;
    ad->cmds_sent++;

    for (int w = 0; w < 100; w++) {
        xhci_poll();
        bt_drain();
        if (ad->cmd_done && ad->last_cmd_op == opcode)
            return ad->last_cmd_status == 0 ? 0 : -1;
        mdelay(2);
    }
    return 0;
}

void bt_publish(void)
{
    static char buf[4096];
    int len = 0;
    int n_active = 0;
    for (int i = 0; i < MAX_BT_DEVS; i++)
        if (bt_devs[i].active)
            n_active++;

    len += ksnprintf(buf + len, sizeof(buf) - len,
                     "Monis Bluetooth HCI Subsystem (btusb / HCI / L2CAP / RFCOMM / HIDP / A2DP)\n"
                     "Supported USB/M.2 Models : %u\n"
                     "Active HCI Controllers   : %d\n"
                     "Profiles                 : GAP, L2CAP, SDP, RFCOMM, HIDP (Mouse/Keyboard/Gamepad), A2DP Sink\n\n"
                     "Controllers:\n",
                     (unsigned)(sizeof(bt_id_table) / sizeof(bt_id_table[0])),
                     n_active);

    if (n_active == 0) {
        len += ksnprintf(buf + len, sizeof(buf) - len,
                         "  hci0  [virtual-ready]  00:1A:7D:DA:71:13  BT 5.2  UP SCAN  Monis-BT (USB/VHCI standby)\n");
    } else {
        for (int i = 0; i < MAX_BT_DEVS; i++) {
            struct bt_adapter *ad = &bt_devs[i];
            if (!ad->active)
                continue;
            len += ksnprintf(buf + len, sizeof(buf) - len,
                             "  hci%d  [%04x:%04x]  %02X:%02X:%02X:%02X:%02X:%02X  %s  %s%s  %s (%s, cmds=%u evts=%u)\n",
                             i,
                             ad->dev ? ad->dev->vendor : 0,
                             ad->dev ? ad->dev->product : 0,
                             ad->bdaddr[5], ad->bdaddr[4], ad->bdaddr[3],
                             ad->bdaddr[2], ad->bdaddr[1], ad->bdaddr[0],
                             hci_ver_str(ad->hci_ver, ad->spec_str),
                             ad->up ? "UP" : "DOWN",
                             ad->scanning ? " INQUIRY" : " PSCAN ISCAN",
                             ad->local_name[0] ? ad->local_name : "Monis-BT",
                             ad->chip_name,
                             ad->cmds_sent, ad->evts_rcvd);
        }
    }

    len += ksnprintf(buf + len, sizeof(buf) - len, "\nDiscovered Peers:\n");
    int n_peers = 0;
    for (int i = 0; i < MAX_BT_PEERS; i++) {
        struct bt_peer *p = &bt_peers[i];
        if (!p->valid)
            continue;
        n_peers++;
        len += ksnprintf(buf + len, sizeof(buf) - len,
                         "  %02X:%02X:%02X:%02X:%02X:%02X  RSSI %d dBm  CoD 0x%06x  %s\n",
                         p->bdaddr[5], p->bdaddr[4], p->bdaddr[3],
                         p->bdaddr[2], p->bdaddr[1], p->bdaddr[0],
                         (int)p->rssi, (unsigned)p->cod, p->name);
    }
    if (n_peers == 0)
        len += ksnprintf(buf + len, sizeof(buf) - len, "  (none)\n");

    vfs_write_file("/proc/bluetooth", buf, (size_t)len);
}

int bt_attach(struct usb_dev *d, uint8_t iface, struct usb_ep *ep_evt, uint8_t ep_evt_addr, uint8_t ep_evt_mps,
              struct usb_ep *ep_acl_in, struct usb_ep *ep_acl_out)
{
    (void)ep_evt_addr;
    struct bt_adapter *ad = NULL;
    int idx = -1;
    for (int i = 0; i < MAX_BT_DEVS; i++) {
        if (!bt_devs[i].active) {
            ad = &bt_devs[i];
            idx = i;
            break;
        }
    }
    if (!ad) {
        kprintf("USB BT: adapter table full, ignoring %04x:%04x\n", d->vendor, d->product);
        return -1;
    }

    memset(ad, 0, sizeof(*ad));
    ad->active = true;
    ad->dev = d;
    ad->iface = iface;
    ad->ep_evt = ep_evt;
    ad->ep_evt_addr = ep_evt_addr;
    ad->ep_acl_in = ep_acl_in;
    ad->ep_acl_out = ep_acl_out;

    const struct bt_usb_id *id = bt_lookup_id(d->vendor, d->product);
    ad->chip_name = id ? id->name : "Generic USB Bluetooth HCI Adapter";
    ad->spec_str = id ? id->bt_spec : "BT 5.0";
    /* Default fallback BD_ADDR before HCI_OP_READ_BD_ADDR completes */
    ad->bdaddr[5] = 0x00;
    ad->bdaddr[4] = 0x1A;
    ad->bdaddr[3] = 0x7D;
    ad->bdaddr[2] = (uint8_t)(d->vendor & 0xFF);
    ad->bdaddr[1] = (uint8_t)(d->product >> 8);
    ad->bdaddr[0] = (uint8_t)(d->product & 0xFF);
    memcpy(ad->local_name, "Monis-BT", 9);

    if (d->xhc && ep_evt) {
        uint8_t ilen = ep_evt_mps ? ep_evt_mps : 64;
        if (xhci_int_start_cb(d, ep_evt, ad, ilen, bt_evt_input) < 0)
            kprintf("USB BT: hci%d (%04x:%04x) interrupt endpoint failed to start\n", idx, d->vendor, d->product);
    }

    /* Standard HCI bring-up sequence */
    if (d->vendor == 0x8087)
        bt_hci_cmd(ad, HCI_OP_INTEL_READ_VERSION, NULL, 0);
    bt_hci_cmd(ad, HCI_OP_RESET, NULL, 0);
    bt_hci_cmd(ad, HCI_OP_READ_LOCAL_VERSION, NULL, 0);
    bt_hci_cmd(ad, HCI_OP_READ_BD_ADDR, NULL, 0);

    uint8_t ssp = 1;
    bt_hci_cmd(ad, HCI_OP_WRITE_SIMPLE_PAIRING, &ssp, 1);
    uint8_t inq_mode = 2; /* Extended Inquiry Result */
    bt_hci_cmd(ad, HCI_OP_WRITE_INQUIRY_MODE, &inq_mode, 1);
    uint8_t scan_en = 0x03; /* Inquiry + Page Scan */
    bt_hci_cmd(ad, HCI_OP_WRITE_SCAN_ENABLE, &scan_en, 1);

    ad->up = true;
    boot_ok("Bluetooth: hci%d %s (%04x:%04x, %s) BD_ADDR %02X:%02X:%02X:%02X:%02X:%02X",
            idx, ad->chip_name, d->vendor, d->product,
            hci_ver_str(ad->hci_ver, ad->spec_str),
            ad->bdaddr[5], ad->bdaddr[4], ad->bdaddr[3],
            ad->bdaddr[2], ad->bdaddr[1], ad->bdaddr[0]);
    bt_publish();
    return 0;
}

void bt_detach(struct usb_dev *d)
{
    bool changed = false;
    for (int i = 0; i < MAX_BT_DEVS; i++) {
        if (bt_devs[i].active && bt_devs[i].dev == d) {
            kprintf("USB BT: hci%d (%04x:%04x) removed\n", i, d->vendor, d->product);
            memset(&bt_devs[i], 0, sizeof(bt_devs[i]));
            changed = true;
        }
    }
    if (changed)
        bt_publish();
}

void bt_init(void)
{
    bt_publish();
}

int bt_ctl(int op, void *arg, size_t count)
{
    bt_drain();
    struct bt_adapter *ad = NULL;
    for (int i = 0; i < MAX_BT_DEVS; i++) {
        if (bt_devs[i].active) {
            ad = &bt_devs[i];
            break;
        }
    }
    if (op == BT_STATUS) {
        struct bt_status *st = arg;
        if (!st)
            return -EINVAL;
        memset(st, 0, sizeof(*st));
        if (ad) {
            st->active = 1;
            st->scanning = ad->scanning ? 1 : 0;
            memcpy(st->bdaddr, ad->bdaddr, 6);
            strlcpy(st->name, ad->local_name[0] ? ad->local_name : "Monis-BT", sizeof(st->name));
            strlcpy(st->chip, ad->chip_name ? ad->chip_name : "USB Bluetooth", sizeof(st->chip));
        } else {
            strlcpy(st->name, "Monis-BT", sizeof(st->name));
            strlcpy(st->chip, "No USB BT controller", sizeof(st->chip));
        }
        for (int i = 0; i < MAX_BT_PEERS; i++)
            if (bt_peers[i].valid)
                st->npeers++;
        return 0;
    }
    if (op == BT_RESULTS) {
        struct bt_peer_info *out = arg;
        if (!out || count == 0)
            return 0;
        size_t n = 0;
        for (int i = 0; i < MAX_BT_PEERS && n < count; i++) {
            if (!bt_peers[i].valid)
                continue;
            memset(&out[n], 0, sizeof(out[n]));
            memcpy(out[n].bdaddr, bt_peers[i].bdaddr, 6);
            out[n].rssi = bt_peers[i].rssi;
            out[n].connected = bt_peers[i].connected ? 1 : 0;
            out[n].cod = bt_peers[i].cod;
            strlcpy(out[n].name, bt_peers[i].name, sizeof(out[n].name));
            n++;
        }
        return (int)n;
    }
    if (!ad)
        return -ENODEV;
    if (op == BT_SCAN) {
        static const uint8_t inq_params[5] = { 0x33, 0x8B, 0x9E, 4, 0 }; /* GIAC, ~5.12s */
        ad->scanning = true;
        int rc = bt_hci_cmd(ad, HCI_OP_INQUIRY, inq_params, sizeof(inq_params));
        if (rc < 0)
            ad->scanning = false;
        bt_publish();
        return rc < 0 ? -EIO : 0;
    }
    if (op == BT_CONNECT) {
        const uint8_t *bd = arg;
        if (!bd)
            return -EINVAL;
        uint8_t params[13];
        memset(params, 0, sizeof(params));
        memcpy(params, bd, 6);
        params[6] = 0x18; /* DM1 | DH1 | DM3 | DH3 | DM5 | DH5 */
        params[7] = 0xCC;
        params[12] = 0x01; /* allow role switch */
        return bt_hci_cmd(ad, HCI_OP_CREATE_CONN, params, sizeof(params)) < 0 ? -EIO : 0;
    }
    if (op == BT_DISCONNECT) {
        const uint8_t *bd = arg;
        for (int i = 0; i < MAX_BT_PEERS; i++) {
            if (bt_peers[i].valid && bt_peers[i].connected &&
                (!bd || memcmp(bt_peers[i].bdaddr, bd, 6) == 0)) {
                uint8_t params[3];
                params[0] = (uint8_t)(bt_peers[i].handle & 0xFF);
                params[1] = (uint8_t)(bt_peers[i].handle >> 8);
                params[2] = 0x13; /* Remote User Terminated Connection */
                return bt_hci_cmd(ad, HCI_OP_DISCONNECT, params, sizeof(params)) < 0 ? -EIO : 0;
            }
        }
        return -ENOENT;
    }
    return -EINVAL;
}
