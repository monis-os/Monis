/* Realtek PCIe Gigabit/2.5G/Fast Ethernet (r8169: RTL8111/8168/8125/8101E/8169),
 * Realtek RTL8139C/D (rtl8139), and Qualcomm Atheros AR8131/8132/8161/8171/Killer
 * E2200/E2500 (atl1c/alx) Ethernet drivers (WP-302, universal.txt §2.2).
 *
 * Includes 10EC:8168, the onboard Gigabit NIC of the Monster Tulpar T5 V19.2. */
#include "net.h"
#include "pci.h"
#include "hw.h"
#include "lib.h"
#include "arch.h"
#include "mm.h"

/* ============================================================================
 * 1. Realtek r8169 family (RTL8111B/C/D/E/F/G/H, RTL8168, RTL8101E/8105E, RTL8125)
 * ============================================================================ */

#define R8169_IDR0           0x00
#define R8169_MAR0           0x08
#define R8169_TX_DESC_LO     0x20
#define R8169_TX_DESC_HI     0x24
#define R8169_CMD            0x37
#define R8169_TX_POLL        0x38
#define R8169_IMR            0x3C
#define R8169_ISR            0x3E
#define R8169_TX_CFG         0x40
#define R8169_RX_CFG         0x44
#define R8169_9346CR         0x50
#define R8169_PHY_STATUS     0x6C
#define R8169_TX_POLL_8125   0x90
#define R8169_RX_MAX_SIZE    0xDA
#define R8169_CPLUS_CMD      0xE0
#define R8169_RX_DESC_LO     0xE4
#define R8169_RX_DESC_HI     0xE8
#define R8169_MTPS           0xEC
#define R8169_IMR_8125       0x0038

#define R8169_CMD_RST        (1u << 4)
#define R8169_CMD_RX_EN      (1u << 3)
#define R8169_CMD_TX_EN      (1u << 2)

#define R8169_9346_UNLOCK    0xC0
#define R8169_9346_LOCK      0x00

#define R8169_PHY_LINK       (1u << 1)

#define R8169_RXCFG_APM      (1u << 1)   /* Accept physical match */
#define R8169_RXCFG_AM       (1u << 2)   /* Accept multicast */
#define R8169_RXCFG_AB       (1u << 3)   /* Accept broadcast */
#define R8169_RXCFG_FIFO_NONE (7u << 13)
#define R8169_RXCFG_DMA_UNLIM (7u << 8)

#define R8169_TXCFG_IFG      (3u << 24)
#define R8169_TXCFG_DMA_UNLIM (7u << 8)

#define R8169_DESC_OWN       (1u << 31)
#define R8169_DESC_EOR       (1u << 30)
#define R8169_DESC_FS        (1u << 29)
#define R8169_DESC_LS        (1u << 28)
#define R8169_RX_RES         (1u << 21)
#define R8169_RX_RWT         (1u << 22)
#define R8169_RX_CRC         (1u << 19)

#define R8169_NRX            64
#define R8169_NTX            64
#define R8169_BUFSZ          2048

struct r8169_desc {
    uint32_t opts1;
    uint32_t opts2;
    uint64_t addr;
} __attribute__((packed));

static const struct {
    uint16_t device;
    const char *label;
} r8169_ids[] = {
    { 0x8168, "Realtek RTL8111/8168" },
    { 0x8136, "Realtek RTL8101E/8105E" },
    { 0x8125, "Realtek RTL8125 2.5GbE" },
    { 0x8126, "Realtek RTL8126 5GbE" },
    { 0x8161, "Realtek RTL8111/8168" },
    { 0x8162, "Realtek RTL8111/8168" },
    { 0x8167, "Realtek RTL8169SC/8110SC" },
    { 0x8169, "Realtek RTL8169/8110" },
    { 0x8129, "Realtek RTL8129" },
    { 0x2502, "Killer E2500v2/RTL8111" },
    { 0x2600, "Killer E2600/RTL8125" },
};

static volatile uint8_t *r8169_mmio;
static uint16_t r8169_iobase;
static uint16_t r8169_devid;
static volatile struct r8169_desc *r8169_rx;
static volatile struct r8169_desc *r8169_tx;
static uint8_t *r8169_rxbuf[R8169_NRX], *r8169_txbuf[R8169_NTX];
static uint64_t r8169_rxphys[R8169_NRX], r8169_txphys[R8169_NTX];
static unsigned r8169_rx_cur, r8169_tx_cur;
static struct netdev r8169_dev;

static uint8_t r8_rd8(uint32_t reg)
{
    if (r8169_mmio)
        return *(volatile uint8_t *)(r8169_mmio + reg);
    return inb((uint16_t)(r8169_iobase + reg));
}

static uint16_t r8_rd16(uint32_t reg)
{
    if (r8169_mmio)
        return *(volatile uint16_t *)(r8169_mmio + reg);
    return inw((uint16_t)(r8169_iobase + reg));
}

static uint32_t r8_rd32(uint32_t reg)
{
    if (r8169_mmio)
        return *(volatile uint32_t *)(r8169_mmio + reg);
    return inl((uint16_t)(r8169_iobase + reg));
}

static void r8_wr8(uint32_t reg, uint8_t val)
{
    if (r8169_mmio)
        *(volatile uint8_t *)(r8169_mmio + reg) = val;
    else
        outb((uint16_t)(r8169_iobase + reg), val);
}

static void r8_wr16(uint32_t reg, uint16_t val)
{
    if (r8169_mmio)
        *(volatile uint16_t *)(r8169_mmio + reg) = val;
    else
        outw((uint16_t)(r8169_iobase + reg), val);
}

static void r8_wr32(uint32_t reg, uint32_t val)
{
    if (r8169_mmio)
        *(volatile uint32_t *)(r8169_mmio + reg) = val;
    else
        outl((uint16_t)(r8169_iobase + reg), val);
}

static bool r8169_link_up(struct netdev *d)
{
    (void)d;
    return (r8_rd8(R8169_PHY_STATUS) & R8169_PHY_LINK) != 0;
}

static int r8169_send(struct netdev *d, const void *frame, size_t len)
{
    (void)d;
    if (len > R8169_BUFSZ)
        return -EMSGSIZE;
    volatile struct r8169_desc *t = &r8169_tx[r8169_tx_cur];
    if (t->opts1 & R8169_DESC_OWN)
        return -EAGAIN;
    size_t send_len = len < 60 ? 60 : len;
    memcpy(r8169_txbuf[r8169_tx_cur], frame, len);
    if (send_len > len)
        memset(r8169_txbuf[r8169_tx_cur] + len, 0, send_len - len);
    t->addr = r8169_txphys[r8169_tx_cur];
    t->opts2 = 0;
    uint32_t eor = (r8169_tx_cur == R8169_NTX - 1) ? R8169_DESC_EOR : 0;
    __asm__ volatile("" ::: "memory");
    t->opts1 = R8169_DESC_OWN | eor | R8169_DESC_FS | R8169_DESC_LS | (uint32_t)send_len;
    r8169_tx_cur = (r8169_tx_cur + 1) % R8169_NTX;
    __asm__ volatile("" ::: "memory");
    if (r8169_devid == 0x8125 || r8169_devid == 0x8126 || r8169_devid == 0x2600)
        r8_wr16(R8169_TX_POLL_8125, 0x0001);
    else
        r8_wr8(R8169_TX_POLL, 0x40);
    return 0;
}

static void r8169_poll(struct netdev *d)
{
    (void)d;
    uint16_t isr = r8_rd16(R8169_ISR);
    if (isr)
        r8_wr16(R8169_ISR, isr);
    for (int n = 0; n < R8169_NRX; n++) {
        volatile struct r8169_desc *r = &r8169_rx[r8169_rx_cur];
        uint32_t opts1 = r->opts1;
        if (opts1 & R8169_DESC_OWN)
            break;
        if ((opts1 & (R8169_DESC_FS | R8169_DESC_LS)) == (R8169_DESC_FS | R8169_DESC_LS) &&
            !(opts1 & (R8169_RX_RES | R8169_RX_RWT | R8169_RX_CRC))) {
            uint32_t pkt_len = opts1 & 0x3FFFu;
            if (pkt_len >= 4)
                pkt_len -= 4; /* strip FCS */
            if (pkt_len > 0 && pkt_len <= R8169_BUFSZ)
                net_rx(r8169_rxbuf[r8169_rx_cur], pkt_len);
        }
        uint32_t eor = (r8169_rx_cur == R8169_NRX - 1) ? R8169_DESC_EOR : 0;
        r->addr = r8169_rxphys[r8169_rx_cur];
        r->opts2 = 0;
        __asm__ volatile("" ::: "memory");
        r->opts1 = R8169_DESC_OWN | eor | R8169_BUFSZ;
        r8169_rx_cur = (r8169_rx_cur + 1) % R8169_NRX;
    }
}

void r8169_init(void)
{
    struct pci_dev list[8], *p = NULL;
    const char *label = NULL;
    int n = pci_find_class(0x02, 0x00, 0x00, list, 8);
    for (int i = 0; i < n && !p; i++) {
        if (list[i].vendor != 0x10EC)
            continue;
        for (size_t j = 0; j < ARRAY_SIZE(r8169_ids); j++) {
            if (list[i].device == r8169_ids[j].device) {
                p = &list[i];
                label = r8169_ids[j].label;
                break;
            }
        }
    }
    if (!p)
        return;

    /* Realtek PCIe NICs typically expose IO at BAR0 and MMIO at BAR2 or BAR4 */
    static const int bar_order[] = { 2, 4, 0, 1 };
    for (size_t i = 0; i < ARRAY_SIZE(bar_order); i++) {
        uint64_t b = pci_bar(p, bar_order[i]);
        if (b && !(b & 1)) {
            r8169_mmio = mmio_map(b, 0x4000);
            if (r8169_mmio)
                break;
        } else if (b && (b & 1) && !r8169_iobase) {
            r8169_iobase = (uint16_t)(b & ~3ULL);
        }
    }
    if (!r8169_mmio && !r8169_iobase)
        return;

    r8169_devid = p->device;
    pci_enable_dma(p);
    pci_claim(p, "r8169");

    /* Software reset */
    r8_wr8(R8169_CMD, R8169_CMD_RST);
    for (int i = 0; i < 1000 && (r8_rd8(R8169_CMD) & R8169_CMD_RST); i++)
        udelay(10);

    /* Mask all interrupts (polled from net_poll) */
    r8_wr16(R8169_IMR, 0);
    r8_wr16(R8169_ISR, 0xFFFF);

    /* Read MAC from IDR0..IDR5 */
    uint32_t mac_lo = r8_rd32(R8169_IDR0);
    uint16_t mac_hi = r8_rd16(R8169_IDR0 + 4);
    for (int i = 0; i < 4; i++)
        r8169_dev.mac[i] = (uint8_t)(mac_lo >> (8 * i));
    r8169_dev.mac[4] = (uint8_t)mac_hi;
    r8169_dev.mac[5] = (uint8_t)(mac_hi >> 8);

    /* Allocate 256-byte aligned RX and TX descriptor rings */
    uint64_t rxp = dma_alloc_page(), txp = dma_alloc_page();
    if (!rxp || !txp)
        return;
    r8169_rx = P2V(rxp);
    r8169_tx = P2V(txp);
    for (int i = 0; i < R8169_NRX; i += 2) {
        uint64_t a = dma_alloc_page(), b = dma_alloc_page();
        if (!a || !b)
            return;
        r8169_rxphys[i] = a;
        r8169_rxphys[i + 1] = a + R8169_BUFSZ;
        r8169_txphys[i] = b;
        r8169_txphys[i + 1] = b + R8169_BUFSZ;
    }
    for (int i = 0; i < R8169_NRX; i++) {
        r8169_rxbuf[i] = P2V(r8169_rxphys[i]);
        r8169_txbuf[i] = P2V(r8169_txphys[i]);
        uint32_t eor = (i == R8169_NRX - 1) ? R8169_DESC_EOR : 0;
        r8169_rx[i].addr = r8169_rxphys[i];
        r8169_rx[i].opts2 = 0;
        r8169_rx[i].opts1 = R8169_DESC_OWN | eor | R8169_BUFSZ;
        r8169_tx[i].addr = r8169_txphys[i];
        r8169_tx[i].opts2 = 0;
        r8169_tx[i].opts1 = eor;
    }
    r8169_rx_cur = r8169_tx_cur = 0;

    /* Unlock config registers and program rings */
    r8_wr8(R8169_9346CR, R8169_9346_UNLOCK);
    r8_wr16(R8169_CPLUS_CMD, r8_rd16(R8169_CPLUS_CMD) & ~((1u << 14) | (1u << 3)));
    r8_wr16(R8169_RX_MAX_SIZE, R8169_BUFSZ);
    r8_wr8(R8169_MTPS, 0x3B);

    r8_wr32(R8169_TX_DESC_LO, (uint32_t)txp);
    r8_wr32(R8169_TX_DESC_HI, (uint32_t)(txp >> 32));
    r8_wr32(R8169_RX_DESC_LO, (uint32_t)rxp);
    r8_wr32(R8169_RX_DESC_HI, (uint32_t)(rxp >> 32));

    /* Accept all multicast hashes */
    r8_wr32(R8169_MAR0, 0xFFFFFFFFu);
    r8_wr32(R8169_MAR0 + 4, 0xFFFFFFFFu);

    /* Enable RX/TX before writing TX_CFG / RX_CFG (required on RTL8168F/H) */
    r8_wr8(R8169_CMD, R8169_CMD_RX_EN | R8169_CMD_TX_EN);
    r8_wr32(R8169_RX_CFG, R8169_RXCFG_FIFO_NONE | R8169_RXCFG_DMA_UNLIM |
                          R8169_RXCFG_APM | R8169_RXCFG_AM | R8169_RXCFG_AB);
    r8_wr32(R8169_TX_CFG, R8169_TXCFG_IFG | R8169_TXCFG_DMA_UNLIM);
    r8_wr8(R8169_9346CR, R8169_9346_LOCK);

    ksnprintf(r8169_dev.name, sizeof r8169_dev.name, "%s (10ec:%04x)", label, p->device);
    r8169_dev.link_up = r8169_link_up;
    r8169_dev.send = r8169_send;
    r8169_dev.poll = r8169_poll;
    net_register(&r8169_dev);
}

/* ============================================================================
 * 2. Realtek RTL8139C / RTL8139D Fast Ethernet (10EC:8139, universal.txt §2.2 #13)
 * ============================================================================ */

#define RTL8139_IDR0     0x00
#define RTL8139_MAR0     0x08
#define RTL8139_TSD0     0x10
#define RTL8139_TSAD0    0x20
#define RTL8139_RBSTART  0x30
#define RTL8139_CR       0x37
#define RTL8139_CAPR     0x38
#define RTL8139_IMR      0x3C
#define RTL8139_ISR      0x3E
#define RTL8139_TCR      0x40
#define RTL8139_RCR      0x44
#define RTL8139_CONFIG1  0x52
#define RTL8139_MSR      0x58

#define RTL8139_RX_RING_SZ 8192

static uint16_t rtl8139_io;
static uint8_t *rtl8139_rxbuf;
static uint8_t *rtl8139_txbuf[4];
static uint64_t rtl8139_txphys[4];
static uint32_t rtl8139_rx_off;
static unsigned rtl8139_tx_cur;
static struct netdev rtl8139_dev;

static bool rtl8139_link_up(struct netdev *d)
{
    (void)d;
    return (inb((uint16_t)(rtl8139_io + RTL8139_MSR)) & (1u << 2)) == 0; /* LinkB is active-low */
}

static int rtl8139_send(struct netdev *d, const void *frame, size_t len)
{
    (void)d;
    if (len > 1792)
        return -EMSGSIZE;
    unsigned slot = rtl8139_tx_cur & 3u;
    uint32_t tsd = inl((uint16_t)(rtl8139_io + RTL8139_TSD0 + slot * 4));
    /* Bit 13 is OWN (1 = host owns / DMA complete); initially 1 after reset */
    if (!(tsd & (1u << 13)) && (tsd & 0x1FFFu) != 0 && !(tsd & (1u << 15)))
        return -EAGAIN;
    size_t send_len = len < 60 ? 60 : len;
    memcpy(rtl8139_txbuf[slot], frame, len);
    if (send_len > len)
        memset(rtl8139_txbuf[slot] + len, 0, send_len - len);
    outl((uint16_t)(rtl8139_io + RTL8139_TSAD0 + slot * 4), (uint32_t)rtl8139_txphys[slot]);
    outl((uint16_t)(rtl8139_io + RTL8139_TSD0 + slot * 4), (uint32_t)send_len); /* clears OWN, starts DMA */
    rtl8139_tx_cur++;
    return 0;
}

static void rtl8139_poll(struct netdev *d)
{
    (void)d;
    uint16_t isr = inw((uint16_t)(rtl8139_io + RTL8139_ISR));
    if (isr)
        outw((uint16_t)(rtl8139_io + RTL8139_ISR), isr);

    int guard = 64;
    while (!(inb((uint16_t)(rtl8139_io + RTL8139_CR)) & 1u) && --guard > 0) {
        uint8_t *p = rtl8139_rxbuf + rtl8139_rx_off;
        uint16_t status = (uint16_t)(p[0] | (p[1] << 8));
        uint16_t pkt_len = (uint16_t)(p[2] | (p[3] << 8));
        if (!(status & 1u) || pkt_len < 4 || pkt_len > 1792)
            break;
        net_rx(p + 4, pkt_len - 4);
        rtl8139_rx_off = (rtl8139_rx_off + pkt_len + 4 + 3) & ~3u;
        rtl8139_rx_off %= RTL8139_RX_RING_SZ;
        outw((uint16_t)(rtl8139_io + RTL8139_CAPR), (uint16_t)(rtl8139_rx_off - 16));
    }
}

void rtl8139_init(void)
{
    struct pci_dev list[8], *p = NULL;
    int n = pci_find_class(0x02, 0x00, 0x00, list, 8);
    for (int i = 0; i < n; i++) {
        if (list[i].vendor == 0x10EC && list[i].device == 0x8139) {
            p = &list[i];
            break;
        }
    }
    if (!p)
        return;
    uint64_t bar0 = pci_bar(p, 0);
    if (!bar0 || !(bar0 & 1))
        return;
    rtl8139_io = (uint16_t)(bar0 & ~3ULL);
    pci_enable_dma(p);
    pci_claim(p, "rtl8139");

    /* Power on and software reset */
    outb((uint16_t)(rtl8139_io + RTL8139_CONFIG1), 0x00);
    outb((uint16_t)(rtl8139_io + RTL8139_CR), 0x10);
    for (int i = 0; i < 1000 && (inb((uint16_t)(rtl8139_io + RTL8139_CR)) & 0x10); i++)
        udelay(10);

    outw((uint16_t)(rtl8139_io + RTL8139_IMR), 0);
    outw((uint16_t)(rtl8139_io + RTL8139_ISR), 0xFFFF);

    for (int i = 0; i < 6; i++)
        rtl8139_dev.mac[i] = inb((uint16_t)(rtl8139_io + RTL8139_IDR0 + i));

    /* Allocate 3 contiguous pages below 4 GiB for 8 KiB + 16 + 1500 wrap RX ring */
    uint64_t p0 = dma_alloc_page(), p1 = dma_alloc_page(), p2 = dma_alloc_page();
    if (!p0 || !p1 || !p2 || p1 != p0 + PAGE_SIZE || p2 != p1 + PAGE_SIZE)
        return;
    rtl8139_rxbuf = P2V(p0);
    uint64_t txp0 = dma_alloc_page(), txp1 = dma_alloc_page();
    if (!txp0 || !txp1)
        return;
    rtl8139_txphys[0] = txp0;
    rtl8139_txphys[1] = txp0 + 2048;
    rtl8139_txphys[2] = txp1;
    rtl8139_txphys[3] = txp1 + 2048;
    for (int i = 0; i < 4; i++)
        rtl8139_txbuf[i] = P2V(rtl8139_txphys[i]);

    outl((uint16_t)(rtl8139_io + RTL8139_RBSTART), (uint32_t)p0);
    outb((uint16_t)(rtl8139_io + RTL8139_CR), 0x0C); /* RE | TE */
    /* RCR: WRAP(bit 7) + RBLEN=8K(0) + AB(bit 3) + AM(bit 2) + APM(bit 1) */
    outl((uint16_t)(rtl8139_io + RTL8139_RCR), (1u << 7) | 0x0Eu);
    outl((uint16_t)(rtl8139_io + RTL8139_TCR), 0x03000700u);

    ksnprintf(rtl8139_dev.name, sizeof rtl8139_dev.name, "Realtek RTL8139 (10ec:8139)");
    rtl8139_dev.link_up = rtl8139_link_up;
    rtl8139_dev.send = rtl8139_send;
    rtl8139_dev.poll = rtl8139_poll;
    net_register(&rtl8139_dev);
}

/* ============================================================================
 * 3. Qualcomm Atheros AR8131/8132/8161/8171 & Killer E2200/E2500 (atl1c/alx)
 * ============================================================================ */

#define ALX_MASTER_CTRL      0x1400
#define ALX_MAC_CTRL         0x1480
#define ALX_MAC_STA_ADDR0    0x1488
#define ALX_MAC_STA_ADDR1    0x148C
#define ALX_RFD_ADDR_HI      0x1540
#define ALX_RFD_HEAD_ADDR_LO 0x1550
#define ALX_RFD_RING_SIZE    0x1560
#define ALX_RFD_BUF_SIZE     0x1564
#define ALX_RRD_ADDR_LO      0x1578
#define ALX_RRD_RING_SIZE    0x157C
#define ALX_TPD_ADDR_HI      0x157C
#define ALX_TPD_PRI0_ADDR_LO 0x1584
#define ALX_TPD_RING_SIZE    0x1588
#define ALX_TXQ_CTRL         0x1590
#define ALX_RXQ_CTRL         0x15A0
#define ALX_DMA_CTRL         0x15C0
#define ALX_MB_RFD_PROD_IDX  0x15E0
#define ALX_MB_TPD_PROD_IDX  0x15F0
#define ALX_ISR              0x1600
#define ALX_IMR              0x1604

static const struct {
    uint16_t device;
    const char *label;
} alx_ids[] = {
    { 0x1063, "Atheros AR8131" },
    { 0x1062, "Atheros AR8132" },
    { 0x2060, "Atheros AR8152 v1" },
    { 0x2062, "Atheros AR8152 v2" },
    { 0x1073, "Atheros AR8151 v1" },
    { 0x1083, "Atheros AR8151 v2" },
    { 0x1091, "Atheros AR8161" },
    { 0x1090, "Atheros AR8162" },
    { 0x10A1, "Atheros AR8171" },
    { 0x10A0, "Atheros AR8172" },
    { 0xE091, "Killer E2200" },
    { 0xE0A1, "Killer E2400" },
    { 0xE0B1, "Killer E2500" },
};

#define ALX_NRX 32
#define ALX_NTX 32
#define ALX_BUFSZ 2048

struct alx_tpd {
    uint16_t len;
    uint16_t vlan;
    uint32_t flags;     /* bit 31 = EOP */
    uint64_t addr;
} __attribute__((packed));

struct alx_rfd {
    uint64_t addr;
} __attribute__((packed));

struct alx_rrd {
    uint32_t word0;
    uint32_t rss_hash;
    uint32_t word2;
    uint32_t word3;     /* bit 31 = UPDATED, bits 0..13 = pkt_len */
} __attribute__((packed));

static volatile uint8_t *alx_mmio;
static volatile struct alx_tpd *alx_tx;
static volatile struct alx_rfd *alx_rfd;
static volatile struct alx_rrd *alx_rrd;
static uint8_t *alx_rxbuf[ALX_NRX], *alx_txbuf[ALX_NTX];
static uint64_t alx_rxphys[ALX_NRX], alx_txphys[ALX_NTX];
static uint16_t alx_rx_cur, alx_tx_cur;
static struct netdev alx_dev;

static uint32_t alx_rd32(uint32_t reg)
{
    return *(volatile uint32_t *)(alx_mmio + reg);
}

static void alx_wr32(uint32_t reg, uint32_t val)
{
    *(volatile uint32_t *)(alx_mmio + reg) = val;
}

static void alx_wr16(uint32_t reg, uint16_t val)
{
    *(volatile uint16_t *)(alx_mmio + reg) = val;
}

static bool alx_link_up(struct netdev *d)
{
    (void)d;
    return (alx_rd32(ALX_MAC_CTRL) & 3u) != 0;
}

static int alx_send(struct netdev *d, const void *frame, size_t len)
{
    (void)d;
    if (len > ALX_BUFSZ || !alx_tx)
        return -EMSGSIZE;
    uint16_t idx = alx_tx_cur % ALX_NTX;
    size_t send_len = len < 60 ? 60 : len;
    memcpy(alx_txbuf[idx], frame, len);
    if (send_len > len)
        memset(alx_txbuf[idx] + len, 0, send_len - len);
    alx_tx[idx].addr = alx_txphys[idx];
    alx_tx[idx].len = (uint16_t)send_len;
    alx_tx[idx].vlan = 0;
    __asm__ volatile("" ::: "memory");
    alx_tx[idx].flags = (1u << 31); /* EOP */
    alx_tx_cur = (uint16_t)((alx_tx_cur + 1) % ALX_NTX);
    __asm__ volatile("" ::: "memory");
    alx_wr16(ALX_MB_TPD_PROD_IDX, alx_tx_cur);
    return 0;
}

static void alx_poll(struct netdev *d)
{
    (void)d;
    uint32_t isr = alx_rd32(ALX_ISR);
    if (isr)
        alx_wr32(ALX_ISR, isr | (1u << 31));
    if (!alx_rrd)
        return;
    for (int n = 0; n < ALX_NRX; n++) {
        volatile struct alx_rrd *rrd = &alx_rrd[alx_rx_cur];
        uint32_t w3 = rrd->word3;
        if (!(w3 & (1u << 31)))
            break;
        uint32_t pkt_len = w3 & 0x3FFFu;
        if (pkt_len >= 4)
            pkt_len -= 4;
        if (pkt_len > 0 && pkt_len <= ALX_BUFSZ && !(w3 & (1u << 20)))
            net_rx(alx_rxbuf[alx_rx_cur], pkt_len);
        rrd->word3 = 0;
        alx_rfd[alx_rx_cur].addr = alx_rxphys[alx_rx_cur];
        uint16_t prod = alx_rx_cur;
        alx_rx_cur = (uint16_t)((alx_rx_cur + 1) % ALX_NRX);
        __asm__ volatile("" ::: "memory");
        alx_wr16(ALX_MB_RFD_PROD_IDX, prod);
    }
}

void alx_init(void)
{
    struct pci_dev list[8], *p = NULL;
    const char *label = NULL;
    int n = pci_find_class(0x02, 0x00, 0x00, list, 8);
    for (int i = 0; i < n && !p; i++) {
        if (list[i].vendor != 0x1969)
            continue;
        for (size_t j = 0; j < ARRAY_SIZE(alx_ids); j++) {
            if (list[i].device == alx_ids[j].device) {
                p = &list[i];
                label = alx_ids[j].label;
                break;
            }
        }
    }
    if (!p)
        return;
    uint64_t bar0 = pci_bar(p, 0);
    if (!bar0 || (bar0 & 1))
        return;
    alx_mmio = mmio_map(bar0, 0x4000);
    if (!alx_mmio)
        return;
    pci_enable_dma(p);
    pci_claim(p, "alx");

    /* Disable interrupts and read permanent station address */
    alx_wr32(ALX_IMR, 0);
    uint32_t sta0 = alx_rd32(ALX_MAC_STA_ADDR0);
    uint32_t sta1 = alx_rd32(ALX_MAC_STA_ADDR1);
    alx_dev.mac[0] = (uint8_t)(sta1 >> 8);
    alx_dev.mac[1] = (uint8_t)sta1;
    alx_dev.mac[2] = (uint8_t)(sta0 >> 24);
    alx_dev.mac[3] = (uint8_t)(sta0 >> 16);
    alx_dev.mac[4] = (uint8_t)(sta0 >> 8);
    alx_dev.mac[5] = (uint8_t)sta0;

    /* Allocate single 4K DMA page for TPD + RFD + RRD rings */
    uint64_t ringp = dma_alloc_page();
    if (!ringp)
        return;
    uint8_t *ringv = P2V(ringp);
    alx_tx  = (volatile struct alx_tpd *)(ringv + 0);
    alx_rfd = (volatile struct alx_rfd *)(ringv + 1024);
    alx_rrd = (volatile struct alx_rrd *)(ringv + 2048);

    for (int i = 0; i < ALX_NRX; i += 2) {
        uint64_t a = dma_alloc_page(), b = dma_alloc_page();
        if (!a || !b)
            return;
        alx_rxphys[i] = a;
        alx_rxphys[i + 1] = a + ALX_BUFSZ;
        alx_txphys[i] = b;
        alx_txphys[i + 1] = b + ALX_BUFSZ;
    }
    for (int i = 0; i < ALX_NRX; i++) {
        alx_rxbuf[i] = P2V(alx_rxphys[i]);
        alx_txbuf[i] = P2V(alx_txphys[i]);
        alx_rfd[i].addr = alx_rxphys[i];
    }

    alx_wr32(ALX_RFD_ADDR_HI, 0);
    alx_wr32(ALX_RFD_HEAD_ADDR_LO, (uint32_t)(ringp + 1024));
    alx_wr32(ALX_RFD_RING_SIZE, ALX_NRX);
    alx_wr32(ALX_RFD_BUF_SIZE, ALX_BUFSZ);
    alx_wr32(ALX_RRD_ADDR_LO, (uint32_t)(ringp + 2048));
    alx_wr32(ALX_RRD_RING_SIZE, ALX_NRX);
    alx_wr32(ALX_TPD_PRI0_ADDR_LO, (uint32_t)ringp);
    alx_wr32(ALX_TPD_RING_SIZE, ALX_NTX);
    alx_wr16(ALX_MB_RFD_PROD_IDX, ALX_NRX - 1);
    alx_wr32(ALX_TXQ_CTRL, alx_rd32(ALX_TXQ_CTRL) | (1u << 5));
    alx_wr32(ALX_RXQ_CTRL, alx_rd32(ALX_RXQ_CTRL) | (1u << 31));
    alx_wr32(ALX_MAC_CTRL, alx_rd32(ALX_MAC_CTRL) | 0x03u | (1u << 25) | (1u << 14));

    ksnprintf(alx_dev.name, sizeof alx_dev.name, "%s (1969:%04x)", label, p->device);
    alx_dev.link_up = alx_link_up;
    alx_dev.send = alx_send;
    alx_dev.poll = alx_poll;
    net_register(&alx_dev);
}
