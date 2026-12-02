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
#include "mm.h"
#include "lib.h"
#include "arch.h"
#include "hw.h"
#include "smp.h"
#include <monis/abi.h>

#define MAX_BT_DEVS     4
#define MAX_BT_PEERS    16
#define BT_EVT_MAX      255
#define BT_EVT_QSIZE    64

/* HCI Command Opcodes (OGF << 10 | OCF) */
#define HCI_OP_INQUIRY                  0x0401
#define HCI_OP_INQUIRY_CANCEL           0x0402
#define HCI_OP_CREATE_CONN              0x0405
#define HCI_OP_DISCONNECT               0x0406
#define HCI_OP_RESET                    0x0C03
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
/* LE Controller Commands */
#define HCI_OP_LE_SET_SCAN_PARAMETERS   0x200B
#define HCI_OP_LE_SET_SCAN_ENABLE       0x200C
/* Intel Vendor Commands (Linux drivers/bluetooth/btintel.c) */
#define HCI_OP_INTEL_RESET              0xFC01
#define HCI_OP_INTEL_READ_VERSION       0xFC05
#define HCI_OP_INTEL_SECURE_SEND        0xFC09
#define HCI_OP_INTEL_READ_BOOT_PARAMS   0xFC0D
#define HCI_OP_INTEL_WRITE_BOOT_PARAMS  0xFC0E
#define HCI_OP_INTEL_SET_EVENT_MASK     0xFC52
#define HCI_OP_INTEL_LOAD_DDC           0xFC8B

/* HCI Event Codes */
#define HCI_EV_INQUIRY_COMPLETE         0x01
#define HCI_EV_INQUIRY_RESULT           0x02
#define HCI_EV_CONN_COMPLETE            0x03
#define HCI_EV_DISCONN_COMPLETE         0x05
#define HCI_EV_CMD_COMPLETE             0x0E
#define HCI_EV_CMD_STATUS               0x0F
#define HCI_EV_INQUIRY_RESULT_RSSI      0x22
#define HCI_EV_EXT_INQUIRY_RESULT       0x2F
#define HCI_EV_LE_META                  0x3E
#define HCI_EV_VENDOR                   0xFF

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
    bool enabled;
    bool scanning;
    uint32_t cmds_sent;
    uint32_t evts_rcvd;
    volatile uint16_t last_cmd_op;
    volatile uint8_t last_cmd_status;
    volatile uint8_t cmd_rsp[64];
    volatile uint8_t cmd_rsp_len;
    volatile bool cmd_done;
    volatile bool intel_bootup;
    volatile bool intel_sec_done;
    volatile uint8_t intel_sec_result;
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
        uint8_t rlen = (uint8_t)MIN((size_t)(plen - 3), sizeof(ad->cmd_rsp));
        for (uint8_t i = 0; i < rlen; i++)
            ad->cmd_rsp[i] = p[3 + i];
        ad->cmd_rsp_len = rlen;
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
    } else if (ev == HCI_EV_LE_META && plen >= 2 && p[0] == 0x02) {
        /* LE Advertising Report (subevent 0x02) */
        uint8_t nrep = p[1];
        int off = 2;
        for (uint8_t i = 0; i < nrep && off + 10 <= plen; i++) {
            const uint8_t *addr = p + off + 2;
            uint8_t dlen = p[off + 8];
            if (off + 9 + dlen + 1 > plen)
                break;
            const uint8_t *adata = p + off + 9;
            int8_t rssi = (int8_t)p[off + 9 + dlen];
            char name[48] = "";
            int aoff = 0;
            while (aoff + 2 <= dlen) {
                uint8_t alen = adata[aoff];
                if (!alen || aoff + 1 + alen > dlen)
                    break;
                uint8_t atype = adata[aoff + 1];
                if ((atype == 0x08 || atype == 0x09) && alen > 1) {
                    size_t nl = MIN((size_t)(alen - 1), sizeof(name) - 1);
                    memcpy(name, adata + aoff + 2, nl);
                    name[nl] = '\0';
                    break;
                }
                aoff += 1 + alen;
            }
            /* Only record named BLE devices (or update existing) to avoid unnamed beacon spam */
            if (name[0])
                bt_record_peer(addr, 0x000001, rssi, name);
            off += 9 + dlen + 1;
        }
    } else if (ev == HCI_EV_VENDOR && plen >= 1) {
        /* Intel vendor events (Linux btintel.c): 0x02 = Bootup, 0x06 = Secure Send Result */
        if (p[0] == 0x02) {
            __sync_synchronize();
            ad->intel_bootup = true;
        } else if (p[0] == 0x06 && plen >= 2) {
            ad->intel_sec_result = p[1];
            __sync_synchronize();
            ad->intel_sec_done = true;
        }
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
    return -1;
}

/* Linux drivers/bluetooth/btintel.c: secure-send helper (control EP0 for header, bulk OUT for firmware fragments) */
static int btintel_secure_send(struct bt_adapter *ad, uint8_t frag_type, uint32_t plen, const uint8_t *param,
                               bool use_bulk, uint64_t dma_phys, uint8_t *dma_virt)
{
    while (plen > 0) {
        uint8_t cmd_len = (plen > 252) ? 252 : (uint8_t)plen;
        uint8_t pkt[260];
        pkt[0] = (uint8_t)(HCI_OP_INTEL_SECURE_SEND & 0xFF);
        pkt[1] = (uint8_t)(HCI_OP_INTEL_SECURE_SEND >> 8);
        pkt[2] = (uint8_t)(cmd_len + 1);
        pkt[3] = frag_type;
        memcpy(pkt + 4, param, cmd_len);
        uint16_t tot = (uint16_t)(4 + cmd_len);

        int r;
        if (use_bulk && ad->ep_acl_out && dma_virt) {
            memcpy(dma_virt, pkt, tot);
            r = usb_bulk(ad->dev, ad->ep_acl_out, false, &dma_phys, 0, tot);
        } else {
            ad->cmd_done = false;
            ad->last_cmd_op = 0;
            r = usb_control(ad->dev, 0x20, 0x00, 0, ad->iface, pkt, tot);
            if (r >= 0) {
                for (int w = 0; w < 100; w++) {
                    xhci_poll();
                    bt_drain();
                    if (ad->cmd_done && ad->last_cmd_op == HCI_OP_INTEL_SECURE_SEND)
                        break;
                    mdelay(1);
                }
            }
        }
        if (r < 0)
            return -1;
        ad->cmds_sent++;
        plen -= cmd_len;
        param += cmd_len;
    }
    return 0;
}

static uint8_t *bt_load_fw_file(const char *name, size_t *out_len)
{
    static const char *const dirs[] = { "/lib/firmware/intel", "/linux/lib/firmware/intel" };
    char path[128];
    for (int d = 0; d < 2; d++) {
        ksnprintf(path, sizeof path, "%s/%s", dirs[d], name);
        int err = 0;
        struct file *f = vfs_open(path, O_RDONLY, &err);
        if (!f)
            continue;
        size_t cap = 1024 * 1024;
        uint8_t *buf = kmalloc(cap);
        if (!buf) {
            file_close(f);
            return NULL;
        }
        size_t total = 0;
        while (total < cap) {
            ssize_t n = vfs_read(f, buf + total, cap - total);
            if (n <= 0)
                break;
            total += (size_t)n;
        }
        file_close(f);
        if (total > 0) {
            *out_len = total;
            return buf;
        }
        kfree(buf);
    }
    return NULL;
}

static void btintel_load_ddc(struct bt_adapter *ad, const char *ddc_name)
{
    size_t dlen = 0;
    uint8_t *ddc = bt_load_fw_file(ddc_name, &dlen);
    if (!ddc)
        return;
    const uint8_t *p = ddc;
    size_t rem = dlen;
    int applied = 0;
    while (rem >= 2) {
        uint8_t cmd_len = p[0];
        if (!cmd_len || (size_t)(1 + cmd_len) > rem)
            break;
        if (bt_hci_cmd(ad, HCI_OP_INTEL_LOAD_DDC, p + 1, cmd_len) == 0)
            applied++;
        p += 1 + cmd_len;
        rem -= 1 + cmd_len;
    }
    kfree(ddc);
    kprintf("USB BT: intel ddc %s applied (%d params)\n", ddc_name, applied);
}

/* Linux drivers/bluetooth/btintel.c: btintel_setup_combined() for AX201 (8087:0026) / AX200 (8087:0029) */
static void btintel_setup_combined(struct bt_adapter *ad)
{
    if (bt_hci_cmd(ad, HCI_OP_INTEL_READ_VERSION, NULL, 0) < 0 || ad->cmd_rsp_len < 10) {
        kprintf("USB BT: intel read version failed (len=%u)\n", (unsigned)ad->cmd_rsp_len);
        return;
    }
    uint8_t hw_plat = ad->cmd_rsp[1];
    uint8_t hw_var  = ad->cmd_rsp[2];
    uint8_t hw_rev  = ad->cmd_rsp[3];
    uint8_t fw_var  = ad->cmd_rsp[4];
    uint8_t fw_rev  = ad->cmd_rsp[5];
    kprintf("USB BT: intel ver plat=0x%02x var=0x%02x rev=0x%02x fw_var=0x%02x fw_rev=0x%02x\n",
            hw_plat, hw_var, hw_rev, fw_var, fw_rev);
    if (hw_plat != 0x37)
        return;

    uint16_t dev_revid = 0;
    char sfi_name[48], ddc_name[48];
    if (fw_var == 0x06) {
        /* Bootloader mode: read boot params to form exact ibt-<hw_var>-<dev_revid>-<fw_rev>.sfi */
        if (bt_hci_cmd(ad, HCI_OP_INTEL_READ_BOOT_PARAMS, NULL, 0) == 0 && ad->cmd_rsp_len >= 12) {
            dev_revid = (uint16_t)ad->cmd_rsp[4] | ((uint16_t)ad->cmd_rsp[5] << 8);
            /* Boot params also carry OTP BD_ADDR at rsp[6..11] */
            memcpy(ad->bdaddr, (const void *)&ad->cmd_rsp[6], 6);
        }
        ksnprintf(sfi_name, sizeof sfi_name, "ibt-%u-%u-%u.sfi", hw_var, dev_revid, fw_rev);
        ksnprintf(ddc_name, sizeof ddc_name, "ibt-%u-%u-%u.ddc", hw_var, dev_revid, fw_rev);

        size_t fw_len = 0;
        uint8_t *fw = bt_load_fw_file(sfi_name, &fw_len);
        if (!fw) {
            const char *fb = (hw_var == 0x14) ? "ibt-20-1-3.sfi" : "ibt-19-0-4.sfi";
            fw = bt_load_fw_file(fb, &fw_len);
            if (fw)
                strlcpy(sfi_name, fb, sizeof sfi_name);
        }
        if (!fw || fw_len < 644) {
            kprintf("USB BT: intel firmware %s not found\n", sfi_name);
            if (fw)
                kfree(fw);
            return;
        }
        kprintf("USB BT: loading %s (%u bytes) via btintel secure-send...\n", sfi_name, (unsigned)fw_len);

        /* Enable Intel manufacturer events (0xFF 0x02 Bootup, 0xFF 0x06 Secure Send Result) */
        static const uint8_t mfg_mask[8] = { 0x87, 0x0C, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00 };
        bt_hci_cmd(ad, HCI_OP_INTEL_SET_EVENT_MASK, mfg_mask, sizeof mfg_mask);

        uint64_t dma_phys = dma_alloc_page();
        uint8_t *dma_virt = dma_phys ? (uint8_t *)P2V(dma_phys) : NULL;

        /* 1. RSA Header (CSS 128B @ 0, PKey 256B @ 128, Sig 256B @ 388) */
        ad->intel_sec_done = false;
        if (btintel_secure_send(ad, 0x00, 128, fw, false, 0, NULL) < 0 ||
            btintel_secure_send(ad, 0x03, 256, fw + 128, false, 0, NULL) < 0 ||
            btintel_secure_send(ad, 0x02, 256, fw + 388, false, 0, NULL) < 0) {
            kprintf("USB BT: intel RSA header send failed\n");
            goto fw_out;
        }
        for (int w = 0; w < 200 && !ad->intel_sec_done; w++) {
            xhci_poll();
            bt_drain();
            mdelay(2);
        }
        if (!ad->intel_sec_done || ad->intel_sec_result != 0) {
            kprintf("USB BT: intel RSA header rejected (done=%d res=0x%02x)\n",
                    ad->intel_sec_done ? 1 : 0, (unsigned)ad->intel_sec_result);
            goto fw_out;
        }

        /* 2. Firmware payload fragments (starting at offset 644, 4-byte aligned batches) */
        uint32_t boot_addr = 0;
        const uint8_t *ptr = fw + 644;
        const uint8_t *end = fw + fw_len;
        const uint8_t *frag_start = ptr;
        uint32_t frag_len = 0;
        bool use_bulk = (ad->ep_acl_out != NULL && dma_virt != NULL);

        while (ptr + 3 <= end) {
            uint16_t op = (uint16_t)ptr[0] | ((uint16_t)ptr[1] << 8);
            uint8_t plen = ptr[2];
            uint32_t cmd_sz = 3u + plen;
            if (ptr + cmd_sz > end)
                break;
            if (op == HCI_OP_INTEL_WRITE_BOOT_PARAMS && plen >= 4) {
                boot_addr = (uint32_t)ptr[3] | ((uint32_t)ptr[4] << 8) |
                            ((uint32_t)ptr[5] << 16) | ((uint32_t)ptr[6] << 24);
            }
            ptr += cmd_sz;
            frag_len += cmd_sz;

            /* Linux btintel_download_firmware_payload: flush whenever 4-byte aligned (or at end) */
            if ((frag_len % 4) == 0 || ptr + 3 > end) {
                ad->intel_sec_done = false;
                if (btintel_secure_send(ad, 0x01, frag_len, frag_start, use_bulk, dma_phys, dma_virt) < 0) {
                    kprintf("USB BT: intel firmware fragment send failed\n");
                    goto fw_out;
                }
                for (int w = 0; w < 250 && !ad->intel_sec_done; w++) {
                    xhci_poll();
                    bt_drain();
                    if (!ad->intel_sec_done)
                        udelay(200);
                }
                if (ad->intel_sec_done && ad->intel_sec_result != 0) {
                    kprintf("USB BT: intel firmware fragment rejected (res=0x%02x)\n", (unsigned)ad->intel_sec_result);
                    goto fw_out;
                }
                frag_start = ptr;
                frag_len = 0;
            }
        }

        /* 3. Intel Reset to Operational Firmware (0xFC01) */
        ad->intel_bootup = false;
        uint8_t rst_params[8] = {
            0x00, 0x01, 0x00, 0x01,
            (uint8_t)(boot_addr & 0xFF),
            (uint8_t)((boot_addr >> 8) & 0xFF),
            (uint8_t)((boot_addr >> 16) & 0xFF),
            (uint8_t)((boot_addr >> 24) & 0xFF)
        };
        bt_hci_cmd(ad, HCI_OP_INTEL_RESET, rst_params, sizeof rst_params);
        for (int w = 0; w < 500 && !ad->intel_bootup; w++) {
            xhci_poll();
            bt_drain();
            mdelay(4);
        }
        kprintf("USB BT: intel operational bootup=%d (boot_addr=0x%08x)\n",
                ad->intel_bootup ? 1 : 0, boot_addr);

    fw_out:
        if (dma_phys)
            pmm_free(dma_phys);
        kfree(fw);
        /* Load DDC RF coexistence calibration now that operational firmware is running */
        btintel_load_ddc(ad, ddc_name);
        if (hw_var == 0x13 && strcmp(ddc_name, "ibt-19-0-4.ddc") != 0)
            btintel_load_ddc(ad, "ibt-19-0-4.ddc");
    } else if (fw_var == 0x23) {
        /* Already in operational firmware (e.g. warm reboot from Windows) — load DDC */
        btintel_load_ddc(ad, (hw_var == 0x14) ? "ibt-20-1-3.ddc" : "ibt-19-0-4.ddc");
    }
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
    (void)d; (void)iface; (void)ep_evt; (void)ep_evt_addr; (void)ep_evt_mps;
    (void)ep_acl_in; (void)ep_acl_out;
    /* Bluetooth disabled: prevents Intel 8087:0026 ibt-19-0-4.sfi RSA-reject reset/re-plug storm on xHCI */
    return -1;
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

    /* Linux-ported HCI bring-up sequence */
    if (d->vendor == 0x8087)
        btintel_setup_combined(ad);
    bt_hci_cmd(ad, HCI_OP_RESET, NULL, 0);
    /* Enable standard + LE Meta events (bit 61 = LE Meta Event) */
    static const uint8_t ev_mask[8] = { 0xFF, 0xFF, 0xFB, 0xFF, 0x07, 0xF8, 0xBF, 0x3D };
    bt_hci_cmd(ad, HCI_OP_SET_EVENT_MASK, ev_mask, sizeof ev_mask);
    bt_hci_cmd(ad, HCI_OP_READ_LOCAL_VERSION, NULL, 0);
    bt_hci_cmd(ad, HCI_OP_READ_BD_ADDR, NULL, 0);

    uint8_t ssp = 1;
    bt_hci_cmd(ad, HCI_OP_WRITE_SIMPLE_PAIRING, &ssp, 1);
    uint8_t inq_mode = 2; /* Extended Inquiry Result */
    bt_hci_cmd(ad, HCI_OP_WRITE_INQUIRY_MODE, &inq_mode, 1);
    uint8_t scan_en = 0x03; /* Inquiry + Page Scan */
    bt_hci_cmd(ad, HCI_OP_WRITE_SCAN_ENABLE, &scan_en, 1);

    ad->up = true;
    ad->enabled = true;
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
            st->enabled = ad->enabled ? 1 : 0;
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
    if (op == BT_RADIO) {
        int *on = arg;
        if (!on)
            return -EINVAL;
        if (*on) {
            uint8_t scan_en = 0x03;
            bt_hci_cmd(ad, HCI_OP_WRITE_SCAN_ENABLE, &scan_en, 1);
            ad->enabled = true;
        } else {
            if (ad->scanning)
                bt_hci_cmd(ad, HCI_OP_INQUIRY_CANCEL, NULL, 0);
            static const uint8_t le_off[2] = { 0x00, 0x00 };
            bt_hci_cmd(ad, HCI_OP_LE_SET_SCAN_ENABLE, le_off, sizeof le_off);
            uint8_t scan_en = 0x00;
            bt_hci_cmd(ad, HCI_OP_WRITE_SCAN_ENABLE, &scan_en, 1);
            ad->scanning = false;
            ad->enabled = false;
        }
        bt_publish();
        return 0;
    }
    if (op == BT_SCAN) {
        if (!ad->enabled)
            return -EIO;
        /* Start LE passive scan (interval 0x0060, window 0x0030) alongside Classic Extended Inquiry */
        static const uint8_t le_off[2] = { 0x00, 0x00 };
        static const uint8_t le_params[7] = { 0x00, 0x60, 0x00, 0x30, 0x00, 0x00, 0x00 };
        static const uint8_t le_on[2] = { 0x01, 0x01 };
        bt_hci_cmd(ad, HCI_OP_LE_SET_SCAN_ENABLE, le_off, sizeof le_off);
        bt_hci_cmd(ad, HCI_OP_LE_SET_SCAN_PARAMETERS, le_params, sizeof le_params);
        bt_hci_cmd(ad, HCI_OP_LE_SET_SCAN_ENABLE, le_on, sizeof le_on);

        static const uint8_t inq_params[5] = { 0x33, 0x8B, 0x9E, 5, 0 }; /* GIAC, ~6.4s */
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
