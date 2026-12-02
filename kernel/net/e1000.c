/* Intel 8254x (e1000) Ethernet: QEMU's default network card and the one in
 * many older PCs. Polled from the timer tick, legacy descriptors, 256 receive
 * and 256 transmit buffers of 2 KiB. */
#include "net.h"
#include "pci.h"
#include "hw.h"
#include "lib.h"

#define CTRL   0x0000
#define STATUS 0x0008
#define EERD   0x0014
#define ICR    0x00C0
#define IMC    0x00D8
#define RCTL   0x0100
#define TCTL   0x0400
#define TIPG   0x0410
#define RDBAL  0x2800
#define RDBAH  0x2804
#define RDLEN  0x2808
#define RDH    0x2810
#define RDT    0x2818
#define TDBAL  0x3800
#define TDBAH  0x3804
#define TDLEN  0x3808
#define TDH    0x3810
#define TDT    0x3818
#define MTA    0x5200
#define RAL    0x5400
#define RAH    0x5404

#define CTRL_LRST    (1u << 3)
#define CTRL_ASDE    (1u << 5)
#define CTRL_SLU     (1u << 6)
#define CTRL_ILOS    (1u << 7)
#define CTRL_RST     (1u << 26)
#define CTRL_PHY_RST (1u << 31)
#define RCTL_EN      (1u << 1)
#define RCTL_BAM     (1u << 15)
#define RCTL_SECRC   (1u << 26)
#define TCTL_EN      (1u << 1)
#define TCTL_PSP     (1u << 3)
#define CMD_EOP      0x01
#define CMD_IFCS     0x02
#define CMD_RS       0x08
#define ST_DD        0x01
#define ST_EOP       0x02

#define NDESC 256
#define BUFSZ 2048

struct rx_desc {
    uint64_t addr;
    uint16_t length, csum;
    uint8_t status, errors;
    uint16_t special;
} __attribute__((packed));

struct tx_desc {
    uint64_t addr;
    uint16_t length;
    uint8_t cso, cmd, status, css;
    uint16_t special;
} __attribute__((packed));

/* Universal Intel Ethernet PCI IDs (universal.txt §2.2 #1..#12: e1000, e1000e, igb, igc) */
static const uint16_t ids[] = {
    /* 1. Intel 82540EM / 8254x (e1000) */
    0x100E, 0x100F, 0x1004, 0x1015, 0x1017, 0x1019, 0x101E, 0x1026, 0x1076, 0x1079, 0x107C,
    /* 2. Intel 82574L (QEMU e1000e / PCIe desktop) */
    0x10D3, 0x10F6,
    /* 3. Intel 82579LM / 82579V */
    0x1502, 0x1503,
    /* 4. Intel I217-LM / I217-V */
    0x153A, 0x153B,
    /* 5. Intel I218-LM / I218-V */
    0x1559, 0x155A, 0x15A0, 0x15A1, 0x15A2, 0x15A3,
    /* 6. Intel I219-LM / I219-V (Skylake, Kaby Lake, Coffee Lake, Comet Lake, Tiger Lake, Alder/Raptor Lake) */
    0x156F, 0x1570, 0x15B7, 0x15B8, 0x15B9, 0x15D6, 0x15D7, 0x15D8, 0x15E3,
    0x15BB, 0x15BC, 0x15BD, 0x15BE, 0x15DF, 0x15E0, 0x15E1, 0x15E2,
    0x0D4C, 0x0D4D, 0x0D4E, 0x0D4F, 0x0D53, 0x0D55,
    0x15F9, 0x15FA, 0x15FB, 0x15FC, 0x1A1C, 0x1A1D, 0x1A1E, 0x1A1F,
    /* 7. Intel I210-AT */
    0x1533, 0x1536, 0x1537, 0x1538, 0x157B, 0x157C,
    /* 8. Intel I211-AT */
    0x1539,
    /* 9. Intel I350-T2 / I350-T4 */
    0x1521, 0x1522, 0x1523, 0x1524,
    /* 10. Intel I225-LM / I225-V */
    0x15F2, 0x15F3,
    /* 11. Intel I226-LM / I226-V */
    0x125B, 0x125C, 0x125D,
    /* 12. Intel 82566MM / 82567LM (ICH8/ICH9/ICH10) */
    0x1049, 0x104A, 0x104B, 0x104C, 0x104D, 0x10BD, 0x10BF, 0x10CB, 0x10CC, 0x10CD, 0x10CE, 0x10DE, 0x10DF, 0x10E5, 0x10F5,
};

static volatile uint8_t *regs;
static volatile struct rx_desc *rx;
static volatile struct tx_desc *tx;
static uint8_t *rxbuf[NDESC], *txbuf[NDESC];
static uint64_t rxphys[NDESC], txphys[NDESC];
static unsigned rx_cur, tx_cur;
static struct netdev dev;

static uint32_t rd(uint32_t r) { return *(volatile uint32_t *)(regs + r); }
static void wr(uint32_t r, uint32_t v) { *(volatile uint32_t *)(regs + r) = v; }

static uint16_t eeprom_read(uint8_t addr)
{
    wr(EERD, 1 | ((uint32_t)addr << 8));
    for (int i = 0; i < 10000; i++) {
        uint32_t v = rd(EERD);
        if (v & (1u << 4))
            return (uint16_t)(v >> 16);
        udelay(5);
    }
    return 0xFFFF;
}

static bool link_up(struct netdev *d)
{
    (void)d;
    return rd(STATUS) & 2;
}

static int send(struct netdev *d, const void *frame, size_t len)
{
    (void)d;
    if (len > BUFSZ)
        return -EMSGSIZE;
    volatile struct tx_desc *t = &tx[tx_cur];
    if (!(t->status & ST_DD))
        return -EAGAIN;                        /* every buffer is still queued */
    memcpy(txbuf[tx_cur], frame, len);
    t->addr = txphys[tx_cur];
    t->length = (uint16_t)len;
    t->cso = t->css = 0;
    t->special = 0;
    t->cmd = CMD_EOP | CMD_IFCS | CMD_RS;
    t->status = 0;
    tx_cur = (tx_cur + 1) % NDESC;
    __asm__ volatile("" ::: "memory");
    wr(TDT, tx_cur);
    return 0;
}

static void poll(struct netdev *d)
{
    (void)d;
    for (int n = 0; n < NDESC; n++) {
        volatile struct rx_desc *r = &rx[rx_cur];
        if (!(r->status & ST_DD))
            break;
        if ((r->status & ST_EOP) && !r->errors)
            net_rx(rxbuf[rx_cur], r->length);
        r->status = 0;
        unsigned done = rx_cur;
        rx_cur = (rx_cur + 1) % NDESC;
        __asm__ volatile("" ::: "memory");
        wr(RDT, done);                         /* give the buffer back to the card */
    }
}

void e1000_init(void)
{
    struct pci_dev list[8], *p = NULL;
    int n = pci_find_class(0x02, 0x00, 0x00, list, 8);
    for (int i = 0; i < n && !p; i++)
        for (size_t j = 0; j < ARRAY_SIZE(ids) && list[i].vendor == 0x8086; j++)
            if (list[i].device == ids[j]) {
                p = &list[i];
                break;
            }
    if (!p)
        return;
    uint64_t bar = pci_bar(p, 0);
    if (!bar)
        return;
    pci_enable_dma(p);
    pci_claim(p, "e1000");
    regs = mmio_map(bar, 0x20000);

    uint32_t pre_ral = rd(RAL), pre_rah = rd(RAH);
    wr(IMC, 0xFFFFFFFF);
    wr(CTRL, rd(CTRL) | CTRL_RST);
    mdelay(10);
    for (int i = 0; i < 1000 && (rd(CTRL) & CTRL_RST); i++)
        udelay(10);
    wr(IMC, 0xFFFFFFFF);                       /* polled: no interrupts */
    (void)rd(ICR);
    wr(CTRL, (rd(CTRL) | CTRL_SLU | CTRL_ASDE) & ~(CTRL_LRST | CTRL_PHY_RST | CTRL_ILOS));

    uint32_t ral = rd(RAL), rah = rd(RAH);
    if (!(rah & (1u << 31)) && (pre_rah & (1u << 31)) && pre_ral != 0 && pre_ral != 0xFFFFFFFFu) {
        ral = pre_ral;
        rah = pre_rah;
    }
    if ((rah & (1u << 31)) || (ral != 0 && ral != 0xFFFFFFFFu)) {
        for (int i = 0; i < 4; i++)
            dev.mac[i] = (uint8_t)(ral >> (8 * i));
        dev.mac[4] = (uint8_t)rah;
        dev.mac[5] = (uint8_t)(rah >> 8);
        wr(RAL, ral);
        wr(RAH, (rah & 0xFFFFu) | (1u << 31));
    } else {
        for (int i = 0; i < 3; i++) {
            uint16_t w = eeprom_read((uint8_t)i);
            dev.mac[2 * i] = (uint8_t)w;
            dev.mac[2 * i + 1] = (uint8_t)(w >> 8);
        }
        wr(RAL, dev.mac[0] | dev.mac[1] << 8 | dev.mac[2] << 16 | (uint32_t)dev.mac[3] << 24);
        wr(RAH, dev.mac[4] | dev.mac[5] << 8 | (1u << 31));
    }
    for (int i = 0; i < 128; i++)
        wr(MTA + i * 4, 0);

    uint64_t rxp = dma_alloc_page(), txp = dma_alloc_page();
    if (!rxp || !txp)
        return;
    rx = P2V(rxp);
    tx = P2V(txp);
    for (int i = 0; i < NDESC; i += 2) {
        uint64_t a = dma_alloc_page(), b = dma_alloc_page();
        if (!a || !b)
            return;
        rxphys[i] = a;
        rxphys[i + 1] = a + BUFSZ;
        txphys[i] = b;
        txphys[i + 1] = b + BUFSZ;
    }
    for (int i = 0; i < NDESC; i++) {
        rxbuf[i] = P2V(rxphys[i]);
        txbuf[i] = P2V(txphys[i]);
        rx[i].addr = rxphys[i];
        rx[i].status = 0;
        tx[i].addr = 0;
        tx[i].cmd = 0;
        tx[i].status = ST_DD;                  /* free */
    }
    wr(RDBAL, (uint32_t)rxp);
    wr(RDBAH, (uint32_t)(rxp >> 32));
    wr(RDLEN, NDESC * sizeof(struct rx_desc));
    wr(RDH, 0);
    wr(RDT, NDESC - 1);
    wr(RCTL, RCTL_EN | RCTL_BAM | RCTL_SECRC);  /* 2 KiB buffers, broadcasts, strip CRC */
    wr(TDBAL, (uint32_t)txp);
    wr(TDBAH, (uint32_t)(txp >> 32));
    wr(TDLEN, NDESC * sizeof(struct tx_desc));
    wr(TDH, 0);
    wr(TDT, 0);
    wr(TCTL, TCTL_EN | TCTL_PSP | (0x0F << 4) | (0x40 << 12));
    wr(TIPG, 0x0060200A);
    rx_cur = tx_cur = 0;

    ksnprintf(dev.name, sizeof dev.name, "Intel e1000 (8086:%04x)", p->device);
    dev.link_up = link_up;
    dev.send = send;
    dev.poll = poll;
    net_register(&dev);
}
