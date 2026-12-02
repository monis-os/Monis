/* JMicron JMC250 (gigabit) / JMC260 (fast) PCI Express Ethernet: the wired
 * port of the ASUS K52 laptops. Polled from the timer tick like the e1000.
 * Every packet sent uses two descriptors (a header and one buffer); received
 * frames start with a 10-byte pad. Register layout from the Linux jme driver.
 * Not testable under QEMU: written against the documented behaviour. */
#include "net.h"
#include "pci.h"
#include "hw.h"
#include "lib.h"
#include "arch.h"

/* MAC block */
#define TXCS      0x000
#define TXDBA_LO  0x004
#define TXDBA_HI  0x008
#define TXQDC     0x00C
#define TXNDA     0x010
#define TXMCS     0x014
#define RXCS      0x020
#define RXDBA_LO  0x024
#define RXDBA_HI  0x028
#define RXQDC     0x02C
#define RXNDA     0x030
#define RXMCS     0x034
#define RXUMA_LO  0x038
#define RXUMA_HI  0x03C
#define RXMCHT_LO 0x040
#define RXMCHT_HI 0x044
#define SMI       0x050
#define GHC       0x054
#define PMCS      0x060
/* PHY block */
#define PHY_LINK  0x430
#define SMBCSR    0x440
/* misc block */
#define GPREG0    0x808
#define GPREG1    0x80C
#define IEVE      0x820
#define IENC      0x82C

#define TXCS_ENABLE       0x00000001
#define TXCS_BURST        0x00000004
#define TXCS_DMASIZE_128B 0x00000010
#define TXCS_QUEUE0S      0x00000100
#define TXCS_VALUE        (TXCS_BURST | TXCS_DMASIZE_128B)     /* FIFO threshold 4 QW, queue 0 */

#define RXCS_ENABLE       0x00000001
#define RXCS_QST          0x00000004
#define RXCS_VALUE        (0x30000000 | 0x03000000 | 0x00000800) /* 128T, 128B requests, 32 retries */

#define TXMCS_PADDING     0x00000001
#define TXMCS_CRC         0x00000002
#define TXMCS_COLLISION   0x00000004
#define TXMCS_CARRIERSENSE 0x00000008
#define TXMCS_BACKOFF     0x00000010
#define TXMCS_DEFER       0x00000020
#define TXMCS_DEFAULT     (0x40000000 | 0x20000000 | 0x00000300 | TXMCS_DEFER | TXMCS_CRC | TXMCS_PADDING)

#define RXMCS_CHECKSUM    0x00000001
#define RXMCS_PREPAD      0x00000002
#define RXMCS_VTAGRM      0x00000004
#define RXMCS_FLOWCTRL    0x00000008
#define RXMCS_UNIFRAME    0x00000100
#define RXMCS_BRDFRAME    0x00000400

#define GHC_LINK_POLL     0x00000001
#define GHC_SPEED         0x00000030
#define GHC_SPEED_10M     0x00000010
#define GHC_SPEED_100M    0x00000020
#define GHC_SPEED_1000M   0x00000030
#define GHC_DPX           0x00000040
#define GHC_TXMAC_CLK     0x00300000
#define GHC_TXMAC_GPHY    0x00100000
#define GHC_TXMAC_PCIE    0x00200000
#define GHC_TO_CLK        0x00C00000
#define GHC_TO_GPHY       0x00400000
#define GHC_TO_PCIE       0x00800000
#define GHC_SWRST         0x40000000

#define SMI_OP_REQ        0x00000010
#define SMI_OP_WRITE      0x00000020

#define LINK_SPEED        0x0000C000
#define LINK_100M         0x00004000
#define LINK_1000M        0x00008000
#define LINK_DUPLEX       0x00002000
#define LINK_RESOLVED     0x00000800
#define LINK_UP           0x00000400

#define SMBCSR_EEPROMD    0x00000020
#define SMBCSR_RELOAD     0x00010000
#define SMBCSR_CNACK      0x00020000

#define GPREG0_DEFAULT    (0x00300000 | 0x00000200 | 0x00000001)  /* PCI limit 4, 1 us timer, PHY 1 */
#define GPREG1_PCREQN     0x00020000
#define GPREG1_RXCLKOFF   0x04000000
#define INTR_RX0EMP       0x00001000

#define FLAG_OWN          0x80
#define RXWB_OWN          0x80000000u      /* in dword 0 of a written-back rx descriptor */
#define RXWB_DONE         0x80              /* desccnt: write-back complete */
#define PREPAD            10

#define NRX    32
#define NTX    64                           /* 32 packets: header + buffer each */
#define BUFSZ  2048
#define RXLEN  1600

struct desc {
    volatile uint32_t dw[4];
};

static volatile uint8_t *regs;
static struct desc *rx, *tx;
static uint64_t rxdma, txdma;
static uint8_t *rxbuf[NRX], *txbuf[NTX / 2];
static uint64_t rxphys[NRX], txphys[NTX / 2];
static unsigned rx_cur, tx_cur;
static uint32_t ghc, gpreg1;
static bool running;
static uint32_t last_link;
static uint64_t next_link_check;
static struct netdev dev;

static uint32_t rd(uint32_t r) { return *(volatile uint32_t *)(regs + r); }
static void wr(uint32_t r, uint32_t v) { *(volatile uint32_t *)(regs + r) = v; }
static void wrf(uint32_t r, uint32_t v) { wr(r, v); (void)rd(r); }   /* write, then flush */

static int mdio_read(int reg)
{
    wr(SMI, SMI_OP_REQ | (1u << 6) | ((uint32_t)reg << 11));
    for (int i = 0; i < 1000; i++) {
        uint32_t v = rd(SMI);
        if (!(v & SMI_OP_REQ))
            return (int)(v >> 16);
        udelay(20);
    }
    return -1;
}

static void mdio_write(int reg, uint16_t val)
{
    wr(SMI, SMI_OP_WRITE | SMI_OP_REQ | ((uint32_t)val << 16) | (1u << 6) | ((uint32_t)reg << 11));
    for (int i = 0; i < 1000 && (rd(SMI) & SMI_OP_REQ); i++)
        udelay(20);
}

static void clocks(bool on)
{
    if (on) {
        gpreg1 &= ~GPREG1_RXCLKOFF;
        ghc |= (ghc & GHC_SPEED) == GHC_SPEED_1000M ? GHC_TO_GPHY | GHC_TXMAC_GPHY : GHC_TO_PCIE | GHC_TXMAC_PCIE;
    } else {
        gpreg1 |= GPREG1_RXCLKOFF;
        ghc &= ~(GHC_TO_CLK | GHC_TXMAC_CLK);
    }
    wrf(GPREG1, gpreg1);
    wrf(GHC, ghc);
}

static void reset_mac(void)
{
    ghc &= ~(GHC_SPEED | GHC_DPX);
    wrf(GHC, ghc);
    clocks(true);
    udelay(1);
    wrf(GHC, ghc | GHC_SWRST);
    udelay(1);
    clocks(false);
    udelay(1);
    wrf(GHC, ghc);
    udelay(1);
    clocks(true);
    udelay(1);
    clocks(false);
    static const uint32_t zero[] = { RXDBA_LO, RXDBA_HI, RXQDC, RXNDA, TXDBA_LO, TXDBA_HI, TXQDC, TXNDA,
                                     RXMCHT_LO, RXMCHT_HI };
    for (size_t i = 0; i < ARRAY_SIZE(zero); i++)
        wr(zero[i], 0);
    wr(GPREG0, GPREG0_DEFAULT);
}

static void rx_desc_clean(unsigned i)
{
    struct desc *d = &rx[i];
    d->dw[0] = 0;
    d->dw[1] = RXLEN;
    d->dw[2] = (uint32_t)(rxphys[i] >> 32);
    d->dw[3] = (uint32_t)rxphys[i];
    __asm__ volatile("" ::: "memory");
    d->dw[0] = (uint32_t)(FLAG_OWN | 0x40) << 24;          /* own + interrupt */
}

static void start_engines(void)
{
    for (unsigned i = 0; i < NRX; i++)
        rx_desc_clean(i);
    for (unsigned i = 0; i < NTX; i++)
        tx[i].dw[0] = tx[i].dw[1] = tx[i].dw[2] = tx[i].dw[3] = 0;
    rx_cur = tx_cur = 0;

    wr(RXCS, RXCS_VALUE);
    wr(RXDBA_LO, (uint32_t)rxdma);
    wr(RXDBA_HI, (uint32_t)(rxdma >> 32));
    wr(RXNDA, (uint32_t)rxdma);
    wr(RXQDC, NRX);
    wr(RXUMA_LO, dev.mac[0] | dev.mac[1] << 8 | dev.mac[2] << 16 | (uint32_t)dev.mac[3] << 24);
    wr(RXUMA_HI, dev.mac[4] | dev.mac[5] << 8);
    wr(RXMCS, RXMCS_VTAGRM | RXMCS_PREPAD | RXMCS_FLOWCTRL | RXMCS_CHECKSUM | RXMCS_UNIFRAME | RXMCS_BRDFRAME);
    wrf(RXCS, RXCS_VALUE | RXCS_ENABLE | RXCS_QST);

    wr(TXCS, TXCS_VALUE);
    wr(TXDBA_LO, (uint32_t)txdma);
    wr(TXDBA_HI, (uint32_t)(txdma >> 32));
    wr(TXNDA, (uint32_t)txdma);
    wr(TXQDC, NTX);
    wrf(TXCS, TXCS_VALUE | TXCS_ENABLE);
    clocks(true);
    running = true;
}

/* adopt the speed/duplex the PHY negotiated */
static void link_changed(uint32_t link)
{
    running = false;
    wrf(RXCS, RXCS_VALUE);                     /* stop both engines */
    wrf(TXCS, TXCS_VALUE);
    if (!(link & LINK_UP))
        return;
    ghc &= ~(GHC_SPEED | GHC_DPX | GHC_TO_CLK | GHC_TXMAC_CLK);
    switch (link & LINK_SPEED) {
    case LINK_1000M: ghc |= GHC_SPEED_1000M; break;
    case LINK_100M: ghc |= GHC_SPEED_100M; break;
    default: ghc |= GHC_SPEED_10M; break;
    }
    if (link & LINK_DUPLEX) {
        wr(TXMCS, TXMCS_DEFAULT);
        ghc |= GHC_DPX;
    } else {
        wr(TXMCS, TXMCS_DEFAULT | TXMCS_BACKOFF | TXMCS_CARRIERSENSE | TXMCS_COLLISION);
    }
    wrf(GHC, ghc);
    wrf(GPREG1, gpreg1);
    start_engines();
    kprintf("net: JMicron link up, %s Mbit/s, %s duplex\n",
            (link & LINK_SPEED) == LINK_1000M ? "1000" : (link & LINK_SPEED) == LINK_100M ? "100" : "10",
            link & LINK_DUPLEX ? "full" : "half");
}

static bool link_up(struct netdev *d)
{
    (void)d;
    return (rd(PHY_LINK) & LINK_UP) && running;
}

static int send(struct netdev *d, const void *frame, size_t len)
{
    (void)d;
    if (!running)
        return -ENETDOWN;
    if (len > BUFSZ)
        return -EMSGSIZE;
    struct desc *h = &tx[tx_cur], *b = &tx[tx_cur + 1];
    if (h->dw[0] & ((uint32_t)FLAG_OWN << 24))
        return -EAGAIN;                        /* still queued */
    unsigned slot = tx_cur / 2;
    memcpy(txbuf[slot], frame, len);
    if (len < 60) {                            /* pad runt frames ourselves */
        memset(txbuf[slot] + len, 0, 60 - len);
        len = 60;
    }
    b->dw[1] = (uint32_t)len;
    b->dw[2] = (uint32_t)(txphys[slot] >> 32);
    b->dw[3] = (uint32_t)txphys[slot];
    b->dw[0] = (uint32_t)FLAG_OWN << 24;
    h->dw[1] = 0;
    h->dw[2] = (uint32_t)len;                  /* packet size */
    h->dw[3] = 0;
    __asm__ volatile("" ::: "memory");
    h->dw[0] = (uint32_t)FLAG_OWN << 24;       /* header last: the chip may start at once */
    tx_cur = (tx_cur + 2) % NTX;
    __asm__ volatile("" ::: "memory");
    wr(TXCS, TXCS_VALUE | TXCS_QUEUE0S | TXCS_ENABLE);
    return 0;
}

static void poll(struct netdev *d)
{
    (void)d;
    uint64_t now = timer_ticks();
    if (now >= next_link_check) {
        next_link_check = now + 500;
        uint32_t link = rd(PHY_LINK);
        if ((link & LINK_UP) && !(link & LINK_RESOLVED))
            link &= ~LINK_UP;                  /* still negotiating */
        uint32_t key = link & (LINK_UP | LINK_SPEED | LINK_DUPLEX);
        if (key != last_link) {
            last_link = key;
            link_changed(link);
        }
    }
    if (!running)
        return;
    int done = 0;
    for (; done < NRX; done++) {
        struct desc *r = &rx[rx_cur];
        uint32_t dw0 = r->dw[0], dw1 = r->dw[1];
        if ((dw0 & RXWB_OWN) || !((dw1 >> 24) & RXWB_DONE))
            break;
        uint32_t size = dw1 & 0xFFFF, err = (dw1 >> 16) & 0xFF, count = (dw1 >> 24) & 0x7F;
        if (!err && count <= 1 && size > PREPAD + ETH_HDR && size <= RXLEN)
            net_rx(rxbuf[rx_cur] + PREPAD, size - PREPAD);
        rx_desc_clean(rx_cur);
        rx_cur = (rx_cur + 1) % NRX;
    }
    uint32_t ev = rd(IEVE);
    if ((ev & INTR_RX0EMP) || done == NRX) {   /* ran out of buffers: restart the receiver */
        wr(IEVE, INTR_RX0EMP);
        wr(RXCS, RXCS_VALUE | RXCS_ENABLE | RXCS_QST);
    }
}

void jme_init(void)
{
    struct pci_dev list[8], *p = NULL;
    int n = pci_find_class(0x02, 0x00, 0x00, list, 8);
    for (int i = 0; i < n && !p; i++)
        if (list[i].vendor == 0x197B && (list[i].device == 0x0250 || list[i].device == 0x0260))
            p = &list[i];
    if (!p)
        return;
    uint64_t bar = pci_bar(p, 0);
    if (!bar)
        return;
    pci_enable_dma(p);
    pci_claim(p, "jme");
    regs = mmio_map(bar, 0x4000);

    wr(IENC, 0xFFFFFFFF);                      /* polled: no interrupts */
    wr(PMCS, 0xFFFF0000);                      /* clear wake-up status */
    uint32_t smb = rd(SMBCSR);
    if (smb & SMBCSR_EEPROMD) {                /* reload the MAC address etc. from the EEPROM */
        wr(SMBCSR, smb | SMBCSR_CNACK);
        wr(SMBCSR, smb | SMBCSR_RELOAD);
        mdelay(12);
        for (int i = 0; i < 2000 && (rd(SMBCSR) & SMBCSR_RELOAD); i++)
            udelay(1000);
    }
    uint32_t lo = rd(RXUMA_LO), hi = rd(RXUMA_HI);
    for (int i = 0; i < 4; i++)
        dev.mac[i] = (uint8_t)(lo >> (8 * i));
    dev.mac[4] = (uint8_t)hi;
    dev.mac[5] = (uint8_t)(hi >> 8);

    ghc = 0;
    gpreg1 = GPREG1_PCREQN;
    reset_mac();
    wr(GPREG1, gpreg1);

    int bmcr = mdio_read(0);                   /* PHY: power up, restart autonegotiation */
    if (bmcr >= 0)
        mdio_write(0, (uint16_t)((bmcr & ~0x0800) | 0x1000 | 0x0200));

    rxdma = dma_alloc_page();
    txdma = dma_alloc_page();
    if (!rxdma || !txdma)
        return;
    rx = P2V(rxdma);
    tx = P2V(txdma);
    for (int i = 0; i < NRX; i += 2) {
        uint64_t a = dma_alloc_page();
        if (!a)
            return;
        rxphys[i] = a;
        rxphys[i + 1] = a + BUFSZ;
        rxbuf[i] = P2V(rxphys[i]);
        rxbuf[i + 1] = P2V(rxphys[i + 1]);
    }
    for (int i = 0; i < NTX / 2; i += 2) {
        uint64_t a = dma_alloc_page();
        if (!a)
            return;
        txphys[i] = a;
        txphys[i + 1] = a + BUFSZ;
        txbuf[i] = P2V(txphys[i]);
        txbuf[i + 1] = P2V(txphys[i + 1]);
    }
    last_link = 0;
    next_link_check = 0;
    ksnprintf(dev.name, sizeof dev.name, "JMicron JMC%s (197b:%04x)", p->device == 0x0250 ? "250" : "260", p->device);
    dev.link_up = link_up;
    dev.send = send;
    dev.poll = poll;
    net_register(&dev);
}
