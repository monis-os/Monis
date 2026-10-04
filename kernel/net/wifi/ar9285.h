/* Atheros AR9285 ("Kite", PCI 168c:002b) hardware layer: chip reset,
 * initialisation tables, calibration, EEPROM, DMA descriptors. Station mode,
 * 2.4 GHz, legacy/HT20 rates, polled (no interrupts), no hardware crypto.
 * The 802.11 logic on top of it lives in wifi.c. */
#pragma once
#include "types.h"

/* AR5416-family DMA descriptor (Linux ath9k struct ar5416_desc), 4-byte aligned.
 * ds_link/ds_data are 32-bit physical addresses (all our DMA memory is < 4 GiB). */
struct ar_desc {
    volatile uint32_t link, data, ctl0, ctl1;
    volatile uint32_t w[20];               /* tx: ctl2..ctl11, status0..9; rx: status0..8 */
};

struct ar9285 {
    volatile uint8_t *regs;
    uint8_t mac[6];
    uint32_t srev;                         /* AR_SREV value */
    int txgain_high;                       /* EEPROM tx gain type: 0 original, 1 high power */
    int xe20;                              /* AR9285E rev 2.0 */
    uint16_t eep[512];                     /* EEPROM words 64.. (the 4K map), host order */
    int eep_valid;
    int cur_freq;                          /* MHz, 0 = none */
    int noise_floor;                       /* last noise floor reading, dBm */
    char err[64];                          /* why the last call failed */
    int last_cal;                          /* last calibration result: 0 ok, -1 offset cal timed out, -2 NF load timed out */
    int aspm;                              /* PCIe ASPM (L0s/L1) enabled on the link at attach time */
    uint32_t rx_frames, rx_crc, rx_phy;    /* statistics: descriptors completed, with CRC errors, with PHY errors */
    uint32_t tx_tries, tx_ok;              /* statistics: frames queued, frames the chip reported sent/acked */
};

/* hardware noise floor in dBm (AR_PHY_CCA[28:20]); the last known value while a calibration is running */
int ar9285_read_nf(struct ar9285 *ah);

/* All return 0 on success or a negative errno, with a message in ah->err. */
/* wake, SREV, EEPROM, MAC address; aspm_enabled = L0s/L1 is enabled in the PCIe Link Control (pci.c ath_pci_aspm_init) */
int ar9285_attach(struct ar9285 *ah, volatile uint8_t *mmio, int aspm_enabled);
int ar9285_reset(struct ar9285 *ah, int freq_mhz);                /* full reset + calibration onto a 2.4 GHz channel */

void ar9285_set_bssid(struct ar9285 *ah, const uint8_t bssid[6], uint16_t aid);
void ar9285_set_rx_filter(struct ar9285 *ah, uint32_t filter);   /* AR_RX_FILTER bits below */
#define AR_FILTER_UCAST   0x0001
#define AR_FILTER_MCAST   0x0002
#define AR_FILTER_BCAST   0x0004
#define AR_FILTER_BEACON  0x0010
#define AR_FILTER_PROM    0x0020
#define AR_FILTER_PROBEREQ 0x0080

/* receive: chain of descriptors, each pointing at a buffer; call after ar9285_reset */
void ar9285_rx_desc_init(struct ar_desc *d, uint32_t desc_phys_next, uint32_t buf_phys, uint32_t buf_len);
void ar9285_rx_start(struct ar9285 *ah, uint32_t first_desc_phys);    /* RXDP, RX enable, PCU receive on */
/* 1 when the hardware finished this descriptor; *len, *rssi (dB above noise), *rate (hw code), *ok
 * (no CRC/PHY error) are filled in. The caller re-arms it with ar9285_rx_desc_init. */
int ar9285_rx_desc_done(const struct ar_desc *d, int *len, int *rssi, int *rate, int *ok);
unsigned ar9285_rx_desc_errors(const struct ar_desc *d);          /* bit 0 CRC error, bit 1 PHY error */

/* transmit on the single data queue (queue 0) */
void ar9285_tx_desc_fill(struct ar_desc *d, uint32_t buf_phys, uint32_t len, int rate_code, int no_ack);
void ar9285_tx_start(struct ar9285 *ah, uint32_t desc_phys);     /* AR_QTXDP(0) + AR_Q_TXE */
/* 1 when done; *acked = the peer acknowledged it (always 1 for no_ack frames) */
int ar9285_tx_desc_done(const struct ar_desc *d, int *acked);
int ar9285_tx_busy(struct ar9285 *ah);                            /* queue 0 still has frames */

/* hardware rate codes (ds_ctl3 / rx status) */
#define AR_RATE_1M   0x1b
#define AR_RATE_2M   0x1a
#define AR_RATE_5_5M 0x19
#define AR_RATE_11M  0x18
#define AR_RATE_6M   0x0b
#define AR_RATE_9M   0x0f
#define AR_RATE_12M  0x0a
#define AR_RATE_18M  0x0e
#define AR_RATE_24M  0x09
#define AR_RATE_36M  0x0d
#define AR_RATE_48M  0x08
#define AR_RATE_54M  0x0c
