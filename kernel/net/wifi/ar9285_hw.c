/*
 * Copyright (c) 2008-2011 Atheros Communications Inc.
 *
 * Permission to use, copy, modify, and/or distribute this software for any
 * purpose with or without fee is hereby granted, provided that the above
 * copyright notice and this permission notice appear in all copies.
 *
 * THE SOFTWARE IS PROVIDED "AS IS" AND THE AUTHOR DISCLAIMS ALL WARRANTIES
 * WITH REGARD TO THIS SOFTWARE INCLUDING ALL IMPLIED WARRANTIES OF
 * MERCHANTABILITY AND FITNESS. IN NO EVENT SHALL THE AUTHOR BE LIABLE FOR
 * ANY SPECIAL, DIRECT, INDIRECT, OR CONSEQUENTIAL DAMAGES OR ANY DAMAGES
 * WHATSOEVER RESULTING FROM LOSS OF USE, DATA OR PROFITS, WHETHER IN AN
 * ACTION OF CONTRACT, NEGLIGENCE OR OTHER TORTIOUS ACTION, ARISING OUT OF
 * OR IN CONNECTION WITH THE USE OR PERFORMANCE OF THIS SOFTWARE.
 *
 * Ported for Monis from Linux ath9k (AR9285 paths only).
 *
 * Source: drivers/net/wireless/ath/ath9k/{hw.c,ar5008_phy.c,ar9002_phy.c,
 * ar9002_hw.c,ar9002_calib.c,ar9002_mac.c,calib.c,eeprom.c,eeprom_4k.c,
 * mac.c,reg.h} and drivers/net/wireless/ath/{hw.c,reg.h} (ath_hw.c/ath_reg.h
 * in the scratch tree) and pci.c (ath_pci_eeprom_read). Every AR_SREV_*
 * branch has been resolved for AR9285 1.2+ (macVersion 0xC0) only; 5 GHz,
 * HT40, BT coex/MCI, WoW, power save, TSF, LEDs, GPIO/rfkill, ANI (beyond
 * the INI defaults) and interrupt-driven operation are out of scope and
 * have been dropped. See the function-level comments for exactly which
 * Linux function each block was ported from, and REPORT-level notes (in
 * the handback message) for every simplification made relative to Linux.
 */

#include "types.h"
#include "hw.h"
#include "lib.h"
#include "ar9285.h"
#include "ar9285_ini.h"

/* ---------------------------------------------------------------------
 * Register offsets and field masks (Linux drivers/net/wireless/ath/ath9k/reg.h
 * and drivers/net/wireless/ath/reg.h, AR9285-resolved: non-9100, non-9340,
 * non-9300+, so the *_ah()-conditional macros collapse to the constants
 * below).
 * ------------------------------------------------------------------- */

/* RTC / reset (reg.h) */
#define AR_RTC_RC               0x7000
#define AR_RTC_RC_M              0x00000003
#define AR_RTC_RC_MAC_WARM       0x00000001
#define AR_RTC_RC_MAC_COLD       0x00000002
#define AR_RTC_RESET             0x7040
#define AR_RTC_STATUS            0x7044
#define AR_RTC_STATUS_M          0x0000000f
#define AR_RTC_STATUS_ON         0x00000002
#define AR_RTC_SLEEP_CLK         0x7048
#define AR_RTC_FORCE_DERIVED_CLK 0x00000002
#define AR_RTC_FORCE_WAKE        0x704c
#define AR_RTC_FORCE_WAKE_EN     0x00000001
#define AR_RTC_FORCE_WAKE_ON_INT 0x00000002
#define AR_RTC_PLL_CONTROL       0x7014
#define AR_RTC_PLL_DIV           0x0000001f
#define AR_RTC_PLL_DIV2          0x00000020
#define AR_RTC_PLL_REFDIV_5      0x000000c0

#define AR_RC                    0x4000
#define AR_RC_AHB                0x00000001
#define AR_RC_HOSTIF             0x00000100

#define AR_SREV                  0x4020
#define AR_SREV_VERSION          0x000000f0
#define AR_SREV_VERSION_S        4
#define AR_SREV_VERSION_9285     0xC0

#define AR_INTR_SYNC_CAUSE       0x4028
#define AR_INTR_SYNC_ENABLE      0x402c
#define AR_INTR_SYNC_LOCAL_TIMEOUT     0x00002000
#define AR_INTR_SYNC_RADM_CPL_TIMEOUT  0x00001000

#define AR_GPIO_INPUT_EN_VAL     0x4054
#define AR_GPIO_JTAG_DISABLE     0x00020000

#define AR_AN_SYNTH9             0x7868

#define RTC_PLL_SETTLE_DELAY_US  100     /* AR9285 is not AR_SREV_9340 */
#define AH_WAIT_TIMEOUT_US       100000
#define AH_TIME_QUANTUM_US       10

/* Core MAC/PCU (drivers/net/wireless/ath/reg.h -> ath_reg.h) */
#define AR_STA_ID0               0x8000
#define AR_STA_ID1               0x8004
#define AR_STA_ID1_SADH_MASK     0x0000ffff
#define AR_STA_ID1_STA_AP        0x00010000
#define AR_STA_ID1_ADHOC         0x00020000
#define AR_STA_ID1_RTS_USE_DEF   0x00800000
#define AR_STA_ID1_BASE_RATE_11B 0x02000000
#define AR_STA_ID1_KSRCH_MODE    0x10000000
#define AR_STA_ID1_PRESERVE_SEQNUM 0x20000000
#define AR_BSSMSKL               0x80e0
#define AR_BSSMSKU               0x80e4

#define AR_BSS_ID0               0x8008
#define AR_BSS_ID1               0x800C
#define AR_BSS_ID1_AID_S         16

#define AR_DEF_ANTENNA           0x8058
#define AR_RX_FILTER             0x803C
#define AR_MCAST_FIL0            0x8040
#define AR_MCAST_FIL1            0x8044

#define AR_ISR                   0x0080
#define AR_IMR                   0x00a0

#define AR_CR                    0x0008
#define AR_CR_RXE                0x00000004   /* not AR_SREV_9300_20_OR_LATER */
#define AR_RXDP                  0x000C

#define AR_Q_TXE                 0x0840
#define AR_Q0_TXDP               0x0800
#define AR_QTXDP(i)              (AR_Q0_TXDP + ((i) << 2))

#define AR_DIAG_SW               0x8048
#define AR_DIAG_ENCRYPT_DIS      0x00000008 /* ath9k reg.h:1693 */
#define AR_DIAG_DECRYPT_DIS      0x00000010 /* ath9k reg.h:1694 */
#define AR_DIAG_RX_DIS           0x00000020
#define AR_DIAG_RX_ABORT         0x02000000

#define AR_OBS                   0x4080     /* not 9340/9300+ */

#define AR_CFG_LED               0x1f04
#define AR_CFG_SCLK_32KHZ        0x00000003

/* EEPROM (pci.c ath_pci_eeprom_read path) */
#define AR5416_EEPROM_OFFSET     0x2000
#define AR5416_EEPROM_S          2
#define AR_EEPROM_STATUS_DATA          0x407c   /* not 9340/9300+ */
#define AR_EEPROM_STATUS_DATA_VAL      0x0000ffff
#define AR_EEPROM_STATUS_DATA_BUSY     0x00010000
#define AR_EEPROM_STATUS_DATA_PROT_ACCESS 0x00040000
#define AR5416_EEPROM_MAGIC      0xa55a
#define AR5416_EEP4K_START_LOC   64
#define AR5416_EEP_VER           0xE
#define AR5416_EEP_VER_MAJOR_MASK 0xF000
#define AR5416_EEP_VER_MAJOR_SHIFT 12
#define AR5416_EEP_VER_MINOR_MASK 0x0FFF
#define AR5416_EEP_MINOR_VER_2   0x2
#define AR5416_EEP_MINOR_VER_3   0x3
#define AR5416_EEP_TXGAIN_HIGH_POWER 1
#define AR_EEPROM_MODAL_SPURS    5
#define AR_NO_SPUR               0x8000
#define AR_BASE_FREQ_2GHZ        2300
#define AR_SPUR_FEEQ_BOUND_HT20  10

/* Baseband/PHY (ar9002_phy.h) */
#define AR_PHY_BASE              0x9800
#define AR_PHY(n)                (AR_PHY_BASE + ((n) << 2))
#define AR_PHY_ADC_SERIAL_CTL    0x9830
#define AR_PHY_SEL_INTERNAL_ADDAC 0x00000000
#define AR_PHY_SEL_EXTERNAL_RADIO 0x00000001
#define AR_PHY_ACTIVE            0x981C
#define AR_PHY_ACTIVE_EN         0x00000001
#define AR_PHY_ACTIVE_DIS        0x00000000
#define AR_PHY_TURBO             0x9804
#define AR_PHY_FC_DYN2040_EN     0x00000004
#define AR_PHY_FC_DYN2040_PRI_CH 0x00000010
#define AR_PHY_FC_HT_EN          0x00000040
#define AR_PHY_FC_SHORT_GI_40    0x00000080
#define AR_PHY_FC_WALSH          0x00000100
#define AR_PHY_FC_SINGLE_HT_LTF1 0x00000200
#define AR_PHY_FC_ENABLE_DAC_FIFO 0x00000800
#define AR_PHY_TIMING3           0x9814
#define AR_PHY_TIMING3_DSC_MAN   0xFFFE0000
#define AR_PHY_TIMING3_DSC_MAN_S 17
#define AR_PHY_TIMING3_DSC_EXP   0x0001E000
#define AR_PHY_TIMING3_DSC_EXP_S 13
#define AR_PHY_HALFGI            0x99D0
#define AR_PHY_HALFGI_DSC_MAN    0x0007FFF0
#define AR_PHY_HALFGI_DSC_MAN_S  4
#define AR_PHY_HALFGI_DSC_EXP    0x0000000F
#define AR_PHY_HALFGI_DSC_EXP_S  0
#define COEF_SCALE_S             24

#define AR_PHY_SYNTH_CONTROL     0x9874
#define AR_PHY_CCK_TX_CTRL       0xA204
#define AR_PHY_CCK_TX_CTRL_JAPAN 0x00000010
#define CHANSEL_DIV              15
#define CHANSEL_2G(f)            (((f) * 0x10000) / CHANSEL_DIV)

#define AR_PHY_RX_CHAINMASK      0x99a4
#define AR_PHY_CAL_CHAINMASK     0xA39C
#define AR_SELFGEN_MASK          0x832c

#define AR_PHY_MODE              0xA200
#define AR_PHY_MODE_DYNAMIC      0x04

#define AR_2040_MODE             0x8318
#define AR_GTXTO                 0x0064
#define AR_GTXTO_TIMEOUT_LIMIT_S 16
#define AR_CST                   0x006C
#define AR_CST_TIMEOUT_LIMIT_S   16

#define AR_D_GBL_IFS_SIFS        0x1030
#define AR_D_GBL_IFS_SLOT        0x1070
#define AR_D_GBL_IFS_EIFS        0x10b0
#define AR_TIME_OUT              0x8014
#define AR_TIME_OUT_ACK_S        0
#define AR_TIME_OUT_CTS_S        16
#define ATH9K_CLOCK_RATE_2GHZ_OFDM 44

/* Queue (QCU) / DCU (mac.c ath9k_hw_resettxqueue, INIT_* defaults) */
#define AR_Q0_MISC               0x09c0
#define AR_QMISC(i)              (AR_Q0_MISC + ((i) << 2))
#define AR_Q_MISC_DCU_EARLY_TERM_REQ 0x00000800
#define AR_D0_LCL_IFS            0x1040
#define AR_DLCL_IFS(i)           (AR_D0_LCL_IFS + ((i) << 2))
#define AR_D_LCL_IFS_CWMIN_S     0
#define AR_D_LCL_IFS_CWMAX_S     10
#define AR_D_LCL_IFS_AIFS_S      20
#define AR_D0_RETRY_LIMIT        0x1080
#define AR_DRETRY_LIMIT(i)       (AR_D0_RETRY_LIMIT + ((i) << 2))
#define AR_D_RETRY_LIMIT_FR_SH_S  0
#define AR_D_RETRY_LIMIT_STA_SH_S 8
#define AR_D_RETRY_LIMIT_STA_LG_S 14
#define AR_D0_MISC               0x1100
#define AR_DMISC(i)              (AR_D0_MISC + ((i) << 2))
#define AR_D_MISC_FRAG_WAIT_EN   0x00000100
#define AR_D_MISC_CW_BKOFF_EN    0x00001000
#define AR_D0_CHNTIME            0x10c0
#define AR_DCHNTIME(i)           (AR_D0_CHNTIME + ((i) << 2))
#define INIT_AIFS                2
#define INIT_CWMIN               15
#define INIT_CWMAX               1023
#define INIT_SH_RETRY            10
#define INIT_LG_RETRY            10
#define INIT_SSH_RETRY           32
#define INIT_SLG_RETRY           32

/* DMA (hw.c ath9k_hw_set_dma) */
#define AR_TXCFG                 0x0030
#define AR_TXCFG_DMASZ_MASK      0x00000007
#define AR_TXCFG_DMASZ_128B      0x00000005
#define AR_FTRIG                 0x000003F0
#define AR_FTRIG_S               4
#define AR_FTRIG_256B            0x00000040   /* AR9285: tx_trig_level (hw.c:482) */
#define AR_RXCFG                 0x0034
#define AR_RXCFG_DMASZ_MASK      0x00000007
#define AR_RXCFG_DMASZ_128B      0x00000005
#define AR_RXFIFO_CFG            0x8114
#define AR_D0_QCUMASK            0x1000
#define AR_DQCUMASK(i)           (AR_D0_QCUMASK + ((i) << 2))
#define AR_NUM_DCU               10

/* PA/offset calibration (ar9002_phy.h / reg.h, AR9285-specific analog regs) */
#define AR_PHY_AGC_CONTROL       0x9860
#define AR_PHY_AGC_CONTROL_CAL   0x00000001
#define AR_PHY_AGC_CONTROL_NF    0x00000002
#define AR_PHY_AGC_CONTROL_FLTR_CAL 0x00010000
#define AR_PHY_AGC_CONTROL_ENABLE_NF 0x00008000
#define AR_PHY_AGC_CONTROL_NO_UPDATE_NF 0x00020000
#define AR_PHY_CL_CAL_CTL        0xA358
#define AR_PHY_CL_CAL_ENABLE     0x00000002
#define AR_PHY_PARALLEL_CAL_ENABLE 0x00000001
#define AR_PHY_ADC_CTL           0x982C
#define AR_PHY_ADC_CTL_OFF_PWDADC 0x00008000
#define AR_PHY_TPCRG1            0xA258
#define AR_PHY_TPCRG1_PD_CAL_ENABLE 0x00400000

#define AR9285_AN_RF2G1          0x7820
#define AR9285_AN_RF2G1_ENPACAL_S    11
#define AR9285_AN_RF2G1_PDPADRV1_S   25
#define AR9285_AN_RF2G1_PDPADRV2_S   24
#define AR9285_AN_RF2G1_PDPAOUT_S    23
#define AR9285_AN_RF2G2          0x7824
#define AR9285_AN_RF2G2_OFFCAL_S     12
#define AR9285_AN_RF2G3          0x7828
#define AR9285_AN_RF2G3_PDVCCOMP     0x02000000
#define AR9285_AN_RF2G3_PDVCCOMP_S   25
#define AR9285_AN_RF2G5          0x7830
#define AR9285_AN_RF2G5_IC50TX       0xfffff8ff
#define AR9285_AN_RF2G5_IC50TX_SET   0x00000400
#define AR9285_AN_RF2G6          0x7834
#define AR9285_AN_RF2G6_CCOMP        0x00007800
#define AR9285_AN_RF2G6_CCOMP_S      11
#define AR9285_AN_RF2G6_OFFS         0x03f00000
#define AR9285_AN_RF2G6_OFFS_S       20
#define AR9285_AN_RF2G7          0x7838
#define AR9285_AN_RF2G7_PWDDB_S      1
#define AR9285_AN_RF2G7_PADRVGN2TAB0   0xE0000000
#define AR9285_AN_RF2G7_PADRVGN2TAB0_S 29
#define AR9285_AN_RF2G8          0x783C
#define AR9285_AN_RF2G8_PADRVGN2TAB0   0x0001C000
#define AR9285_AN_RF2G8_PADRVGN2TAB0_S 14
#define AR9285_AN_RF2G9          0x7840
#define AR9285_AN_RXTXBB1_SPARE9     0x00000001
#define AR9285_AN_RXTXBB1_SPARE9_S   0
#define AR9285_AN_RXTXBB1        0x7854
#define AR9285_AN_RXTXBB1_PDRXTXBB1_S 5
#define AR9285_AN_RXTXBB1_PDV2I_S     7
#define AR9285_AN_RXTXBB1_PDDACIF_S   8
#define AR9285_AN_TOP2           0x7868
#define AR9285_AN_TOP3           0x786c
#define AR9285_AN_TOP3_PWDDAC_S      23
#define MAX_PACAL_SKIPCOUNT      8

/* Noise floor */
#define AR_PHY_CCA               0x9864
#define AR9280_PHY_MINCCA_PWR    0x1FF00000
#define AR9280_PHY_MINCCA_PWR_S  20
#define AR_PHY_CCA_NOM_VAL_9285_2GHZ -118

/* Board values (eeprom_4k.c ath9k_hw_4k_set_board_values / set_gain) */
#define AR_PHY_SWITCH_COM        0x9964
#define AR_PHY_SWITCH_CHAIN_0    0x9960
#define AR_PHY_TIMING_CTRL4(i)   (0x9920 + ((i) << 12))
#define AR_PHY_TIMING_CTRL4_IQCORR_Q_Q_COFF 0x01F
#define AR_PHY_TIMING_CTRL4_IQCORR_Q_Q_COFF_S 0
#define AR_PHY_TIMING_CTRL4_IQCORR_Q_I_COFF 0x7E0
#define AR_PHY_TIMING_CTRL4_IQCORR_Q_I_COFF_S 5
#define AR_PHY_GAIN_2GHZ         0xA20C
#define AR_PHY_GAIN_2GHZ_XATTEN1_MARGIN 0x0001F000
#define AR_PHY_GAIN_2GHZ_XATTEN1_MARGIN_S 12
#define AR_PHY_GAIN_2GHZ_XATTEN1_DB 0x0000003F
#define AR_PHY_GAIN_2GHZ_XATTEN1_DB_S 0
#define AR_PHY_GAIN_2GHZ_XATTEN2_MARGIN 0x003E0000
#define AR_PHY_GAIN_2GHZ_XATTEN2_MARGIN_S 17
#define AR_PHY_GAIN_2GHZ_XATTEN2_DB 0x00000FC0
#define AR_PHY_GAIN_2GHZ_XATTEN2_DB_S 6
#define AR_PHY_RXGAIN            0x9848
#define AR9280_PHY_RXGAIN_TXRX_ATTEN 0x00003F80
#define AR9280_PHY_RXGAIN_TXRX_ATTEN_S 7
#define AR9280_PHY_RXGAIN_TXRX_MARGIN 0x001FC000
#define AR9280_PHY_RXGAIN_TXRX_MARGIN_S 14

/* Fixed tx power (eeprom_4k.c ath9k_hw_4k_set_txpower, minimal shortcut) */
#define AR_PHY_POWER_TX_RATE1    0x9934
#define AR_PHY_POWER_TX_RATE2    0x9938
#define AR_PHY_POWER_TX_RATE_MAX 0x993c
#define AR_PHY_POWER_TX_RATE_MAX_TPC_ENABLE 0x00000040
#define AR_PHY_POWER_TX_RATE3    0xA234
#define AR_PHY_POWER_TX_RATE4    0xA238
#define AR_PHY_POWER_TX_RATE5    0xA38C
#define AR_PHY_POWER_TX_RATE6    0xA390
#define ATH9K_POW_SM(r, s)       (((r) & 0x3f) << (s))

/* TX/RX descriptor bit layout (mac.h, ar9002_mac.c) */
#define AR_FrameLen              0x00000fff
#define AR_XmitPower0            0x003f0000
#define AR_XmitPower0_S          16
#define AR_TxIntrReq             0x20000000
#define AR_DestIdxValid          0x40000000
#define AR_TxMore                0x00001000
#define AR_DestIdx               0x000FE000
#define AR_DestIdx_S             13
#define AR_FrameType             0x00f00000
#define AR_FrameType_S           20
#define AR_NoAck                 0x01000000
#define AR_DurUpdateEna          0x00008000
#define AR_XmitDataTries0        0x000f0000
#define AR_XmitDataTries0_S      16
#define AR_XmitRate0             0x000000ff
#define AR_XmitRate0_S           0
#define AR_EncrType              0x0c000000
#define AR_EncrType_S            26
#define AR_TxDone                0x00000001
#define AR_FrmXmitOK             0x00000001
#define AR_BufLen                0x00000fff
#define AR_RxIntrReq             0x00002000
#define AR_RxRSSIAnt00           0x000000ff
#define AR_RxRSSIAnt00_S         0
#define AR_RxRate                0xff000000
#define AR_RxRate_S              24
#define AR_DataLen               0x00000fff
#define AR_RxDone                0x00000001
#define AR_RxMore                0x00001000 /* status1 */
#define AR_MichaelErr            0x00000020
#define AR_RxFrameOK             0x00000002
#define AR_CRCErr                0x00000004
#define AR_DecryptCRCErr         0x00000008
#define AR_PHYErr                0x00000010

#define AR_KEYTABLE_TYPE_CLR     0x00000007
#define AR_KEY_CACHE_SIZE        128        /* ath9k ath_reg.h:44; keymax of the AR9285 */
#define AR_KEYTABLE(n)           (0x8800 + (n) * 32)       /* ath_reg.h:42-43 */
#define AR_KEYTABLE_KEY0(n)      (AR_KEYTABLE(n) + 0)
#define AR_KEYTABLE_KEY1(n)      (AR_KEYTABLE(n) + 4)
#define AR_KEYTABLE_KEY2(n)      (AR_KEYTABLE(n) + 8)
#define AR_KEYTABLE_KEY3(n)      (AR_KEYTABLE(n) + 12)
#define AR_KEYTABLE_KEY4(n)      (AR_KEYTABLE(n) + 16)
#define AR_KEYTABLE_TYPE(n)      (AR_KEYTABLE(n) + 20)
#define AR_KEYTABLE_MAC0(n)      (AR_KEYTABLE(n) + 24)
#define AR_KEYTABLE_MAC1(n)      (AR_KEYTABLE(n) + 28)
#define AR_STA_ID1_CRPT_MIC_ENABLE 0x08000000
#define AR_STA_ID1_MCAST_KSRCH   0x80000000

/* ---------------------------------------------------------------------
 * Register access helpers.
 * ------------------------------------------------------------------- */

static inline uint32_t rr32(struct ar9285 *ah, uint32_t off)
{
    return *(volatile uint32_t *)(ah->regs + off);
}

static inline void ww32(struct ar9285 *ah, uint32_t off, uint32_t val)
{
    *(volatile uint32_t *)(ah->regs + off) = val;
}

/* REG_RMW(ah, reg, set, clr) (hw.h) */
static inline void rmw32(struct ar9285 *ah, uint32_t off, uint32_t set, uint32_t clr)
{
    uint32_t v = rr32(ah, off);
    v &= ~clr;
    v |= set;
    ww32(ah, off, v);
}

/* SM(v, s) masked to its field */
#define SMF(v, s, m)  (((uint32_t)(v) << (s)) & (m))

static inline void set_bit32(struct ar9285 *ah, uint32_t off, uint32_t bits)
{
    rmw32(ah, off, bits, 0);
}

static inline void clr_bit32(struct ar9285 *ah, uint32_t off, uint32_t bits)
{
    rmw32(ah, off, 0, bits);
}

/* ath9k_hw_wait(), hw.c:77-93: poll every AH_TIME_QUANTUM_US for up to
 * timeout_us, return 1 if (reg & mask) == val was observed. */
static int reg_wait(struct ar9285 *ah, uint32_t off, uint32_t mask, uint32_t val,
                     uint32_t timeout_us)
{
    uint32_t i;
    for (i = 0; i < timeout_us / AH_TIME_QUANTUM_US; i++) {
        if ((rr32(ah, off) & mask) == val)
            return 1;
        udelay(AH_TIME_QUANTUM_US);
    }
    return (rr32(ah, off) & mask) == val;
}

static void seterr(struct ar9285 *ah, const char *msg)
{
    strlcpy(ah->err, msg, sizeof(ah->err));
    kprintf("ar9285: error: %s (AR_RTC_STATUS=0x%08x AR_RTC_RC=0x%08x AR_SREV=0x%08x)\n", msg,
            rr32(ah, AR_RTC_STATUS), rr32(ah, AR_RTC_RC), rr32(ah, AR_SREV));
}

/* ath9k_hw_mac_to_clks, hw.c:70-75 */
static inline uint32_t mac_to_clks(uint32_t clockrate, uint32_t us)
{
    return us * clockrate;
}

/* ---------------------------------------------------------------------
 * EEPROM byte/word/dword accessors over the 4K-map struct that starts at
 * word AR5416_EEP4K_START_LOC (ah->eep[0] == that word). Struct layout is
 * struct ar5416_eeprom_4k (Linux eeprom.h:313-329,597-615), packed, so a
 * byte offset from the struct's start maps directly onto ah->eep[] as
 * (word = off/2, low byte if off even else high byte) -- same convention
 * Linux uses for its little-endian eeprom words.
 * ------------------------------------------------------------------- */

static inline uint8_t eepb(struct ar9285 *ah, unsigned off)
{
    uint16_t w = ah->eep[off / 2];
    return (off & 1) ? (uint8_t)(w >> 8) : (uint8_t)w;
}

static inline uint16_t eepw(struct ar9285 *ah, unsigned off)
{
    return ah->eep[off / 2];
}

static inline uint32_t eepd(struct ar9285 *ah, unsigned off)
{
    return (uint32_t)eepw(ah, off) | ((uint32_t)eepw(ah, off + 2) << 16);
}

/* base_eep_header_4k byte offsets (struct start = ah->eep word 0) */
#define EEP_OFF_LENGTH    0
#define EEP_OFF_CHECKSUM  2
#define EEP_OFF_VERSION   4
#define EEP_OFF_REGDMN0   8
#define EEP_OFF_MACADDR   12    /* 6 bytes */
#define EEP_OFF_RXMASK    18
#define EEP_OFF_TXMASK    19
#define EEP_OFF_DEVTYPE   30
#define EEP_OFF_TXGAINTYPE 31
/* struct modal_eep_4k_header starts after custData[20] */
#define EEP_OFF_MODAL     52
#define M(off)            (EEP_OFF_MODAL + (off))
#define EEP_OFF_ANTCTRLCHAIN0   M(0)     /* u32 */
#define EEP_OFF_ANTCTRLCOMMON   M(4)     /* u32 */
#define EEP_OFF_TXRXATTENCH0    M(10)
#define EEP_OFF_RXTXMARGINCH0   M(11)
#define EEP_OFF_IQCALICH0       M(22)
#define EEP_OFF_IQCALQCH0       M(23)
#define EEP_OFF_BSWATTEN0       M(31)
#define EEP_OFF_BSWMARGIN0      M(32)
#define EEP_OFF_XATTEN2DB0      M(34)
#define EEP_OFF_XATTEN2MARGIN0  M(35)
#define EEP_OFF_MODALVERSION    M(37)
#define EEP_OFF_SPURCHANS       M(48)    /* 5 * {u16 spurChan; u8 lo; u8 hi;} */

/* ---------------------------------------------------------------------
 * ar9285_attach: wake, RTC status poll, power-on reset, chip-rev check,
 * EEPROM read/checksum, PCIe SerDes.
 *
 * Ported from ath9k_hw_setpower (hw.c:2222), ath9k_hw_set_reset_power_on
 * and ath9k_hw_set_reset (hw.c:1444-1512), the AR_SREV read (reg.h:753-786),
 * ath_pci_eeprom_read (ath9k pci.c:798-816) + ath9k_hw_nvram_swap_data
 * (eeprom.c:156-180) + ath9k_hw_nvram_validate_checksum (eeprom.c:208-222)
 * + ath9k_hw_4k_check_eeprom (eeprom_4k.c:186-227), and
 * ar9002_hw_configpcipowersave's INI-array path (ar9002_hw.c:216-219,
 * non-power-off, AR9280_20_OR_LATER branch which AR9285 takes).
 * ------------------------------------------------------------------- */

static void init_pll(struct ar9285 *ah);

/* ath9k_hw_set_reset_power_on, hw.c:1444-1480 (AR9285: not
 * AR_SREV_9300_20_OR_LATER, so the AR_RC_AHB pulse path is taken). Must run
 * before any wake attempt: a chip fresh out of BIOS sits in RTC SHUTDOWN and
 * only a power-on reset brings it back (real K52JC: wake-first never woke). */
static int reset_power_on(struct ar9285 *ah)
{
    ww32(ah, AR_RTC_FORCE_WAKE, AR_RTC_FORCE_WAKE_EN | AR_RTC_FORCE_WAKE_ON_INT);
    ww32(ah, AR_RC, AR_RC_AHB);
    ww32(ah, AR_RTC_RESET, 0);
    udelay(2);
    ww32(ah, AR_RC, 0);
    ww32(ah, AR_RTC_RESET, 1);
    if (!reg_wait(ah, AR_RTC_STATUS, AR_RTC_STATUS_M, AR_RTC_STATUS_ON,
                  AH_WAIT_TIMEOUT_US)) {
        seterr(ah, "RTC not waking up (power-on reset)");
        return -1;
    }
    return 0;
}

#define AR_RTC_STATUS_SHUTDOWN   0x00000001
#define AR_STA_ID1_PWR_SAV       0x00040000
#define POWER_UP_TIME_US         10000

/* ath9k_hw_set_power_awake, hw.c:2140-2185: a chip in RTC SHUTDOWN gets a
 * power-on reset and PLL first, then FORCE_WAKE is re-asserted every 50 us
 * until AR_RTC_STATUS reads ON. */
static int force_wake(struct ar9285 *ah)
{
    uint32_t st = rr32(ah, AR_RTC_STATUS) & AR_RTC_STATUS_M;
    if (st == AR_RTC_STATUS_SHUTDOWN) {
        if (reset_power_on(ah) < 0)
            return -1;
        init_pll(ah);
    }
    set_bit32(ah, AR_RTC_FORCE_WAKE, AR_RTC_FORCE_WAKE_EN);
    for (int i = POWER_UP_TIME_US / 50; i > 0; i--) {
        if ((rr32(ah, AR_RTC_STATUS) & AR_RTC_STATUS_M) == AR_RTC_STATUS_ON) {
            clr_bit32(ah, AR_STA_ID1, AR_STA_ID1_PWR_SAV);
            return 0;
        }
        udelay(50);
        set_bit32(ah, AR_RTC_FORCE_WAKE, AR_RTC_FORCE_WAKE_EN);
    }
    seterr(ah, "RTC did not wake up");
    return -1;
}

/* ath9k_hw_set_reset, hw.c:1351-1442, AR9285 path (not 9100/9300/9330/
 * 9580/9340): warm or warm+cold MAC reset via AR_RTC_RC. */
static int set_reset(struct ar9285 *ah, int cold)
{
    uint32_t tmp, rst_flags;

    ww32(ah, AR_RTC_FORCE_WAKE, AR_RTC_FORCE_WAKE_EN | AR_RTC_FORCE_WAKE_ON_INT);

    tmp = rr32(ah, AR_INTR_SYNC_CAUSE) &
          (AR_INTR_SYNC_LOCAL_TIMEOUT | AR_INTR_SYNC_RADM_CPL_TIMEOUT);
    if (tmp) {
        ww32(ah, AR_INTR_SYNC_ENABLE, 0);
        ww32(ah, AR_RC, AR_RC_HOSTIF | AR_RC_AHB);
    } else {
        ww32(ah, AR_RC, AR_RC_AHB);
    }

    rst_flags = AR_RTC_RC_MAC_WARM;
    if (cold)
        rst_flags |= AR_RTC_RC_MAC_COLD;

    ww32(ah, AR_RTC_RC, rst_flags);
    udelay(100);
    ww32(ah, AR_RTC_RC, 0);
    if (!reg_wait(ah, AR_RTC_RC, AR_RTC_RC_M, 0, AH_WAIT_TIMEOUT_US)) {
        seterr(ah, "RTC stuck in MAC reset");
        return -1;
    }
    ww32(ah, AR_RC, 0);
    return 0;
}

#define AR_RTC_9160_PLL_DIV      0x000003ff
#define AR_RTC_9160_PLL_REFDIV   0x00003C00
#define AR_RTC_9160_PLL_REFDIV_S 10

/* ath9k_hw_init_pll, hw.c:761-930. AR9285 takes none of the 9485/9565/
 * 9330/9340/9550/9531/9561/9271 special branches: compute the AR9280+ PLL
 * value (ar9002_hw_compute_pll_control, ar9002_phy.c:304-329, installed over
 * the AR5008 one by ar9002_hw hw_attach_ops for AR_SREV_9280_20_OR_LATER),
 * write it, settle, then force the derived RTC sleep clock. */
static void init_pll(struct ar9285 *ah)
{
    /* ar9002_hw_compute_pll_control: 2.4GHz, not half/quarter rate:
     * ref_div = 5, pll_div = 0x2c -> 0x142c */
    uint32_t pll = ((5u << AR_RTC_9160_PLL_REFDIV_S) & AR_RTC_9160_PLL_REFDIV) |
                   (0x2cu & AR_RTC_9160_PLL_DIV);

    ww32(ah, AR_RTC_PLL_CONTROL, pll);
    udelay(RTC_PLL_SETTLE_DELAY_US);
    ww32(ah, AR_RTC_SLEEP_CLK, AR_RTC_FORCE_DERIVED_CLK);
}

/* ath9k_hw_nvram_read via the register-polled PCI path: ath_pci_eeprom_read,
 * ath9k pci.c:798-816. The dummy REG_READ at the trigger address starts the
 * shift-in; poll AR_EEPROM_STATUS_DATA for BUSY|PROT_ACCESS to clear, then
 * take bits [15:0]. */
static int eeprom_read_word(struct ar9285 *ah, uint32_t addr, uint16_t *out)
{
    (void)rr32(ah, AR5416_EEPROM_OFFSET + (addr << AR5416_EEPROM_S));
    if (!reg_wait(ah, AR_EEPROM_STATUS_DATA,
                  AR_EEPROM_STATUS_DATA_BUSY | AR_EEPROM_STATUS_DATA_PROT_ACCESS,
                  0, AH_WAIT_TIMEOUT_US))
        return -1;
    *out = (uint16_t)(rr32(ah, AR_EEPROM_STATUS_DATA) & AR_EEPROM_STATUS_DATA_VAL);
    return 0;
}

static inline uint16_t swab16(uint16_t v)
{
    return (uint16_t)((v << 8) | (v >> 8));
}

/* ath9k_hw_4k_check_eeprom (eeprom_4k.c:186-227): read the whole 4K map
 * (512 words from AR5416_EEP4K_START_LOC), detect byte-swapped magic,
 * validate the XOR checksum (eeprom.c:208-222), check version. Our
 * ar9285.eep[] array holds exactly the struct ar5416_eeprom_4k words. */
static int eeprom_load(struct ar9285 *ah)
{
    uint16_t magic;
    int need_swap = 0;
    unsigned i;
    uint32_t sum;
    uint16_t el;
    int ver, rev;

    /* ath9k_hw_nvram_swap_data reads the magic at AR5416_EEPROM_MAGIC_OFFSET
     * (word 0); word 64 is the 4K struct's length field (real K52JC: 0x0178). */
    if (eeprom_read_word(ah, 0, &magic) < 0) {
        seterr(ah, "EEPROM magic read timed out");
        return -1;
    }
    if (swab16(magic) == AR5416_EEPROM_MAGIC) {
        need_swap = 1;
    } else if (magic != AR5416_EEPROM_MAGIC) {
        ksnprintf(ah->err, sizeof ah->err, "EEPROM magic 0x%04x, want 0xa55a", magic);
        kprintf("ar9285: error: %s\n", ah->err);
        return -1;
    }

    /* A 4 Kbit EEPROM holds 256 words; the 4K struct (SIZE_EEPROM_4K, 376
     * bytes) is words 64..251. Never read past the part. */
    for (i = 0; i < 256 - AR5416_EEP4K_START_LOC; i++) {
        uint16_t w;
        if (eeprom_read_word(ah, AR5416_EEP4K_START_LOC + i, &w) < 0) {
            seterr(ah, "EEPROM read timed out");
            return -1;
        }
        ah->eep[i] = need_swap ? swab16(w) : w;
    }

    el = eepw(ah, EEP_OFF_LENGTH);
    if (need_swap)
        el = swab16(el);
    el = (uint16_t)MIN(el / 2, 256 - AR5416_EEP4K_START_LOC);

    sum = 0;
    for (i = 0; i < el; i++)
        sum ^= ah->eep[i];
    if (sum != 0xffff) {
        ksnprintf(ah->err, sizeof ah->err, "EEPROM checksum 0x%04x, want 0xffff", sum);
        kprintf("ar9285: error: %s\n", ah->err);
        return -1;
    }

    ver = (eepw(ah, EEP_OFF_VERSION) & AR5416_EEP_VER_MAJOR_MASK) >> AR5416_EEP_VER_MAJOR_SHIFT;
    rev = eepw(ah, EEP_OFF_VERSION) & AR5416_EEP_VER_MINOR_MASK;
    if (ver != AR5416_EEP_VER) {
        seterr(ah, "bad EEPROM version");
        return -1;
    }
    (void)rev;

    ah->eep_valid = 1;
    return 0;
}

/* ath_hw_keyreset (ath9k ath/key.c) for every entry < keymax, which
 * ath9k_init_softc / ath9k_cmn_init_crypto do at init: KEY0..KEY4 = 0, TYPE =
 * AR_KEYTABLE_TYPE_CLR, MAC0/MAC1 = 0 (no AR_KEYTABLE_VALID bit). The chip
 * does not clear the cache itself, and a stale valid entry makes the MAC
 * decrypt received frames (garbage, since the key is not ours). Monis does
 * all crypto in software, so no entry may ever be valid. */
static void key_cache_reset(struct ar9285 *ah)
{
    for (int i = 0; i < AR_KEY_CACHE_SIZE; i++) {
        ww32(ah, AR_KEYTABLE_KEY0(i), 0);
        ww32(ah, AR_KEYTABLE_KEY1(i), 0);
        ww32(ah, AR_KEYTABLE_KEY2(i), 0);
        ww32(ah, AR_KEYTABLE_KEY3(i), 0);
        ww32(ah, AR_KEYTABLE_KEY4(i), 0);
        ww32(ah, AR_KEYTABLE_TYPE(i), AR_KEYTABLE_TYPE_CLR);
        ww32(ah, AR_KEYTABLE_MAC0(i), 0);
        ww32(ah, AR_KEYTABLE_MAC1(i), 0);
    }
}

/* The MAC must neither decrypt received frames nor encrypt sent ones:
 * AR_DIAG_DECRYPT_DIS / AR_DIAG_ENCRYPT_DIS (ath9k reg.h:1693-1694) on top of
 * the empty key cache, and the crypto bits of AR_STA_ID1 (CRPT_MIC_ENABLE,
 * MCAST_KSRCH; ath9k sets them only with hardware keys) clear. */
static void sw_crypto_setup(struct ar9285 *ah)
{
    clr_bit32(ah, AR_STA_ID1, AR_STA_ID1_CRPT_MIC_ENABLE | AR_STA_ID1_MCAST_KSRCH);
    set_bit32(ah, AR_DIAG_SW, AR_DIAG_ENCRYPT_DIS | AR_DIAG_DECRYPT_DIS);
}

/* ath9k_hw_configpcipowersave(ah, false) = ar9002_hw_configpcipowersave
 * (ar9002_hw.c:202-320), AR9285 path. Linux only runs it when ath_pci_aspm_init
 * (pci.c:819-875) finds L0s/L1 enabled in the PCIe Link Control register; the
 * caller (wifi.c) makes that decision and passes it to ar9285_attach.
 * AR9285 satisfies AR_SREV_9280_20_OR_LATER, so: write the SerDes array, then
 * settle 1 ms; set the PCIe workaround register to AR9285_WA_DEFAULT without
 * the D3 L1-disable bit, plus bits 6 and 7 (ASPM system hang WAR) and bit 23
 * on an AR9285E 2.0; finally allow the PCIe core to be forced into L1. */
#define AR_WA                    0x4004
#define AR_WA_BIT6               (1u << 6)
#define AR_WA_BIT7               (1u << 7)
#define AR_WA_BIT23              (1u << 23)
#define AR_WA_D3_L1_DISABLE      (1u << 14)
#define AR9285_WA_DEFAULT        0x004a050b
#define AR_PCIE_PM_CTRL          0x4014
#define AR_PCIE_PM_CTRL_ENA      0x00080000

static void configpcipowersave(struct ar9285 *ah)
{
    unsigned i;
    uint32_t val;

    for (i = 0; i < ar9280PciePhy_clkreq_always_on_L1_9280_ROWS; i++)
        ww32(ah, ar9280PciePhy_clkreq_always_on_L1_9280[i][0],
             ar9280PciePhy_clkreq_always_on_L1_9280[i][1]);
    udelay(1000);

    val = AR9285_WA_DEFAULT & ~AR_WA_D3_L1_DISABLE;
    val |= AR_WA_BIT6 | AR_WA_BIT7;
    if (ah->xe20)
        val |= AR_WA_BIT23;
    ww32(ah, AR_WA, val);

    set_bit32(ah, AR_PCIE_PM_CTRL, AR_PCIE_PM_CTRL_ENA);
}

int ar9285_attach(struct ar9285 *ah, volatile uint8_t *mmio, int aspm_enabled)
{
    uint32_t srev, macver;

    memset(ah, 0, sizeof(*ah));
    ah->regs = mmio;

    {
        uint32_t probe = rr32(ah, AR_SREV);
        kprintf("ar9285: attach: stage 0, register read AR_SREV=0x%08x\n", probe);
        if (probe == 0xffffffffu || probe == 0xdeadbeefu || probe == 0) {
            ksnprintf(ah->err, sizeof ah->err, "register read 0x%08x (chip off/RF-kill?)", probe);
            kprintf("ar9285: error: %s\n", ah->err);
            return -1;
        }
    }
    /* __ath9k_hw_init order: set_reset_reg(POWER_ON) (power-on pulse, then a
     * warm MAC reset), and only then setpower(AWAKE). */
    kprintf("ar9285: attach: stage 1, power-on reset (AR_RTC_STATUS=0x%08x)\n",
            rr32(ah, AR_RTC_STATUS));
    if (reset_power_on(ah) < 0)
        return -1;
    if (set_reset(ah, 0) < 0)
        return -1;

    kprintf("ar9285: attach: waking chip\n");
    if (force_wake(ah) < 0)
        return -1;
    key_cache_reset(ah);
    sw_crypto_setup(ah);

    /* ath9k_hw_read_revisions: an ID byte of 0xFF means the extended layout
     * (macVersion = (val & 0xFFFC0000) >> 12, macRev = bits 11:8). Every
     * AR9285 uses it: the real K52JC reads 0x000c12ff = AR9285 rev 2. */
    srev = rr32(ah, AR_SREV);
    if ((srev & 0xff) == 0xff) {
        macver = (srev & 0xfffc0000u) >> 12;
        kprintf("ar9285: attach: AR_SREV 0x%x, macVersion 0x%x rev %u\n", srev, macver,
                (srev >> 8) & 0xf);
    } else {
        macver = (srev & AR_SREV_VERSION) >> AR_SREV_VERSION_S;
    }
    if (macver != AR_SREV_VERSION_9285) {
        kprintf("ar9285: attach: unexpected AR_SREV 0x%x (macVersion 0x%x)\n",
                srev, macver);
        ksnprintf(ah->err, sizeof ah->err, "AR_SREV 0x%x is not an AR9285 (macVer 0x%x)", srev, macver);
        return -1;
    }
    ah->srev = srev;
    kprintf("ar9285: attach: AR_SREV=0x%x (AR9285 1.2+ confirmed)\n", srev);

    kprintf("ar9285: attach: reading EEPROM\n");
    if (eeprom_load(ah) < 0)
        return -1;

    ah->mac[0] = eepb(ah, EEP_OFF_MACADDR + 0);
    ah->mac[1] = eepb(ah, EEP_OFF_MACADDR + 1);
    ah->mac[2] = eepb(ah, EEP_OFF_MACADDR + 2);
    ah->mac[3] = eepb(ah, EEP_OFF_MACADDR + 3);
    ah->mac[4] = eepb(ah, EEP_OFF_MACADDR + 4);
    ah->mac[5] = eepb(ah, EEP_OFF_MACADDR + 5);

    ah->txgain_high = (eepb(ah, EEP_OFF_TXGAINTYPE) == AR5416_EEP_TXGAIN_HIGH_POWER);

    /* AR_SREV_9285E_20: AR_SREV_9285_12_OR_LATER (always true here) &&
     * (AR_AN_SYNTH9 & 0x7) == 1 (reg.h:942-944) */
    ah->xe20 = ((rr32(ah, AR_AN_SYNTH9) & 0x7) == 1);

    kprintf("ar9285: attach: mac %02x:%02x:%02x:%02x:%02x:%02x txgain=%s xe2.0=%d\n",
            ah->mac[0], ah->mac[1], ah->mac[2], ah->mac[3], ah->mac[4], ah->mac[5],
            ah->txgain_high ? "high" : "normal", ah->xe20);

    ah->aspm = aspm_enabled;
    if (aspm_enabled) {
        configpcipowersave(ah);
        kprintf("ar9285: attach: ASPM enabled on the link, PCIe power-save setup done\n");
    } else {
        kprintf("ar9285: attach: ASPM off on the link, PCIe power-save setup skipped\n");
    }

    kprintf("ar9285: attach: done\n");
    return 0;
}

/* =======================================================================
 * ar9285_reset() and its helpers.
 * ===================================================================== */

/* ath9k_hw_chip_reset, hw.c:1514-1548. We don't track ah->chip_fullsleep
 * (no sleep support), so the cold/warm decision collapses to: cold if the
 * TX queue or RX engine is still active (a prior session left it running),
 * else warm -- exactly the fallback the digest identifies for non-AR9280
 * chips. */
static int chip_reset(struct ar9285 *ah)
{
    int cold = (rr32(ah, AR_Q_TXE) != 0) || (rr32(ah, AR_CR) & AR_CR_RXE) != 0;

    if (set_reset(ah, cold) < 0)
        return -1;
    if (!reg_wait(ah, AR_RTC_STATUS, AR_RTC_STATUS_M, AR_RTC_STATUS_ON,
                  AH_WAIT_TIMEOUT_US)) {
        /* ath9k_hw_setpower(AWAKE) inside chip_reset */
        seterr(ah, "RTC did not wake up after chip reset");
        return -1;
    }
    init_pll(ah);
    return 0;
}

/* ar9002_hw_enable_async_fifo, ar9002_hw.c:371-380: guarded by
 * AR_SREV_9287_13_OR_LATER, which is false for AR9285 -- no-op, kept for
 * fidelity with the Linux call site in ath9k_hw_reset. */
static void enable_async_fifo(struct ar9285 *ah)
{
    (void)ah;
}

/* ath9k_hw_get_delta_slope_vals, hw.c:1298-1311 */
static void get_delta_slope_vals(uint32_t coef_scaled, uint32_t *man, uint32_t *exp)
{
    uint32_t coef_exp, coef_man;
    for (coef_exp = 31; coef_exp > 0; coef_exp--)
        if ((coef_scaled >> coef_exp) & 0x1)
            break;
    coef_exp = 14 - (coef_exp - COEF_SCALE_S);
    coef_man = coef_scaled + (1u << (COEF_SCALE_S - coef_exp - 1));
    *man = coef_man >> (COEF_SCALE_S - coef_exp);
    *exp = coef_exp - 16;
}

/* ar5008_hw_set_delta_slope, ar5008_phy.c:853-886. HT20/legacy 2.4GHz:
 * chan_centers.synth_center == freq (not HT40), clockMhzScaled fixed
 * (not half/quarter rate). */
static void set_delta_slope(struct ar9285 *ah, int freq_mhz)
{
    uint32_t clock_mhz_scaled = 0x64000000;
    uint32_t coef_scaled, man, exp;

    coef_scaled = clock_mhz_scaled / (uint32_t)freq_mhz;
    get_delta_slope_vals(coef_scaled, &man, &exp);
    rmw32(ah, AR_PHY_TIMING3, (man << AR_PHY_TIMING3_DSC_MAN_S) & AR_PHY_TIMING3_DSC_MAN,
          AR_PHY_TIMING3_DSC_MAN);
    rmw32(ah, AR_PHY_TIMING3, (exp << AR_PHY_TIMING3_DSC_EXP_S) & AR_PHY_TIMING3_DSC_EXP,
          AR_PHY_TIMING3_DSC_EXP);

    coef_scaled = (9 * coef_scaled) / 10;
    get_delta_slope_vals(coef_scaled, &man, &exp);
    rmw32(ah, AR_PHY_HALFGI, (man << AR_PHY_HALFGI_DSC_MAN_S) & AR_PHY_HALFGI_DSC_MAN,
          AR_PHY_HALFGI_DSC_MAN);
    rmw32(ah, AR_PHY_HALFGI, (exp << AR_PHY_HALFGI_DSC_EXP_S) & AR_PHY_HALFGI_DSC_EXP,
          AR_PHY_HALFGI_DSC_EXP);
}

/* ar9002_hw_spur_mitigate, ar9002_phy.c:66-... For AR9285, get_spur_channel
 * reads eep modalHeader.spurChans[i].spurChan (eeprom_4k.c:1034-1036),
 * sentinel AR_NO_SPUR. Almost every real AR9285 board leaves this
 * unprogrammed (sentinel in slot 0), in which case Linux itself only
 * clears AR_PHY_FORCE_CLKEN_CCK_MRC_MUX and returns -- the exact path this
 * function takes below. If a board DOES declare a spur channel near the
 * tuned frequency, upstream additionally programs a full pilot/channel/
 * Viterbi-bin bitmask (ar5008_hw_cmn_spur_mitigate, ar5008_phy.c:275-420+):
 * that ~150-line bitmask construction is NOT ported (see report) -- we log
 * a warning and still clear MRC_MUX so the radio stays usable, just without
 * spur suppression on that one channel. */
#define AR_PHY_FORCE_CLKEN_CCK        0xA22C
#define AR_PHY_FORCE_CLKEN_CCK_MRC_MUX 0x00000040

static void spur_mitigate(struct ar9285 *ah, int freq_mhz)
{
    int i, bb_spur = AR_NO_SPUR;

    for (i = 0; i < AR_EEPROM_MODAL_SPURS; i++) {
        int cur = (int16_t)eepw(ah, EEP_OFF_SPURCHANS + i * 4);
        if (cur == AR_NO_SPUR)
            break;
        cur = (cur / 10) + AR_BASE_FREQ_2GHZ;
        cur -= freq_mhz;
        if (cur > -AR_SPUR_FEEQ_BOUND_HT20 && cur < AR_SPUR_FEEQ_BOUND_HT20) {
            bb_spur = cur;
            break;
        }
    }

    clr_bit32(ah, AR_PHY_FORCE_CLKEN_CCK, AR_PHY_FORCE_CLKEN_CCK_MRC_MUX);
    if (bb_spur != AR_NO_SPUR)
        kprintf("ar9285: spur at %d kHz from channel not mitigated (unported bitmask path)\n",
                bb_spur * 100);
}

/* ath9k_hw_analog_shift_rmw, eeprom.c:28-34 (config.analog_shiftreg = 1,
 * hw.c:402): read-modify-write of one analog field, then 100 us settle. */
static void analog_shift_rmw(struct ar9285 *ah, uint32_t reg, uint32_t mask, unsigned shift,
                             uint32_t val)
{
    rmw32(ah, reg, (val << shift) & mask, mask);
    udelay(100);
}

#define AR9285_AN_RF2G4              0x782C
#define AR9285_AN_RF2G3_OB_0         0x00E00000
#define AR9285_AN_RF2G3_OB_0_S       21
#define AR9285_AN_RF2G3_OB_1         0x001C0000
#define AR9285_AN_RF2G3_OB_1_S       18
#define AR9285_AN_RF2G3_OB_2         0x00038000
#define AR9285_AN_RF2G3_OB_2_S       15
#define AR9285_AN_RF2G3_OB_3         0x00007000
#define AR9285_AN_RF2G3_OB_3_S       12
#define AR9285_AN_RF2G3_OB_4         0x00000E00
#define AR9285_AN_RF2G3_OB_4_S       9
#define AR9285_AN_RF2G3_DB1_0        0x000001C0
#define AR9285_AN_RF2G3_DB1_0_S      6
#define AR9285_AN_RF2G3_DB1_1        0x00000038
#define AR9285_AN_RF2G3_DB1_1_S      3
#define AR9285_AN_RF2G3_DB1_2        0x00000007
#define AR9285_AN_RF2G3_DB1_2_S      0
#define AR9285_AN_RF2G4_DB1_3        0xE0000000
#define AR9285_AN_RF2G4_DB1_3_S      29
#define AR9285_AN_RF2G4_DB1_4        0x1C000000
#define AR9285_AN_RF2G4_DB1_4_S      26
#define AR9285_AN_RF2G4_DB2_0        0x03800000
#define AR9285_AN_RF2G4_DB2_0_S      23
#define AR9285_AN_RF2G4_DB2_1        0x00700000
#define AR9285_AN_RF2G4_DB2_1_S      20
#define AR9285_AN_RF2G4_DB2_2        0x000E0000
#define AR9285_AN_RF2G4_DB2_2_S      17
#define AR9285_AN_RF2G4_DB2_3        0x0001C000
#define AR9285_AN_RF2G4_DB2_3_S      14
#define AR9285_AN_RF2G4_DB2_4        0x00003800
#define AR9285_AN_RF2G4_DB2_4_S      11

#define AR_PHY_SETTLING              0x9844
#define AR_PHY_SETTLING_SWITCH       0x00003F80
#define AR_PHY_SETTLING_SWITCH_S     7
#define AR_PHY_DESIRED_SZ            0x9850
#define AR_PHY_DESIRED_SZ_ADC        0x000000FF
#define AR_PHY_DESIRED_SZ_ADC_S      0
#define AR_PHY_RF_CTL2               0x9824
#define AR_PHY_TX_END_DATA_START     0x000000FF
#define AR_PHY_TX_END_DATA_START_S   0
#define AR_PHY_TX_END_PA_ON          0x0000FF00
#define AR_PHY_TX_END_PA_ON_S        8
#define AR_PHY_RF_CTL3               0x9828
#define AR_PHY_TX_END_TO_A2_RX_ON    0x00FF0000
#define AR_PHY_TX_END_TO_A2_RX_ON_S  16
#define AR_PHY_RF_CTL4               0x9834
#define AR_PHY_RF_CTL4_TX_END_XPAB_OFF 0xFF000000
#define AR_PHY_RF_CTL4_TX_END_XPAB_OFF_S 24
#define AR_PHY_RF_CTL4_TX_END_XPAA_OFF 0x00FF0000
#define AR_PHY_RF_CTL4_TX_END_XPAA_OFF_S 16
#define AR_PHY_RF_CTL4_FRAME_XPAB_ON 0x0000FF00
#define AR_PHY_RF_CTL4_FRAME_XPAB_ON_S 8
#define AR_PHY_RF_CTL4_FRAME_XPAA_ON 0x000000FF
#define AR_PHY_RF_CTL4_FRAME_XPAA_ON_S 0
#define AR9280_PHY_CCA_THRESH62      0x000FF000
#define AR9280_PHY_CCA_THRESH62_S    12
#define AR_PHY_EXT_CCA0              0x99b8
#define AR_PHY_EXT_CCA0_THRESH62     0x000000FF
#define AR_PHY_EXT_CCA0_THRESH62_S   0
#define AR_PHY_MULTICHAIN_GAIN_CTL   0x99ac
#define AR_PHY_9285_ANT_DIV_CTL_ALL  0x7f000000
#define AR_PHY_9285_ANT_DIV_CTL      0x01000000
#define AR_PHY_9285_ANT_DIV_CTL_S    24
#define AR_PHY_9285_ANT_DIV_ALT_LNACONF 0x06000000
#define AR_PHY_9285_ANT_DIV_ALT_LNACONF_S 25
#define AR_PHY_9285_ANT_DIV_MAIN_LNACONF 0x18000000
#define AR_PHY_9285_ANT_DIV_MAIN_LNACONF_S 27
#define AR_PHY_9285_ANT_DIV_ALT_GAINTB 0x20000000
#define AR_PHY_9285_ANT_DIV_ALT_GAINTB_S 29
#define AR_PHY_9285_ANT_DIV_MAIN_GAINTB 0x40000000
#define AR_PHY_9285_ANT_DIV_MAIN_GAINTB_S 30
#define AR_PHY_9285_FAST_DIV_BIAS    0x00007E00
#define AR_PHY_9285_FAST_DIV_BIAS_S  9
#define ATH_ANT_DIV_COMB_LNA2        1     /* enum ath9k_ant_div_comb_lna_conf (phy.h) */
#define ATH_ANT_DIV_COMB_LNA1        2
#define AR_PHY_CCK_DETECT            0xA208
#define AR_PHY_CCK_DETECT_BB_ENABLE_ANT_FAST_DIV 0x2000
#define AR_PHY_CCK_DETECT_BB_ENABLE_ANT_FAST_DIV_S 13
#define AR_PHY_TX_PWRCTRL8           0xa278
#define AR_PHY_TX_PWRCTRL9           0xa27C
#define AR_PHY_TX_PWRCTRL10          0xa394
#define AR_PHY_CH0_TX_PWRCTRL11      0xa398
#define AR_PHY_CH0_TX_PWRCTRL12      0xa3dc
#define AR_PHY_CH0_TX_PWRCTRL13      0xa3e0
#define EEP_4K_BB_DESIRED_SCALE_MASK 0x1f

/* more modal_eep_4k_header byte offsets (packed, see M() above) */
#define EEP_OFF_SWITCHSETTLING  M(9)
#define EEP_OFF_ADCDESIREDSIZE  M(12)
#define EEP_OFF_TXENDTOXPAOFF   M(15)
#define EEP_OFF_TXENDTORXON     M(16)
#define EEP_OFF_TXFRAMETOXPAON  M(17)
#define EEP_OFF_THRESH62        M(18)
#define EEP_OFF_OBDB01          M(25)    /* ob_0:4 (low), ob_1:4 */
#define EEP_OFF_DB1_01          M(26)    /* db1_0:4, db1_1:4 */
#define EEP_OFF_TXFRAMETODATASTART M(28)
#define EEP_OFF_TXFRAMETOPAON   M(29)
#define EEP_OFF_DB2_01          M(36)    /* db2_0:4, db2_1:4 */
#define EEP_OFF_OB23            M(38)    /* ob_2:4, ob_3:4 */
#define EEP_OFF_OB4_ANTDIV1     M(39)    /* ob_4:4, antdiv_ctl1:4 */
#define EEP_OFF_DB1_23          M(40)    /* db1_2:4, db1_3:4 */
#define EEP_OFF_DB14_ANTDIV2    M(41)    /* db1_4:4, antdiv_ctl2:4 */
#define EEP_OFF_DB2_23          M(42)    /* db2_2:4, db2_3:4 */
#define EEP_OFF_DB24            M(43)    /* db2_4:4, reserved:4 */
#define EEP_OFF_BBSCALE         M(46)    /* bb_scale_smrt_antenna */

/* ath9k_hw_4k_set_gain, eeprom_4k.c:699-754. Single chain, chain 0 mirrored
 * to the block-1 registers as Linux does. ath9k_hw_4k_get_eeprom_rev() is the
 * base-header minor version, eepw(EEP_OFF_VERSION) & 0x0FFF. */
static void set_gain(struct ar9285 *ah, uint8_t txrxatten_local)
{
    unsigned rev = eepw(ah, EEP_OFF_VERSION) & AR5416_EEP_VER_MINOR_MASK;

    rmw32(ah, AR_PHY_SWITCH_CHAIN_0, eepd(ah, EEP_OFF_ANTCTRLCHAIN0), 0);

    rmw32(ah, AR_PHY_TIMING_CTRL4(0),
          ((eepb(ah, EEP_OFF_IQCALICH0) << AR_PHY_TIMING_CTRL4_IQCORR_Q_I_COFF_S) &
           AR_PHY_TIMING_CTRL4_IQCORR_Q_I_COFF) |
          ((eepb(ah, EEP_OFF_IQCALQCH0) << AR_PHY_TIMING_CTRL4_IQCORR_Q_Q_COFF_S) &
           AR_PHY_TIMING_CTRL4_IQCORR_Q_Q_COFF),
          AR_PHY_TIMING_CTRL4_IQCORR_Q_Q_COFF | AR_PHY_TIMING_CTRL4_IQCORR_Q_I_COFF);

    if (rev >= AR5416_EEP_MINOR_VER_3) {
        uint8_t bswm = eepb(ah, EEP_OFF_BSWMARGIN0);
        uint8_t bswa = eepb(ah, EEP_OFF_BSWATTEN0);
        uint8_t x2m = eepb(ah, EEP_OFF_XATTEN2MARGIN0);
        uint8_t x2d = eepb(ah, EEP_OFF_XATTEN2DB0);
        uint32_t blk;

        txrxatten_local = eepb(ah, EEP_OFF_TXRXATTENCH0);

        for (blk = 0; blk <= 0x1000; blk += 0x1000) {
            rmw32(ah, AR_PHY_GAIN_2GHZ + blk, SMF(bswm, AR_PHY_GAIN_2GHZ_XATTEN1_MARGIN_S, AR_PHY_GAIN_2GHZ_XATTEN1_MARGIN), AR_PHY_GAIN_2GHZ_XATTEN1_MARGIN);
            rmw32(ah, AR_PHY_GAIN_2GHZ + blk, SMF(bswa, AR_PHY_GAIN_2GHZ_XATTEN1_DB_S, AR_PHY_GAIN_2GHZ_XATTEN1_DB), AR_PHY_GAIN_2GHZ_XATTEN1_DB);
            rmw32(ah, AR_PHY_GAIN_2GHZ + blk, SMF(x2m, AR_PHY_GAIN_2GHZ_XATTEN2_MARGIN_S, AR_PHY_GAIN_2GHZ_XATTEN2_MARGIN), AR_PHY_GAIN_2GHZ_XATTEN2_MARGIN);
            rmw32(ah, AR_PHY_GAIN_2GHZ + blk, SMF(x2d, AR_PHY_GAIN_2GHZ_XATTEN2_DB_S, AR_PHY_GAIN_2GHZ_XATTEN2_DB), AR_PHY_GAIN_2GHZ_XATTEN2_DB);
        }
    }

    {
        uint8_t rxtxm = eepb(ah, EEP_OFF_RXTXMARGINCH0);
        uint32_t blk;

        for (blk = 0; blk <= 0x1000; blk += 0x1000) {
            rmw32(ah, AR_PHY_RXGAIN + blk, SMF(txrxatten_local, AR9280_PHY_RXGAIN_TXRX_ATTEN_S, AR9280_PHY_RXGAIN_TXRX_ATTEN), AR9280_PHY_RXGAIN_TXRX_ATTEN);
            rmw32(ah, AR_PHY_RXGAIN + blk, SMF(rxtxm, AR9280_PHY_RXGAIN_TXRX_MARGIN_S, AR9280_PHY_RXGAIN_TXRX_MARGIN), AR9280_PHY_RXGAIN_TXRX_MARGIN);
        }
    }
}

/* ath9k_hw_4k_set_board_values, eeprom_4k.c:756-1032 (AR9285, not 9271, 2.4
 * GHz HT20/legacy). The ant_div_ctl bits are programmed as Linux does
 * (modal version >= 3), including the LNA-combining setup that
 * ath9k_hw_fill_cap_info (hw.c:2619-2625) enables when ant_div_ctl1 has
 * bits 0 and 3 set. */
static void set_board_values(struct ar9285 *ah)
{
    unsigned rev = eepw(ah, EEP_OFF_VERSION) & AR5416_EEP_VER_MINOR_MASK;
    uint8_t modal_ver = eepb(ah, EEP_OFF_MODALVERSION);
    uint8_t ob[5], db1[5], db2[5];
    uint8_t b25 = eepb(ah, EEP_OFF_OBDB01), b26 = eepb(ah, EEP_OFF_DB1_01), b36 = eepb(ah, EEP_OFF_DB2_01);
    uint8_t b38 = eepb(ah, EEP_OFF_OB23), b39 = eepb(ah, EEP_OFF_OB4_ANTDIV1);
    uint8_t b40 = eepb(ah, EEP_OFF_DB1_23), b41 = eepb(ah, EEP_OFF_DB14_ANTDIV2);
    uint8_t b42 = eepb(ah, EEP_OFF_DB2_23), b43 = eepb(ah, EEP_OFF_DB24);
    uint8_t bb_desired_scale;
    int i;

    ww32(ah, AR_PHY_SWITCH_COM, eepd(ah, EEP_OFF_ANTCTRLCOMMON));

    set_gain(ah, 23);

    /* Initialize Ant Diversity settings from EEPROM */
    if (modal_ver >= 3) {
        uint8_t c1 = b39 >> 4, c2 = b41 >> 4;
        uint32_t v;

        v = rr32(ah, AR_PHY_MULTICHAIN_GAIN_CTL);
        v &= ~AR_PHY_9285_ANT_DIV_CTL_ALL;
        v |= SMF(c1, AR_PHY_9285_ANT_DIV_CTL_S, AR_PHY_9285_ANT_DIV_CTL);
        v |= SMF(c2, AR_PHY_9285_ANT_DIV_ALT_LNACONF_S, AR_PHY_9285_ANT_DIV_ALT_LNACONF);
        v |= SMF(c2 >> 2, AR_PHY_9285_ANT_DIV_MAIN_LNACONF_S, AR_PHY_9285_ANT_DIV_MAIN_LNACONF);
        v |= SMF(c1 >> 1, AR_PHY_9285_ANT_DIV_ALT_GAINTB_S, AR_PHY_9285_ANT_DIV_ALT_GAINTB);
        v |= SMF(c1 >> 2, AR_PHY_9285_ANT_DIV_MAIN_GAINTB_S, AR_PHY_9285_ANT_DIV_MAIN_GAINTB);
        ww32(ah, AR_PHY_MULTICHAIN_GAIN_CTL, v);

        v = rr32(ah, AR_PHY_CCK_DETECT);
        v &= ~AR_PHY_CCK_DETECT_BB_ENABLE_ANT_FAST_DIV;
        v |= SMF(c1 >> 3, AR_PHY_CCK_DETECT_BB_ENABLE_ANT_FAST_DIV_S, AR_PHY_CCK_DETECT_BB_ENABLE_ANT_FAST_DIV);
        ww32(ah, AR_PHY_CCK_DETECT, v);

        if ((c1 & 0x1) && ((c1 >> 3) & 0x1)) {     /* ATH9K_HW_CAP_ANT_DIV_COMB */
            v = rr32(ah, AR_PHY_MULTICHAIN_GAIN_CTL);
            v &= ~(AR_PHY_9285_ANT_DIV_MAIN_LNACONF | AR_PHY_9285_ANT_DIV_ALT_LNACONF);
            v |= ATH_ANT_DIV_COMB_LNA1 << AR_PHY_9285_ANT_DIV_MAIN_LNACONF_S;
            v |= ATH_ANT_DIV_COMB_LNA2 << AR_PHY_9285_ANT_DIV_ALT_LNACONF_S;
            v &= ~AR_PHY_9285_FAST_DIV_BIAS;
            ww32(ah, AR_PHY_MULTICHAIN_GAIN_CTL, v);
        }
    }

    if (modal_ver >= 2) {
        ob[0] = b25 & 0xf;  ob[1] = b25 >> 4;  ob[2] = b38 & 0xf;  ob[3] = b38 >> 4;  ob[4] = b39 & 0xf;
        db1[0] = b26 & 0xf; db1[1] = b26 >> 4; db1[2] = b40 & 0xf; db1[3] = b40 >> 4; db1[4] = b41 & 0xf;
        db2[0] = b36 & 0xf; db2[1] = b36 >> 4; db2[2] = b42 & 0xf; db2[3] = b42 >> 4; db2[4] = b43 & 0xf;
    } else if (modal_ver == 1) {
        ob[0] = b25 & 0xf;
        ob[1] = ob[2] = ob[3] = ob[4] = b25 >> 4;
        db1[0] = b26 & 0xf;
        db1[1] = db1[2] = db1[3] = db1[4] = b26 >> 4;
        db2[0] = b36 & 0xf;
        db2[1] = db2[2] = db2[3] = db2[4] = b36 >> 4;
    } else {
        for (i = 0; i < 5; i++) {
            ob[i] = b25 & 0xf;
            db1[i] = b26 & 0xf;
            db2[i] = b26 & 0xf;                /* sic: Linux uses db1_0 here */
        }
    }

    analog_shift_rmw(ah, AR9285_AN_RF2G3, AR9285_AN_RF2G3_OB_0, AR9285_AN_RF2G3_OB_0_S, ob[0]);
    analog_shift_rmw(ah, AR9285_AN_RF2G3, AR9285_AN_RF2G3_OB_1, AR9285_AN_RF2G3_OB_1_S, ob[1]);
    analog_shift_rmw(ah, AR9285_AN_RF2G3, AR9285_AN_RF2G3_OB_2, AR9285_AN_RF2G3_OB_2_S, ob[2]);
    analog_shift_rmw(ah, AR9285_AN_RF2G3, AR9285_AN_RF2G3_OB_3, AR9285_AN_RF2G3_OB_3_S, ob[3]);
    analog_shift_rmw(ah, AR9285_AN_RF2G3, AR9285_AN_RF2G3_OB_4, AR9285_AN_RF2G3_OB_4_S, ob[4]);

    analog_shift_rmw(ah, AR9285_AN_RF2G3, AR9285_AN_RF2G3_DB1_0, AR9285_AN_RF2G3_DB1_0_S, db1[0]);
    analog_shift_rmw(ah, AR9285_AN_RF2G3, AR9285_AN_RF2G3_DB1_1, AR9285_AN_RF2G3_DB1_1_S, db1[1]);
    analog_shift_rmw(ah, AR9285_AN_RF2G3, AR9285_AN_RF2G3_DB1_2, AR9285_AN_RF2G3_DB1_2_S, db1[2]);
    analog_shift_rmw(ah, AR9285_AN_RF2G4, AR9285_AN_RF2G4_DB1_3, AR9285_AN_RF2G4_DB1_3_S, db1[3]);
    analog_shift_rmw(ah, AR9285_AN_RF2G4, AR9285_AN_RF2G4_DB1_4, AR9285_AN_RF2G4_DB1_4_S, db1[4]);

    analog_shift_rmw(ah, AR9285_AN_RF2G4, AR9285_AN_RF2G4_DB2_0, AR9285_AN_RF2G4_DB2_0_S, db2[0]);
    analog_shift_rmw(ah, AR9285_AN_RF2G4, AR9285_AN_RF2G4_DB2_1, AR9285_AN_RF2G4_DB2_1_S, db2[1]);
    analog_shift_rmw(ah, AR9285_AN_RF2G4, AR9285_AN_RF2G4_DB2_2, AR9285_AN_RF2G4_DB2_2_S, db2[2]);
    analog_shift_rmw(ah, AR9285_AN_RF2G4, AR9285_AN_RF2G4_DB2_3, AR9285_AN_RF2G4_DB2_3_S, db2[3]);
    analog_shift_rmw(ah, AR9285_AN_RF2G4, AR9285_AN_RF2G4_DB2_4, AR9285_AN_RF2G4_DB2_4_S, db2[4]);

    rmw32(ah, AR_PHY_SETTLING,
          SMF(eepb(ah, EEP_OFF_SWITCHSETTLING), AR_PHY_SETTLING_SWITCH_S, AR_PHY_SETTLING_SWITCH),
          AR_PHY_SETTLING_SWITCH);
    rmw32(ah, AR_PHY_DESIRED_SZ,
          SMF(eepb(ah, EEP_OFF_ADCDESIREDSIZE), AR_PHY_DESIRED_SZ_ADC_S, AR_PHY_DESIRED_SZ_ADC),
          AR_PHY_DESIRED_SZ_ADC);

    /* REG_RMW(AR_PHY_RF_CTL4, set, 0): bits are only ORed in, as in Linux */
    rmw32(ah, AR_PHY_RF_CTL4,
          SMF(eepb(ah, EEP_OFF_TXENDTOXPAOFF), AR_PHY_RF_CTL4_TX_END_XPAA_OFF_S, AR_PHY_RF_CTL4_TX_END_XPAA_OFF) |
          SMF(eepb(ah, EEP_OFF_TXENDTOXPAOFF), AR_PHY_RF_CTL4_TX_END_XPAB_OFF_S, AR_PHY_RF_CTL4_TX_END_XPAB_OFF) |
          SMF(eepb(ah, EEP_OFF_TXFRAMETOXPAON), AR_PHY_RF_CTL4_FRAME_XPAA_ON_S, AR_PHY_RF_CTL4_FRAME_XPAA_ON) |
          SMF(eepb(ah, EEP_OFF_TXFRAMETOXPAON), AR_PHY_RF_CTL4_FRAME_XPAB_ON_S, AR_PHY_RF_CTL4_FRAME_XPAB_ON),
          0);

    rmw32(ah, AR_PHY_RF_CTL3,
          SMF(eepb(ah, EEP_OFF_TXENDTORXON), AR_PHY_TX_END_TO_A2_RX_ON_S, AR_PHY_TX_END_TO_A2_RX_ON),
          AR_PHY_TX_END_TO_A2_RX_ON);
    rmw32(ah, AR_PHY_CCA,
          SMF(eepb(ah, EEP_OFF_THRESH62), AR9280_PHY_CCA_THRESH62_S, AR9280_PHY_CCA_THRESH62),
          AR9280_PHY_CCA_THRESH62);
    rmw32(ah, AR_PHY_EXT_CCA0,
          SMF(eepb(ah, EEP_OFF_THRESH62), AR_PHY_EXT_CCA0_THRESH62_S, AR_PHY_EXT_CCA0_THRESH62),
          AR_PHY_EXT_CCA0_THRESH62);

    if (rev >= AR5416_EEP_MINOR_VER_2) {
        rmw32(ah, AR_PHY_RF_CTL2,
              SMF(eepb(ah, EEP_OFF_TXFRAMETODATASTART), AR_PHY_TX_END_DATA_START_S, AR_PHY_TX_END_DATA_START),
              AR_PHY_TX_END_DATA_START);
        rmw32(ah, AR_PHY_RF_CTL2,
              SMF(eepb(ah, EEP_OFF_TXFRAMETOPAON), AR_PHY_TX_END_PA_ON_S, AR_PHY_TX_END_PA_ON),
              AR_PHY_TX_END_PA_ON);
    }
    /* rev >= 3 && IS_CHAN_HT40: swSettleHt40 -- HT40 is not supported here */

    bb_desired_scale = eepb(ah, EEP_OFF_BBSCALE) & EEP_4K_BB_DESIRED_SCALE_MASK;
    if (eepb(ah, EEP_OFF_TXGAINTYPE) == 0 && bb_desired_scale != 0) {
        uint32_t pwrctrl, mask, clr;

        mask = (1u << 0) | (1u << 5) | (1u << 10) | (1u << 15) | (1u << 20) | (1u << 25);
        pwrctrl = mask * bb_desired_scale;
        clr = mask * 0x1f;
        rmw32(ah, AR_PHY_TX_PWRCTRL8, pwrctrl, clr);
        rmw32(ah, AR_PHY_TX_PWRCTRL10, pwrctrl, clr);
        rmw32(ah, AR_PHY_CH0_TX_PWRCTRL12, pwrctrl, clr);

        mask = (1u << 0) | (1u << 5) | (1u << 15);
        pwrctrl = mask * bb_desired_scale;
        clr = mask * 0x1f;
        rmw32(ah, AR_PHY_TX_PWRCTRL9, pwrctrl, clr);

        mask = (1u << 0) | (1u << 5);
        pwrctrl = mask * bb_desired_scale;
        clr = mask * 0x1f;
        rmw32(ah, AR_PHY_CH0_TX_PWRCTRL11, pwrctrl, clr);
        rmw32(ah, AR_PHY_CH0_TX_PWRCTRL13, pwrctrl, clr);
    }
}

/* ---------------------------------------------------------------------
 * 4K power calibration table: ath9k_hw_set_4k_power_cal_table
 * (eeprom_4k.c:283-384) with ath9k_hw_get_gain_boundaries_pdadcs
 * (eeprom.c:452-668) and its helpers, resolved for AR9285 (eeprom_4k true,
 * AR_SREV_9280_20_OR_LATER true, single chain, 2.4 GHz, HT20/legacy, so the
 * channel centre used everywhere is the channel frequency itself).
 *
 * struct ar5416_eeprom_4k (packed) byte offsets from the struct start:
 *   base header 0..31, custData 32..51, modal 52..119 (68 bytes),
 *   calFreqPier2G[3] 120..122, calPierData2G[0][3] 123..182 where each pier
 *   is pwrPdg[2][5] (10 bytes) followed by vpdPdg[2][5] (10 bytes).
 * ------------------------------------------------------------------- */
#define EEP_OFF_XPDGAIN         M(20)
#define EEP_OFF_PDGAINOVERLAP   M(24)
#define EEP_OFF_CALFREQPIER2G   120
#define EEP_OFF_CALPIERDATA2G   123
#define AR5416_EEP4K_NUM_2G_CAL_PIERS 3
#define AR5416_EEP4K_NUM_PD_GAINS     2
#define AR5416_PD_GAINS_IN_MASK       4
#define AR5416_PD_GAIN_ICEPTS         5
#define AR5416_NUM_PDADC_VALUES       128
#define AR5416_BCHAN_UNUSED           0xFF
#define AR5416_MAX_PWR_RANGE_IN_HALF_DB 64
#define MAX_RATE_POWER                63

#define AR_PHY_TPCRG1_NUM_PD_GAIN   0x0000c000
#define AR_PHY_TPCRG1_NUM_PD_GAIN_S 14
#define AR_PHY_TPCRG1_PD_GAIN_1     0x00030000
#define AR_PHY_TPCRG1_PD_GAIN_1_S   16
#define AR_PHY_TPCRG1_PD_GAIN_2     0x000C0000
#define AR_PHY_TPCRG1_PD_GAIN_2_S   18
#define AR_PHY_TPCRG1_PD_GAIN_3     0x00300000
#define AR_PHY_TPCRG1_PD_GAIN_3_S   20
#define AR_PHY_TPCRG5               0xA26C
#define AR_PHY_TPCRG5_PD_GAIN_OVERLAP       0x0000000F
#define AR_PHY_TPCRG5_PD_GAIN_OVERLAP_S     0
#define AR_PHY_TPCRG5_PD_GAIN_BOUNDARY_1    0x000003F0
#define AR_PHY_TPCRG5_PD_GAIN_BOUNDARY_1_S  4
#define AR_PHY_TPCRG5_PD_GAIN_BOUNDARY_2    0x0000FC00
#define AR_PHY_TPCRG5_PD_GAIN_BOUNDARY_2_S  10
#define AR_PHY_TPCRG5_PD_GAIN_BOUNDARY_3    0x003F0000
#define AR_PHY_TPCRG5_PD_GAIN_BOUNDARY_3_S  16
#define AR_PHY_TPCRG5_PD_GAIN_BOUNDARY_4    0x0FC00000
#define AR_PHY_TPCRG5_PD_GAIN_BOUNDARY_4_S  22
#define AR_PHY_PDADC_TBL_BASE       (AR_PHY_BASE + (672 << 2))   /* 0xA280 */


/* ath9k_hw_interpolate, eeprom.c:48-62 */
static int16_t interpolate(uint16_t target, uint16_t src_left, uint16_t src_right,
                           int16_t target_left, int16_t target_right)
{
    if (src_right == src_left)
        return target_left;
    return (int16_t)(((target - src_left) * target_right +
                      (src_right - target) * target_left) / (src_right - src_left));
}

/* ath9k_hw_get_lower_upper_index, eeprom.c:64-93 */
static int get_lower_upper_index(uint8_t target, const uint8_t *list, uint16_t size,
                                 uint16_t *idx_l, uint16_t *idx_r)
{
    uint16_t i;

    if (target <= list[0]) {
        *idx_l = *idx_r = 0;
        return 1;
    }
    if (target >= list[size - 1]) {
        *idx_l = *idx_r = (uint16_t)(size - 1);
        return 1;
    }
    for (i = 0; i < size - 1; i++) {
        if (list[i] == target) {
            *idx_l = *idx_r = i;
            return 1;
        }
        if (target < list[i + 1]) {
            *idx_l = i;
            *idx_r = (uint16_t)(i + 1);
            return 0;
        }
    }
    return 0;
}

/* ath9k_hw_fill_vpd_table, eeprom.c:277-303 */
static void fill_vpd_table(uint8_t pwr_min, uint8_t pwr_max, const uint8_t *pwr_list,
                           const uint8_t *vpd_list, uint16_t num_icepts, uint8_t *ret)
{
    uint16_t i, k;
    uint8_t curr_pwr = pwr_min;
    uint16_t idx_l = 0, idx_r = 0;

    for (i = 0; i <= (pwr_max - pwr_min) / 2; i++) {
        get_lower_upper_index(curr_pwr, pwr_list, num_icepts, &idx_l, &idx_r);
        if (idx_r < 1)
            idx_r = 1;
        if (idx_l == num_icepts - 1)
            idx_l = (uint16_t)(num_icepts - 2);
        if (pwr_list[idx_l] == pwr_list[idx_r])
            k = vpd_list[idx_l];
        else
            k = (uint16_t)(((curr_pwr - pwr_list[idx_l]) * vpd_list[idx_r] +
                            (pwr_list[idx_r] - curr_pwr) * vpd_list[idx_l]) /
                           (pwr_list[idx_r] - pwr_list[idx_l]));
        ret[i] = (uint8_t)k;
        curr_pwr = (uint8_t)(curr_pwr + 2);
    }
}

/* One 4K cal pier, group g: pwrPdg[g][5] and vpdPdg[g][5]
 * (struct cal_data_per_freq_4k) */
static void pier_arrays(struct ar9285 *ah, unsigned pier, unsigned g, uint8_t pwr[5], uint8_t vpd[5])
{
    for (unsigned j = 0; j < AR5416_PD_GAIN_ICEPTS; j++) {
        pwr[j] = eepb(ah, EEP_OFF_CALPIERDATA2G + pier * 20 + g * 5 + j);
        vpd[j] = eepb(ah, EEP_OFF_CALPIERDATA2G + pier * 20 + 10 + g * 5 + j);
    }
}

/* ath9k_hw_get_gain_boundaries_pdadcs, eeprom.c:452-668 (eeprom_4k path).
 * Returns -1 (outputs unusable) if the EEPROM data is out of range. */
static int get_gain_boundaries_pdadcs(struct ar9285 *ah, int freq_mhz, uint16_t overlap,
                                      uint16_t *bounds, uint8_t *pdadc, unsigned num_xpd)
{
    static uint8_t vpd_l[AR5416_EEP4K_NUM_PD_GAINS][AR5416_MAX_PWR_RANGE_IN_HALF_DB];
    static uint8_t vpd_r[AR5416_EEP4K_NUM_PD_GAINS][AR5416_MAX_PWR_RANGE_IN_HALF_DB];
    static uint8_t vpd_i[AR5416_EEP4K_NUM_PD_GAINS][AR5416_MAX_PWR_RANGE_IN_HALF_DB];
    uint8_t pier_ch[AR5416_EEP4K_NUM_2G_CAL_PIERS];
    uint8_t min_pwr[AR5416_PD_GAINS_IN_MASK], max_pwr[AR5416_PD_GAINS_IN_MASK];
    uint8_t pl[5], vl[5], pr[5], vr[5];
    uint16_t idx_l = 0, idx_r = 0, num_piers;
    unsigned i, j, k;
    int match, ss;
    int16_t vpd_step, tmp;
    unsigned size_curr, max_index, tgt_index;
    uint8_t freq_bin = (uint8_t)(freq_mhz - 2300);   /* FREQ2FBIN(f, 2GHz) */

    for (i = 0; i < AR5416_EEP4K_NUM_2G_CAL_PIERS; i++)
        pier_ch[i] = eepb(ah, EEP_OFF_CALFREQPIER2G + i);
    for (num_piers = 0; num_piers < AR5416_EEP4K_NUM_2G_CAL_PIERS; num_piers++)
        if (pier_ch[num_piers] == AR5416_BCHAN_UNUSED)
            break;
    if (num_piers == 0)
        return -1;

    match = get_lower_upper_index(freq_bin, pier_ch, num_piers, &idx_l, &idx_r);

    for (i = 0; i < num_xpd; i++) {
        pier_arrays(ah, idx_l, i, pl, vl);
        if (match) {
            min_pwr[i] = pl[0];
            max_pwr[i] = pl[AR5416_PD_GAIN_ICEPTS - 1];
            if (max_pwr[i] < min_pwr[i] ||
                (max_pwr[i] - min_pwr[i]) / 2 >= AR5416_MAX_PWR_RANGE_IN_HALF_DB)
                return -1;
            fill_vpd_table(min_pwr[i], max_pwr[i], pl, vl, AR5416_PD_GAIN_ICEPTS, vpd_i[i]);
        } else {
            pier_arrays(ah, idx_r, i, pr, vr);
            min_pwr[i] = pl[0] > pr[0] ? pl[0] : pr[0];
            max_pwr[i] = pl[AR5416_PD_GAIN_ICEPTS - 1] < pr[AR5416_PD_GAIN_ICEPTS - 1] ?
                         pl[AR5416_PD_GAIN_ICEPTS - 1] : pr[AR5416_PD_GAIN_ICEPTS - 1];
            if (max_pwr[i] < min_pwr[i] ||
                (max_pwr[i] - min_pwr[i]) / 2 >= AR5416_MAX_PWR_RANGE_IN_HALF_DB)
                return -1;
            fill_vpd_table(min_pwr[i], max_pwr[i], pl, vl, AR5416_PD_GAIN_ICEPTS, vpd_l[i]);
            fill_vpd_table(min_pwr[i], max_pwr[i], pr, vr, AR5416_PD_GAIN_ICEPTS, vpd_r[i]);
            for (j = 0; j <= (unsigned)(max_pwr[i] - min_pwr[i]) / 2; j++)
                vpd_i[i][j] = (uint8_t)interpolate(freq_bin, pier_ch[idx_l], pier_ch[idx_r],
                                                   vpd_l[i][j], vpd_r[i][j]);
        }
    }

    k = 0;
    for (i = 0; i < num_xpd; i++) {
        if (i == num_xpd - 1)
            bounds[i] = (uint16_t)(max_pwr[i] / 2);
        else
            bounds[i] = (uint16_t)((max_pwr[i] + min_pwr[i + 1]) / 4);
        if (bounds[i] > MAX_RATE_POWER)
            bounds[i] = MAX_RATE_POWER;

        if (i == 0)
            ss = 0 - (min_pwr[i] / 2);       /* AR_SREV_9280_20_OR_LATER */
        else
            ss = (bounds[i - 1] - (min_pwr[i] / 2)) - (int)overlap + 1;   /* minDelta = 0 */

        vpd_step = (int16_t)(vpd_i[i][1] - vpd_i[i][0]);
        vpd_step = (int16_t)(vpd_step < 1 ? 1 : vpd_step);

        while (ss < 0 && k < AR5416_NUM_PDADC_VALUES - 1) {
            tmp = (int16_t)(vpd_i[i][0] + ss * vpd_step);
            pdadc[k++] = (uint8_t)(tmp < 0 ? 0 : tmp);
            ss++;
        }

        size_curr = (uint8_t)((max_pwr[i] - min_pwr[i]) / 2 + 1);
        tgt_index = (uint8_t)(bounds[i] + overlap - (min_pwr[i] / 2));
        max_index = tgt_index < size_curr ? tgt_index : size_curr;

        while (ss < (int)max_index && k < AR5416_NUM_PDADC_VALUES - 1)
            pdadc[k++] = vpd_i[i][ss++];

        if (size_curr < 2)
            return -1;
        vpd_step = (int16_t)(vpd_i[i][size_curr - 1] - vpd_i[i][size_curr - 2]);
        vpd_step = (int16_t)(vpd_step < 1 ? 1 : vpd_step);

        if (tgt_index >= max_index) {
            while (ss <= (int)tgt_index && k < AR5416_NUM_PDADC_VALUES - 1) {
                tmp = (int16_t)(vpd_i[i][size_curr - 1] + (ss - (int)max_index + 1) * vpd_step);
                pdadc[k++] = (uint8_t)(tmp > 255 ? 255 : tmp);
                ss++;
            }
        }
    }

    for (; i < AR5416_PD_GAINS_IN_MASK; i++)
        bounds[i] = 58;                      /* eeprom_4k: pdgain_boundary_default */

    if (k == 0)
        return -1;
    while (k < AR5416_NUM_PDADC_VALUES) {
        pdadc[k] = pdadc[k - 1];
        k++;
    }
    return 0;
}

/* ath9k_hw_set_4k_power_cal_table, eeprom_4k.c:283-384 (chain 0 only). */
static void set_4k_power_cal_table(struct ar9285 *ah, int freq_mhz)
{
    static uint8_t pdadc[AR5416_NUM_PDADC_VALUES];
    uint16_t bounds[AR5416_PD_GAINS_IN_MASK];
    uint16_t overlap, xpd_mask, xpd_vals[AR5416_EEP4K_NUM_PD_GAINS] = { 0, 0 };
    unsigned num_xpd = 0, i, j;

    if (!(eepb(ah, EEP_OFF_TXMASK) & 1))
        return;                              /* chain 0 not enabled for tx */

    xpd_mask = eepb(ah, EEP_OFF_XPDGAIN);
    if ((eepw(ah, EEP_OFF_VERSION) & AR5416_EEP_VER_MINOR_MASK) >= AR5416_EEP_MINOR_VER_2)
        overlap = eepb(ah, EEP_OFF_PDGAINOVERLAP);
    else
        overlap = (uint16_t)((rr32(ah, AR_PHY_TPCRG5) & AR_PHY_TPCRG5_PD_GAIN_OVERLAP) >>
                             AR_PHY_TPCRG5_PD_GAIN_OVERLAP_S);

    for (i = 1; i <= AR5416_PD_GAINS_IN_MASK; i++) {
        if ((xpd_mask >> (AR5416_PD_GAINS_IN_MASK - i)) & 1) {
            if (num_xpd >= AR5416_EEP4K_NUM_PD_GAINS)
                break;
            xpd_vals[num_xpd++] = (uint16_t)(AR5416_PD_GAINS_IN_MASK - i);
        }
    }
    if (num_xpd == 0) {
        kprintf("ar9285: EEPROM xpdGain mask 0x%x selects no PD gain, power table left at INI defaults\n",
                xpd_mask);
        return;
    }

    if (get_gain_boundaries_pdadcs(ah, freq_mhz, overlap, bounds, pdadc, num_xpd) < 0) {
        kprintf("ar9285: EEPROM power calibration data unusable, power table left at INI defaults\n");
        return;
    }

    rmw32(ah, AR_PHY_TPCRG1, SMF((num_xpd - 1) & 0x3, AR_PHY_TPCRG1_NUM_PD_GAIN_S, AR_PHY_TPCRG1_NUM_PD_GAIN),
          AR_PHY_TPCRG1_NUM_PD_GAIN);
    rmw32(ah, AR_PHY_TPCRG1, SMF(xpd_vals[0], AR_PHY_TPCRG1_PD_GAIN_1_S, AR_PHY_TPCRG1_PD_GAIN_1),
          AR_PHY_TPCRG1_PD_GAIN_1);
    rmw32(ah, AR_PHY_TPCRG1, SMF(xpd_vals[1], AR_PHY_TPCRG1_PD_GAIN_2_S, AR_PHY_TPCRG1_PD_GAIN_2),
          AR_PHY_TPCRG1_PD_GAIN_2);
    rmw32(ah, AR_PHY_TPCRG1, 0, AR_PHY_TPCRG1_PD_GAIN_3);

    ww32(ah, AR_PHY_TPCRG5,
         SMF(overlap, AR_PHY_TPCRG5_PD_GAIN_OVERLAP_S, AR_PHY_TPCRG5_PD_GAIN_OVERLAP) |
         SMF(bounds[0], AR_PHY_TPCRG5_PD_GAIN_BOUNDARY_1_S, AR_PHY_TPCRG5_PD_GAIN_BOUNDARY_1) |
         SMF(bounds[1], AR_PHY_TPCRG5_PD_GAIN_BOUNDARY_2_S, AR_PHY_TPCRG5_PD_GAIN_BOUNDARY_2) |
         SMF(bounds[2], AR_PHY_TPCRG5_PD_GAIN_BOUNDARY_3_S, AR_PHY_TPCRG5_PD_GAIN_BOUNDARY_3) |
         SMF(bounds[3], AR_PHY_TPCRG5_PD_GAIN_BOUNDARY_4_S, AR_PHY_TPCRG5_PD_GAIN_BOUNDARY_4));

    for (j = 0; j < 32; j++) {
        uint32_t v = (uint32_t)pdadc[4 * j] | ((uint32_t)pdadc[4 * j + 1] << 8) |
                     ((uint32_t)pdadc[4 * j + 2] << 16) | ((uint32_t)pdadc[4 * j + 3] << 24);
        ww32(ah, AR_PHY_PDADC_TBL_BASE + 4 * j, v);
    }
}

/* ath9k_hw_4k_set_txpower (eeprom_4k.c:577-697), reduced: the cal table is
 * ported in full (set_4k_power_cal_table above), but the per-rate target
 * power table (ath9k_hw_set_4k_power_per_rate_table: CTL/regulatory limits
 * and the EEPROM target-power tables) is NOT ported. One representative
 * target of 14 dBm (half-dB units) is written to every rate register. TPC
 * stays disabled and AR_PHY_POWER_TX_RATE_MAX gets MAX_RATE_POWER (63) as in
 * the Linux disable-TPC branch. */
static void set_fixed_txpower(struct ar9285 *ah, int freq_mhz)
{
    uint32_t p = 28;
    uint32_t v4 = ATH9K_POW_SM(p, 24) | ATH9K_POW_SM(p, 16) | ATH9K_POW_SM(p, 8) | ATH9K_POW_SM(p, 0);

    set_4k_power_cal_table(ah, freq_mhz);

    ww32(ah, AR_PHY_POWER_TX_RATE1, v4);
    ww32(ah, AR_PHY_POWER_TX_RATE2, v4);
    ww32(ah, AR_PHY_POWER_TX_RATE3, v4);
    ww32(ah, AR_PHY_POWER_TX_RATE4, v4);
    ww32(ah, AR_PHY_POWER_TX_RATE5, v4);
    ww32(ah, AR_PHY_POWER_TX_RATE6, v4);
    ww32(ah, AR_PHY_POWER_TX_RATE_MAX, MAX_RATE_POWER);
}

/* ar5008_hw_init_chain_masks, ar5008_phy.c:590-629. AR9285 is single
 * chain: rxchainmask == txchainmask == 1 always (case 0x1). */
static void init_chain_masks(struct ar9285 *ah)
{
    ww32(ah, AR_PHY_RX_CHAINMASK, 1);
    ww32(ah, AR_PHY_CAL_CHAINMASK, 1);
    ww32(ah, AR_SELFGEN_MASK, 1);
}

/* ar5008_restore_chainmask, ar5008_phy.c:838-845: only fires for
 * chainmask 0x3/0x5, never for AR9285's 0x1 -- no-op, kept for fidelity. */
static void restore_chainmask(struct ar9285 *ah)
{
    (void)ah;
}

/* ar5008_hw_set_channel_regs, ar5008_phy.c:688-719. HT20/legacy only (no
 * IS_CHAN_HT40 bits). */
static void set_channel_regs(struct ar9285 *ah)
{
    uint32_t enable_dac_fifo = rr32(ah, AR_PHY_TURBO) & AR_PHY_FC_ENABLE_DAC_FIFO;
    uint32_t phymode = AR_PHY_FC_HT_EN | AR_PHY_FC_SHORT_GI_40 |
                        AR_PHY_FC_SINGLE_HT_LTF1 | AR_PHY_FC_WALSH | enable_dac_fifo;
    ww32(ah, AR_PHY_TURBO, phymode);
    /* ath9k_hw_set11nmac2040 (hw.c:3058-3067): not HT40, so macmode = 0 */
    ww32(ah, AR_2040_MODE, 0);
    ww32(ah, AR_GTXTO, 25u << AR_GTXTO_TIMEOUT_LIMIT_S);
    ww32(ah, AR_CST, 0xFu << AR_CST_TIMEOUT_LIMIT_S);
}

/* ar5008_hw_override_ini, ar5008_phy.c:635-676. AR9285 satisfies
 * AR_SREV_9280_20_OR_LATER, so only the RX_DIS/RX_ABORT set and the
 * PCU_MISC_MODE2 multicast-search fixup apply; the pre-9280 BB
 * clock-gating / RIFS workaround branch is skipped (returns early in
 * Linux for this chip). */
#define AR_PCU_MISC_MODE2                0x8344
#define AR_ADHOC_MCAST_KEYID_ENABLE      0x00000040
#define AR_PCU_MISC_MODE2_HWWAR1         0x00100000
#define AR_PCU_MISC_MODE2_CFP_IGNORE     0x00000080

static void override_ini(struct ar9285 *ah)
{
    uint32_t val;

    set_bit32(ah, AR_DIAG_SW, AR_DIAG_RX_DIS | AR_DIAG_RX_ABORT);

    val = rr32(ah, AR_PCU_MISC_MODE2) & ~AR_ADHOC_MCAST_KEYID_ENABLE;
    val &= ~AR_PCU_MISC_MODE2_HWWAR1;
    val |= AR_PCU_MISC_MODE2_CFP_IGNORE;
    ww32(ah, AR_PCU_MISC_MODE2, val);
}

/* ar5008_hw_process_ini, ar5008_phy.c:704-826. 2.4GHz, non-HT40:
 * freqIndex=2, modesIndex=4 (digest section 2). No iniAddac/iniBB_RfGain/
 * iniModesFastClock for AR9285 (never populated, all no-ops in Linux). */
static void process_ini(struct ar9285 *ah, int freq_mhz)
{
    unsigned i;
    const uint32_t modes_col = 4;

    ww32(ah, AR_PHY(0), 0x00000007);

    ww32(ah, AR_PHY_ADC_SERIAL_CTL, AR_PHY_SEL_EXTERNAL_RADIO);
    ww32(ah, AR_PHY_ADC_SERIAL_CTL, AR_PHY_SEL_INTERNAL_ADDAC);

    for (i = 0; i < ar9285Modes_9285_1_2_ROWS; i++) {
        uint32_t reg = ar9285Modes_9285_1_2[i][0];
        uint32_t val = ar9285Modes_9285_1_2[i][modes_col];
        ww32(ah, reg, val);
        if (reg >= 0x7800 && reg < 0x78a0)
            udelay(100);
    }

    /* AR9285 tx-gain table: EEPROM txgain type x XE2.0 sub-variant
     * (ar9002_hw.c:154-191, digest section 2 "TX-gain selection"). */
    if (ah->txgain_high) {
        if (ah->xe20)
            for (i = 0; i < ar9285Modes_XE2_0_high_power_ROWS; i++)
                ww32(ah, ar9285Modes_XE2_0_high_power[i][0], ar9285Modes_XE2_0_high_power[i][modes_col]);
        else
            for (i = 0; i < ar9285Modes_high_power_tx_gain_9285_1_2_ROWS; i++)
                ww32(ah, ar9285Modes_high_power_tx_gain_9285_1_2[i][0], ar9285Modes_high_power_tx_gain_9285_1_2[i][modes_col]);
    } else {
        if (ah->xe20)
            for (i = 0; i < ar9285Modes_XE2_0_normal_power_ROWS; i++)
                ww32(ah, ar9285Modes_XE2_0_normal_power[i][0], ar9285Modes_XE2_0_normal_power[i][modes_col]);
        else
            for (i = 0; i < ar9285Modes_original_tx_gain_9285_1_2_ROWS; i++)
                ww32(ah, ar9285Modes_original_tx_gain_9285_1_2[i][0], ar9285Modes_original_tx_gain_9285_1_2[i][modes_col]);
    }

    for (i = 0; i < ar9285Common_9285_1_2_ROWS; i++) {
        uint32_t reg = ar9285Common_9285_1_2[i][0];
        uint32_t val = ar9285Common_9285_1_2[i][1];
        ww32(ah, reg, val);
        if (reg >= 0x7800 && reg < 0x78a0)
            udelay(100);
    }

    override_ini(ah);
    set_channel_regs(ah);
    init_chain_masks(ah);
    /* ath9k_olc_init: open-loop calibration temperature init, guarded by
     * OLC_FOR_AR9280_20_LATER + AR9287-specific sub-path; AR9285 has no
     * OLC support registered in this port (see set_fixed_txpower) -- no-op. */
    set_fixed_txpower(ah, freq_mhz);
}

/* ar5008_hw_set_rfmode, ar5008_phy.c:829-848. 2.4GHz, and AR9285 satisfies
 * AR_SREV_9280_20_OR_LATER so the RF2GHZ/RF5GHZ bit is NOT added. */
static void set_rfmode(struct ar9285 *ah)
{
    ww32(ah, AR_PHY_MODE, AR_PHY_MODE_DYNAMIC);
}

/* ath9k_hw_reset_opmode (hw.c:1708-1725) for NL80211_IFTYPE_STATION:
 * ath9k_hw_set_operating_mode's STA_ID1_KSRCH_MODE set / STA_AP+ADHOC
 * clear, ath_hw_setbssidmask (ath_hw.c:118-131), ath9k_hw_write_associd
 * (hw.c:3003-3005) with aid 0 (not yet associated). */
static void reset_opmode(struct ar9285 *ah, uint32_t save_def_antenna)
{
    uint32_t mac0 = (uint32_t)ah->mac[0] | ((uint32_t)ah->mac[1] << 8) |
                     ((uint32_t)ah->mac[2] << 16) | ((uint32_t)ah->mac[3] << 24);
    uint32_t mac1 = (uint32_t)ah->mac[4] | ((uint32_t)ah->mac[5] << 8);

    rmw32(ah, AR_STA_ID1,
          AR_STA_ID1_RTS_USE_DEF | AR_STA_ID1_BASE_RATE_11B,
          ~AR_STA_ID1_SADH_MASK);

    ww32(ah, AR_STA_ID0, mac0);
    rmw32(ah, AR_STA_ID1, mac1, AR_STA_ID1_SADH_MASK);

    ww32(ah, AR_BSSMSKL, 0xFFFFFFFFu);
    ww32(ah, AR_BSSMSKU, 0xFFFFu);

    ww32(ah, AR_DEF_ANTENNA, save_def_antenna);
    /* ath9k_hw_write_associd: BSSID not yet known at reset time; wifi.c
     * calls ar9285_set_bssid once association completes. */
    ww32(ah, AR_BSS_ID0, 0);
    ww32(ah, AR_BSS_ID1, 0);

    ww32(ah, AR_ISR, ~0u);

    rmw32(ah, AR_STA_ID1, AR_STA_ID1_KSRCH_MODE, AR_STA_ID1_STA_AP | AR_STA_ID1_ADHOC);
    key_cache_reset(ah);
    sw_crypto_setup(ah);
}

/* ar9002_hw_set_channel, ar9002_phy.c:66-158. 2.4GHz-only branch
 * (freq < 4800): fractional-N mode, CHANSEL_2G, channel-14 Japan
 * spreading workaround. */
static void rf_set_channel(struct ar9285 *ah, int freq_mhz)
{
    uint32_t reg32 = rr32(ah, AR_PHY_SYNTH_CONTROL) & 0xc0000000u;
    uint32_t channel_sel = CHANSEL_2G((uint32_t)freq_mhz);
    uint32_t txctl = rr32(ah, AR_PHY_CCK_TX_CTRL);

    if (freq_mhz == 2484)
        ww32(ah, AR_PHY_CCK_TX_CTRL, txctl | AR_PHY_CCK_TX_CTRL_JAPAN);
    else
        ww32(ah, AR_PHY_CCK_TX_CTRL, txctl & ~AR_PHY_CCK_TX_CTRL_JAPAN);

    reg32 |= (1u << 29) /* bMode */ | (1u << 28) /* fracMode */ | channel_sel;
    ww32(ah, AR_PHY_SYNTH_CONTROL, reg32);
}

/* ath9k_hw_set_clockrate, hw.c:40-68. 2.4GHz, non-HT40/half/quarter. */
static void set_clockrate(struct ar9285 *ah)
{
    (void)ah; /* clockrate is a host-side constant used below, not written to hw */
}

/* ath9k_hw_resettxqueue (mac.c:367-522) default ATH9K_TX_QUEUE_DATA case,
 * for queue 0 only (our single data queue). EDCA best-effort defaults
 * (INIT_AIFS/CWMIN/CWMAX, mac.h:62-69). */
static void init_queues(struct ar9285 *ah)
{
    int i;

    /* ath9k_hw_init_queues, hw.c:1730-1743: DCU i serves QCU i only */
    for (i = 0; i < AR_NUM_DCU; i++)
        ww32(ah, AR_DQCUMASK(i), 1u << i);

    ww32(ah, AR_DLCL_IFS(0),
         ((uint32_t)INIT_CWMIN << AR_D_LCL_IFS_CWMIN_S) |
         ((uint32_t)INIT_CWMAX << AR_D_LCL_IFS_CWMAX_S) |
         ((uint32_t)INIT_AIFS << AR_D_LCL_IFS_AIFS_S));
    ww32(ah, AR_DRETRY_LIMIT(0),
         ((uint32_t)INIT_SSH_RETRY << AR_D_RETRY_LIMIT_STA_SH_S) |
         ((uint32_t)INIT_SLG_RETRY << AR_D_RETRY_LIMIT_STA_LG_S) |
         ((uint32_t)INIT_SH_RETRY << AR_D_RETRY_LIMIT_FR_SH_S));
    ww32(ah, AR_QMISC(0), AR_Q_MISC_DCU_EARLY_TERM_REQ);
    ww32(ah, AR_DMISC(0), AR_D_MISC_CW_BKOFF_EN | AR_D_MISC_FRAG_WAIT_EN | 0x2);
    ww32(ah, AR_DCHNTIME(0), 0);
}

/* ath9k_hw_init_qos, not in the fetched source subset; the digest confirms
 * only queue-0 DCU/QCU setup (init_queues above) is required for a single
 * polling data queue with no WMM/beacon queues. Nothing further to do. */
static void init_qos(struct ar9285 *ah)
{
    (void)ah;
}

/* ath9k_hw_init_global_settings, hw.c:1048-1136. 2.4GHz, non-half/quarter
 * rate, ah->slottime default (9us), ah->coverage_class == 0: this collapses
 * to the well-known fixed constants (verified against the digest's acked
 * timeout note): sifs=10us, slot=9us, ack=cts=... +offset workaround ==
 * 64us/48us. */
static void init_global_settings(struct ar9285 *ah)
{
    const uint32_t clockrate = ATH9K_CLOCK_RATE_2GHZ_OFDM; /* 44 */
    uint32_t sifs = mac_to_clks(clockrate, 10 - 2);
    uint32_t slot = mac_to_clks(clockrate, 9);
    uint32_t ack = mac_to_clks(clockrate, 64);
    uint32_t cts = mac_to_clks(clockrate, 48);

    ww32(ah, AR_D_GBL_IFS_SIFS, MIN(sifs, 0xFFFFu));
    ww32(ah, AR_D_GBL_IFS_SLOT, MIN(slot, 0xFFFFu));
    rmw32(ah, AR_TIME_OUT, (ack << AR_TIME_OUT_ACK_S), 0x3FFFu << AR_TIME_OUT_ACK_S);
    rmw32(ah, AR_TIME_OUT, (cts << AR_TIME_OUT_CTS_S), 0x3FFFu << AR_TIME_OUT_CTS_S);
}

/* ath9k_hw_set_dma, hw.c:1193-1265 (static inline in Linux). AR9285 is not
 * AR_SREV_9300_20_OR_LATER, so: AHB prefetch-read enable (reg.h AR_AHB_MODE
 * 0x4024, PREFETCH_RD_EN 0x4), 128B TX/RX DMA chunks (value 5), restore the
 * TX trigger level (ah->tx_trig_level = AR_FTRIG_256B >> AR_FTRIG_S for
 * AR9285, hw.c:482), RX FIFO threshold 0x200 at 0x8114, and the AR9285
 * reduced usable PCU TX buffer size at AR_PCU_TXBUF_CTRL 0x8340. */
#define AR_AHB_MODE               0x4024
#define AR_AHB_PREFETCH_RD_EN     0x00000004
#define AR_PCU_TXBUF_CTRL         0x8340
#define AR_9285_PCU_TXBUF_CTRL_USABLE_SIZE 0x380

static void set_dma(struct ar9285 *ah)
{
    set_bit32(ah, AR_AHB_MODE, AR_AHB_PREFETCH_RD_EN);
    rmw32(ah, AR_TXCFG, AR_TXCFG_DMASZ_128B, AR_TXCFG_DMASZ_MASK);
    rmw32(ah, AR_TXCFG, (AR_FTRIG_256B >> AR_FTRIG_S) << AR_FTRIG_S, AR_FTRIG);
    rmw32(ah, AR_RXCFG, AR_RXCFG_DMASZ_128B, AR_RXCFG_DMASZ_MASK);
    ww32(ah, AR_RXFIFO_CFG, 0x200);
    /* AR_SREV_9285(ah): halve the usable PCU TX buffer to avoid
     * data/delimiter underruns (hw.c:1245-1250). */
    ww32(ah, AR_PCU_TXBUF_CTRL, AR_9285_PCU_TXBUF_CTRL_USABLE_SIZE);
}

/* ar5008_hw_init_bb, ar5008_phy.c:578-588, and ath9k_hw_synth_delay,
 * hw.c:98-108: activate the baseband, then wait out the synth settle time
 * (read from AR_PHY_RX_DELAY, /10, + BASE_ACTIVATE_DELAY; not half/quarter
 * rate so no further scaling). */
#define AR_PHY_RX_DELAY          0x9914
#define AR_PHY_RX_DELAY_DELAY    0x00003FFF
#define BASE_ACTIVATE_DELAY_US   100

static void init_bb(struct ar9285 *ah)
{
    uint32_t synth_delay = rr32(ah, AR_PHY_RX_DELAY) & AR_PHY_RX_DELAY_DELAY;

    ww32(ah, AR_PHY_ACTIVE, AR_PHY_ACTIVE_EN);
    udelay(synth_delay / 10 + BASE_ACTIVATE_DELAY_US);
}

/* ar9285_hw_cl_cal, ar9002_calib.c:747-787. Carrier-leakage/offset
 * calibration -- required, must poll to completion or fail the reset. */
static int cl_cal(struct ar9285 *ah)
{
    set_bit32(ah, AR_PHY_CL_CAL_CTL, AR_PHY_CL_CAL_ENABLE);

    /* IS_CHAN_HT20(chan): always true for our legacy/HT20-only channels */
    set_bit32(ah, AR_PHY_CL_CAL_CTL, AR_PHY_PARALLEL_CAL_ENABLE);
    set_bit32(ah, AR_PHY_TURBO, AR_PHY_FC_DYN2040_EN);
    clr_bit32(ah, AR_PHY_AGC_CONTROL, AR_PHY_AGC_CONTROL_FLTR_CAL);
    clr_bit32(ah, AR_PHY_TPCRG1, AR_PHY_TPCRG1_PD_CAL_ENABLE);
    set_bit32(ah, AR_PHY_AGC_CONTROL, AR_PHY_AGC_CONTROL_CAL);
    if (!reg_wait(ah, AR_PHY_AGC_CONTROL, AR_PHY_AGC_CONTROL_CAL, 0, AH_WAIT_TIMEOUT_US)) {
        seterr(ah, "offset calibration (HT20 pass) timed out");
        return -1;
    }
    clr_bit32(ah, AR_PHY_TURBO, AR_PHY_FC_DYN2040_EN);
    clr_bit32(ah, AR_PHY_CL_CAL_CTL, AR_PHY_PARALLEL_CAL_ENABLE);
    clr_bit32(ah, AR_PHY_CL_CAL_CTL, AR_PHY_CL_CAL_ENABLE);

    clr_bit32(ah, AR_PHY_ADC_CTL, AR_PHY_ADC_CTL_OFF_PWDADC);
    set_bit32(ah, AR_PHY_AGC_CONTROL, AR_PHY_AGC_CONTROL_FLTR_CAL);
    set_bit32(ah, AR_PHY_TPCRG1, AR_PHY_TPCRG1_PD_CAL_ENABLE);
    set_bit32(ah, AR_PHY_AGC_CONTROL, AR_PHY_AGC_CONTROL_CAL);
    if (!reg_wait(ah, AR_PHY_AGC_CONTROL, AR_PHY_AGC_CONTROL_CAL, 0, AH_WAIT_TIMEOUT_US)) {
        seterr(ah, "offset calibration timed out");
        return -1;
    }

    set_bit32(ah, AR_PHY_ADC_CTL, AR_PHY_ADC_CTL_OFF_PWDADC);
    clr_bit32(ah, AR_PHY_CL_CAL_CTL, AR_PHY_CL_CAL_ENABLE);
    clr_bit32(ah, AR_PHY_AGC_CONTROL, AR_PHY_AGC_CONTROL_FLTR_CAL);
    return 0;
}

/* ar9285_hw_clc, ar9002_calib.c:789-829: wraps cl_cal(). The redo-if-
 * mostly-zero-gain-table-entries refinement (AR9285_CLCAL_REDO_THRESH) is
 * NOT ported -- see report; the required calibration itself (cl_cal) is
 * faithful and is what actually gates reset success/failure in Linux. */
static int clc(struct ar9285 *ah)
{
    return cl_cal(ah);
}

/* ar9285_hw_pa_cal, ar9002_calib.c:541-643. Iterative PA DC-offset
 * bit-search over the AR9285 analog registers. Skipped entirely (as in
 * Linux) when the board uses the high-power tx-gain table. */
static void pa_cal(struct ar9285 *ah)
{
    uint32_t save[7];
    static const uint32_t save_regs[7] = {
        0x786c, 0x7854, 0x7820, 0x7824, 0x7868, 0x783c, 0x7838
    };
    uint32_t regval, ccomp_org, reg_field;
    int i, offset, offs_6_1, offs_0;

    if (ah->txgain_high)
        return;

    for (i = 0; i < 7; i++)
        save[i] = rr32(ah, save_regs[i]);

    regval = rr32(ah, 0x7834) & ~0x1u;
    ww32(ah, 0x7834, regval);
    regval = rr32(ah, 0x9808) | (0x1u << 27);
    ww32(ah, 0x9808, regval);

    rmw32(ah, AR9285_AN_TOP3, 1u << AR9285_AN_TOP3_PWDDAC_S, 1u << AR9285_AN_TOP3_PWDDAC_S);
    rmw32(ah, AR9285_AN_RXTXBB1, 1u << AR9285_AN_RXTXBB1_PDRXTXBB1_S, 1u << AR9285_AN_RXTXBB1_PDRXTXBB1_S);
    rmw32(ah, AR9285_AN_RXTXBB1, 1u << AR9285_AN_RXTXBB1_PDV2I_S, 1u << AR9285_AN_RXTXBB1_PDV2I_S);
    rmw32(ah, AR9285_AN_RXTXBB1, 1u << AR9285_AN_RXTXBB1_PDDACIF_S, 1u << AR9285_AN_RXTXBB1_PDDACIF_S);
    rmw32(ah, AR9285_AN_RF2G2, 0, 1u << AR9285_AN_RF2G2_OFFCAL_S);
    rmw32(ah, AR9285_AN_RF2G7, 0, 1u << AR9285_AN_RF2G7_PWDDB_S);
    rmw32(ah, AR9285_AN_RF2G1, 0, 1u << AR9285_AN_RF2G1_ENPACAL_S);
    rmw32(ah, AR9285_AN_RF2G1, 0, 1u << AR9285_AN_RF2G1_PDPADRV1_S);
    rmw32(ah, AR9285_AN_RF2G1, 0, 1u << AR9285_AN_RF2G1_PDPADRV2_S);
    rmw32(ah, AR9285_AN_RF2G1, 0, 1u << AR9285_AN_RF2G1_PDPAOUT_S);
    rmw32(ah, AR9285_AN_RF2G8, (7u << AR9285_AN_RF2G8_PADRVGN2TAB0_S) & AR9285_AN_RF2G8_PADRVGN2TAB0, AR9285_AN_RF2G8_PADRVGN2TAB0);
    rmw32(ah, AR9285_AN_RF2G7, 0, AR9285_AN_RF2G7_PADRVGN2TAB0);
    ccomp_org = (rr32(ah, AR9285_AN_RF2G6) & AR9285_AN_RF2G6_CCOMP) >> AR9285_AN_RF2G6_CCOMP_S;
    rmw32(ah, AR9285_AN_RF2G6, 0xfu << AR9285_AN_RF2G6_CCOMP_S, AR9285_AN_RF2G6_CCOMP);

    ww32(ah, AR9285_AN_TOP2, 0xca0358a0u);
    udelay(30);
    rmw32(ah, AR9285_AN_RF2G6, 0, AR9285_AN_RF2G6_OFFS);
    rmw32(ah, AR9285_AN_RF2G3, 0, AR9285_AN_RF2G3_PDVCCOMP);

    for (i = 6; i > 0; i--) {
        regval = rr32(ah, 0x7834);
        regval |= (1u << (19 + i));
        ww32(ah, 0x7834, regval);
        udelay(1);
        regval = rr32(ah, 0x7834);
        regval &= ~(1u << (19 + i));
        reg_field = (rr32(ah, 0x7840) & AR9285_AN_RXTXBB1_SPARE9) >> AR9285_AN_RXTXBB1_SPARE9_S;
        regval |= (reg_field << (19 + i));
        ww32(ah, 0x7834, regval);
    }

    rmw32(ah, AR9285_AN_RF2G3, AR9285_AN_RF2G3_PDVCCOMP, 0);
    udelay(1);
    reg_field = (rr32(ah, AR9285_AN_RF2G9) & AR9285_AN_RXTXBB1_SPARE9) >> AR9285_AN_RXTXBB1_SPARE9_S;
    rmw32(ah, AR9285_AN_RF2G3, (reg_field << AR9285_AN_RF2G3_PDVCCOMP_S) & AR9285_AN_RF2G3_PDVCCOMP, AR9285_AN_RF2G3_PDVCCOMP);

    offs_6_1 = (int)((rr32(ah, AR9285_AN_RF2G6) & AR9285_AN_RF2G6_OFFS) >> AR9285_AN_RF2G6_OFFS_S);
    offs_0 = (int)((rr32(ah, AR9285_AN_RF2G3) & AR9285_AN_RF2G3_PDVCCOMP) >> AR9285_AN_RF2G3_PDVCCOMP_S);

    offset = (offs_6_1 << 1) | offs_0;
    offs_6_1 = offset >> 1;
    offs_0 = offset & 1;

    rmw32(ah, AR9285_AN_RF2G6, ((uint32_t)offs_6_1 << AR9285_AN_RF2G6_OFFS_S) & AR9285_AN_RF2G6_OFFS, AR9285_AN_RF2G6_OFFS);
    rmw32(ah, AR9285_AN_RF2G3, ((uint32_t)offs_0 << AR9285_AN_RF2G3_PDVCCOMP_S) & AR9285_AN_RF2G3_PDVCCOMP, AR9285_AN_RF2G3_PDVCCOMP);

    regval = rr32(ah, 0x7834) | 0x1u;
    ww32(ah, 0x7834, regval);
    regval = rr32(ah, 0x9808) & ~(0x1u << 27);
    ww32(ah, 0x9808, regval);

    for (i = 0; i < 7; i++)
        ww32(ah, save_regs[i], save[i]);

    rmw32(ah, AR9285_AN_RF2G6, (ccomp_org << AR9285_AN_RF2G6_CCOMP_S) & AR9285_AN_RF2G6_CCOMP, AR9285_AN_RF2G6_CCOMP);
}

/* ath9k_hw_loadnf, calib.c:240-361, chain 0 only, no calibration history
 * (ah->caldata == NULL, so the nominal noise floor of the AR9285 2.4 GHz
 * limits, -118, is loaded). The nf goes into the writable low 9 bits of
 * AR_PHY_CCA (nf_regs[0]); the read-only MINCCA_PWR status field is not
 * touched. Returns 0, or -1 if the baseband did not finish loading (then
 * the -50 restore is skipped, as Linux does, to avoid rx deafness). */
static int loadnf(struct ar9285 *ah)
{
    int16_t nf = AR_PHY_CCA_NOM_VAL_9285_2GHZ;
    uint32_t bb_agc_ctl = rr32(ah, AR_PHY_AGC_CONTROL);
    unsigned j;

    rmw32(ah, AR_PHY_CCA, ((uint32_t)nf << 1) & 0x1ff, 0x1ff);

    /* stop NF cal if ongoing so the load completes immediately */
    if (bb_agc_ctl & AR_PHY_AGC_CONTROL_NF)
        clr_bit32(ah, AR_PHY_AGC_CONTROL, AR_PHY_AGC_CONTROL_NF);

    /* load the filtered NF into the baseband's internal minCCApwr */
    clr_bit32(ah, AR_PHY_AGC_CONTROL, AR_PHY_AGC_CONTROL_ENABLE_NF);
    clr_bit32(ah, AR_PHY_AGC_CONTROL, AR_PHY_AGC_CONTROL_NO_UPDATE_NF);
    set_bit32(ah, AR_PHY_AGC_CONTROL, AR_PHY_AGC_CONTROL_NF);

    /* wait for the load (22200 x 10 us, calib.c:304-309) */
    for (j = 0; j < 22200; j++) {
        if ((rr32(ah, AR_PHY_AGC_CONTROL) & AR_PHY_AGC_CONTROL_NF) == 0)
            break;
        udelay(10);
    }

    /* restart the NF cal that was running before */
    if (bb_agc_ctl & AR_PHY_AGC_CONTROL_NF) {
        if (bb_agc_ctl & AR_PHY_AGC_CONTROL_ENABLE_NF)
            set_bit32(ah, AR_PHY_AGC_CONTROL, AR_PHY_AGC_CONTROL_ENABLE_NF);
        if (bb_agc_ctl & AR_PHY_AGC_CONTROL_NO_UPDATE_NF)
            set_bit32(ah, AR_PHY_AGC_CONTROL, AR_PHY_AGC_CONTROL_NO_UPDATE_NF);
        set_bit32(ah, AR_PHY_AGC_CONTROL, AR_PHY_AGC_CONTROL_NF);
    }

    if (j == 22200) {
        kprintf("ar9285: timeout loading the noise floor (AR_PHY_AGC_CONTROL=0x%08x)\n",
                rr32(ah, AR_PHY_AGC_CONTROL));
        return -1;
    }

    /* restore the max CCA power so the next NF cal is not capped by the
     * value just loaded */
    rmw32(ah, AR_PHY_CCA, ((uint32_t)(-50) << 1) & 0x1ff, 0x1ff);
    ah->noise_floor = nf;
    return 0;
}

/* ath9k_hw_start_nfcal(ah, update = true), calib.c:222-238 */
static void start_nfcal(struct ar9285 *ah)
{
    set_bit32(ah, AR_PHY_AGC_CONTROL, AR_PHY_AGC_CONTROL_ENABLE_NF);
    clr_bit32(ah, AR_PHY_AGC_CONTROL, AR_PHY_AGC_CONTROL_NO_UPDATE_NF);
    set_bit32(ah, AR_PHY_AGC_CONTROL, AR_PHY_AGC_CONTROL_NF);
}

/* ar9002_hw_do_getnf, ar9002_phy.c:331-337 (chain 0): the hardware's
 * measured noise floor, a 9-bit signed value in AR_PHY_CCA[28:20]. Only
 * meaningful once the NF calibration has finished (AGC_CONTROL NF clear). */
int ar9285_read_nf(struct ar9285 *ah)
{
    int nf = (int)((rr32(ah, AR_PHY_CCA) & AR9280_PHY_MINCCA_PWR) >> AR9280_PHY_MINCCA_PWR_S);

    if (rr32(ah, AR_PHY_AGC_CONTROL) & AR_PHY_AGC_CONTROL_NF)
        return ah->noise_floor;              /* still calibrating */
    if (nf & 0x100)
        nf -= 0x200;                         /* sign_extend32(nf, 8) */
    if (nf == 0)
        return ah->noise_floor;
    ah->noise_floor = nf;
    return nf;
}

/* ar9002_hw_init_cal, ar9002_calib.c:845-935, AR9285 branch
 * (AR_SREV_9285 && AR_SREV_9285_12_OR_LATER): clc(), pa_cal(), loadnf +
 * start_nfcal. The periodic IQ-mismatch/ADC-gain/ADC-DC calibration list
 * (cal_list/INIT_CAL/INSERT_CAL machinery) is NOT ported: it only affects
 * ongoing runtime recalibration, which needs a periodic timer callback
 * this driver doesn't have yet (see report). */
static int init_cal(struct ar9285 *ah)
{
    ah->last_cal = 0;
    if (clc(ah) < 0) {
        ah->last_cal = -1;                   /* carrier leakage / offset calibration timed out */
        return -1;
    }
    pa_cal(ah);
    if (loadnf(ah) < 0)
        ah->last_cal = -2;                   /* NF load timed out; continue as Linux does */
    start_nfcal(ah);
    return 0;
}

/* ath9k_hw_reset, hw.c:1859-2078, resolved for AR9285 station mode, fresh
 * start (no caldata / FastCC path -- that only applies to a same-band
 * retune with ini_reloaded==false, which this port doesn't track), HT20
 * 2.4GHz. Steps not listed in the function comment below are out of scope
 * per the work package (TSF, LEDs beyond the final AR_CFG_LED write, GPIO/
 * rfkill, ANI beyond the INI defaults, and all interrupt-mask setup since
 * this driver polls descriptor memory instead of using interrupts). */
int ar9285_reset(struct ar9285 *ah, int freq_mhz)
{
    uint32_t save_led, save_def_antenna;

    kprintf("ar9285: reset: freq=%d\n", freq_mhz);

    /* ath9k_hw_setpower(AWAKE) */
    if (force_wake(ah) < 0)
        return -1;

    save_led = rr32(ah, AR_CFG_LED);
    /* hw.c:1905-1907: keep the default antenna, 1 if it reads 0 */
    save_def_antenna = rr32(ah, AR_DEF_ANTENNA);
    if (save_def_antenna == 0)
        save_def_antenna = 1;

    /* ath9k_hw_mark_phy_inactive */
    ww32(ah, AR_PHY_ACTIVE, AR_PHY_ACTIVE_DIS);

    /* ath9k_hw_chip_reset: cold/warm reset register sequence + init_pll */
    if (chip_reset(ah) < 0)
        return -1;

    /* AR_SREV_9280_20_OR_LATER(ah): true for AR9285 */
    set_bit32(ah, AR_GPIO_INPUT_EN_VAL, AR_GPIO_JTAG_DISABLE);

    /* ar9002_hw_enable_async_fifo: no-op for AR9285 (kept for fidelity) */
    enable_async_fifo(ah);

    kprintf("ar9285: reset: loading INI tables\n");
    process_ini(ah, freq_mhz);

    set_rfmode(ah);

    set_delta_slope(ah, freq_mhz);
    spur_mitigate(ah, freq_mhz);
    set_board_values(ah);

    reset_opmode(ah, save_def_antenna);

    kprintf("ar9285: reset: tuning to %d MHz\n", freq_mhz);
    rf_set_channel(ah, freq_mhz);

    set_clockrate(ah);

    init_queues(ah);
    init_qos(ah);

    init_global_settings(ah);

    set_bit32(ah, AR_STA_ID1, AR_STA_ID1_PRESERVE_SEQNUM);

    set_dma(ah);
    ww32(ah, AR_OBS, 8);

    init_bb(ah);

    kprintf("ar9285: reset: calibrating\n");
    if (init_cal(ah) < 0) {
        seterr(ah, "initial calibration failed");
        return -1;
    }

    restore_chainmask(ah); /* no-op for AR9285's single chain */
    ww32(ah, AR_CFG_LED, save_led | AR_CFG_SCLK_32KHZ);

    ah->cur_freq = freq_mhz;
    kprintf("ar9285: reset: done, noise floor %d dBm\n", ah->noise_floor);
    return 0;
}

/* =======================================================================
 * BSSID / RX filter / descriptors / queues.
 * ===================================================================== */

/* ath9k_hw_write_associd, hw.c:3003-3005 */
void ar9285_set_bssid(struct ar9285 *ah, const uint8_t bssid[6], uint16_t aid)
{
    uint32_t b0 = (uint32_t)bssid[0] | ((uint32_t)bssid[1] << 8) |
                  ((uint32_t)bssid[2] << 16) | ((uint32_t)bssid[3] << 24);
    uint32_t b1 = (uint32_t)bssid[4] | ((uint32_t)bssid[5] << 8);

    ww32(ah, AR_BSS_ID0, b0);
    ww32(ah, AR_BSS_ID1, b1 | (((uint32_t)aid & 0x3fff) << AR_BSS_ID1_AID_S));
}

/* AR_RX_FILTER + AR_MCAST_FIL0/1 (recv.c:381-431 station rfilt build is the
 * caller's job via the AR_FILTER_* flags in ar9285.h; the multicast hash
 * algorithm for a real per-group filter was NOT FOUND in the fetched
 * source (DIGEST_B section 2) -- as Linux itself does absent that, accept
 * all multicast when AR_FILTER_MCAST is requested. */
void ar9285_set_rx_filter(struct ar9285 *ah, uint32_t filter)
{
    ww32(ah, AR_RX_FILTER, filter);
    if (filter & AR_FILTER_MCAST) {
        ww32(ah, AR_MCAST_FIL0, 0xFFFFFFFFu);
        ww32(ah, AR_MCAST_FIL1, 0xFFFFFFFFu);
    }
}

/* ath9k_hw_setuprxdesc, ar9002_mac.c:406-430 */
void ar9285_rx_desc_init(struct ar_desc *d, uint32_t desc_phys_next, uint32_t buf_phys,
                          uint32_t buf_len)
{
    d->link = desc_phys_next;
    d->data = buf_phys;
    d->ctl0 = 0;
    d->ctl1 = (buf_len & AR_BufLen) | AR_RxIntrReq;
    memset((void *)d->w, 0, sizeof(d->w)); /* rx status0..8 */
}

/* ds_rxstatus8 AR_RxDone / status0 rssi / rate / status1 datalen; poll +
 * fill (DIGEST_B section 2, mac.h rx status bits). RX status words live
 * in ar_desc.w[0..8] (status0..status8). */
void ar9285_rx_start(struct ar9285 *ah, uint32_t first_desc_phys)
{
    /* ath_startrecv order: ath9k_hw_putrxbuf (RXDP), ath9k_hw_rxena
     * (ar9002_hw_rx_enable, ar9002_mac.c:22-25), then
     * ath9k_hw_startpcureceive (mac.c:675-682) clears the DIAG RX gates. */
    ww32(ah, AR_RXDP, first_desc_phys);
    ww32(ah, AR_CR, AR_CR_RXE);
    clr_bit32(ah, AR_DIAG_SW, AR_DIAG_RX_DIS | AR_DIAG_RX_ABORT);
    set_bit32(ah, AR_DIAG_SW, AR_DIAG_ENCRYPT_DIS | AR_DIAG_DECRYPT_DIS);   /* software crypto only */
}

int ar9285_rx_desc_done(const struct ar_desc *d, int *len, int *rssi, int *rate, int *ok)
{
    uint32_t status8 = d->w[8];
    uint32_t status0, status1;

    if (!(status8 & AR_RxDone))
        return 0;

    status0 = d->w[0];
    status1 = d->w[1];

    *len = (int)(status1 & AR_DataLen);
    *rssi = (int)((status0 & AR_RxRSSIAnt00) >> AR_RxRSSIAnt00_S);
    *rate = (int)((status0 & AR_RxRate) >> AR_RxRate_S);
    /* ath9k_hw_rxprocdesc / ath9k_rx_accept: only CRC and PHY errors make a
     * frame unusable. With software crypto the MAC does not decrypt, so
     * DecryptCRCErr / MichaelErr / KeyMiss (status8) are not our business and
     * must not drop it; FrameOK is also clear when only a decrypt flag is set.
     * A frame split over several descriptors (AR_RxMore, status1) is dropped:
     * the 2 KiB buffer holds any frame we can receive. */
    *ok = (status8 & (AR_CRCErr | AR_PHYErr)) == 0 &&
          (status8 & (AR_RxFrameOK | AR_DecryptCRCErr | AR_MichaelErr)) != 0 &&
          !(status1 & AR_RxMore);
    return 1;
}

/* ar9002_set_txdesc, ar9002_mac.c:211-263, first/only/last buffer of a
 * non-aggregate frame: series 0 = rate_code with 4 tries, series 1-3 zero
 * (DurUpdateEna off), no key (AR_EncrType left AR_KEYTABLE_TYPE_CLR == 0
 * bit pattern, AR_DestIdxValid clear), frame type NORMAL (0), optional
 * no-ack. ds_ctl2/ctl3 hold the rate series (Linux's set11nTries/set11nRate
 * helpers collapse to "all weight on series 0" when only rates[0] is
 * valid); ds_ctl4/ctl5/ctl7 (RTS/CTS duration, per-series flags) are left
 * at 0 since this port never sets RTS/CTS or multi-rate series. */
void ar9285_tx_desc_fill(struct ar_desc *d, uint32_t buf_phys, uint32_t len, int rate_code,
                          int no_ack)
{
    uint32_t ctl0, ctl1, ctl2, ctl3;

    memset((void *)d->w, 0, sizeof(d->w)); /* tx status0..9 live in w[10..19] */

    d->link = 0;
    d->data = buf_phys;

    /* ctl0 FrameLen = pkt_len = fi->framelen = skb->len + FCS_LEN (xmit.c:2938,
     * 1471); ctl1 buffer length = buf_len[0] = skb->len (xmit.c:1470). */
    ctl0 = ((len + 4) & AR_FrameLen) | ((63u << AR_XmitPower0_S) & AR_XmitPower0) | AR_TxIntrReq;
    ctl1 = (len & AR_BufLen) /* buf_len[0]: the buffer, without the FCS the MAC appends */
           | ((0u << AR_FrameType_S) & AR_FrameType); /* ATH9K_PKT_TYPE_NORMAL */
    if (no_ack)
        ctl1 |= AR_NoAck;

    /* dur_update = !ieee80211_is_pspoll() (xmit.c:1281): every frame we send,
     * so the MAC computes the L-SIG duration (ar9002_set_txdesc ctl2). */
    ctl2 = ((4u << AR_XmitDataTries0_S) & AR_XmitDataTries0) | AR_DurUpdateEna;
    ctl3 = ((uint32_t)rate_code << AR_XmitRate0_S) & AR_XmitRate0;

    d->ctl0 = ctl0;
    d->ctl1 = ctl1;
    d->w[0] = ctl2;   /* ds_ctl2 */
    d->w[1] = ctl3;   /* ds_ctl3 */
    d->w[4] = 0;                               /* ds_ctl6: AR_EncrType = ATH9K_KEY_TYPE_CLEAR (0) */
    d->w[5] = (1u << 2) & 0x1c;                /* ds_ctl7: AR_ChainSel0 = chain mask 1 (single chain) */
}

void ar9285_tx_start(struct ar9285 *ah, uint32_t desc_phys)
{
    ww32(ah, AR_QTXDP(0), desc_phys);
    set_bit32(ah, AR_Q_TXE, 1u << 0);
}

int ar9285_tx_desc_done(const struct ar_desc *d, int *acked)
{
    uint32_t status9 = d->w[19]; /* ds_txstatus9 */
    uint32_t status1;

    if (!(status9 & AR_TxDone))
        return 0;

    status1 = d->w[11]; /* ds_txstatus1 */
    *acked = (status1 & AR_FrmXmitOK) != 0;
    return 1;
}

int ar9285_tx_busy(struct ar9285 *ah)
{
    return (rr32(ah, AR_Q_TXE) & (1u << 0)) != 0;
}


/* Receive error summary for the statistics: bit 0 = CRC or decrypt CRC error,
 * bit 1 = PHY error (rx status word 8, mac.h AR_CRCErr / AR_PHYErr). */
unsigned ar9285_rx_desc_errors(const struct ar_desc *d)
{
    uint32_t status8 = d->w[8];
    return ((status8 & AR_CRCErr) ? 1u : 0u) | ((status8 & AR_PHYErr) ? 2u : 0u);
}
