/* Intel AX201 Wi-Fi 6 (CNVi, "Qu"/"QuZ" silicon, PCI 8086:06F0) driver, stage A.
 *
 * Goal of stage A: load Intel's firmware, get the ALIVE notification and one command exchange, and
 * log every step so that a photo of the kernel log shows exactly how far it got. This cannot be
 * tested in QEMU, so every exit path prints one line saying which step failed and with what
 * status, and no failure ever stops the boot.
 *
 * The register sequences follow the Linux iwlwifi driver (drivers/net/wireless/intel/iwlwifi,
 * pcie/trans.c, trans-gen2.c, ctxt-info.c, rx.c, tx-gen2.c, mvm/fw.c) as a description of what
 * the hardware needs; the code is original. Everything is polled: PCI INTx is disabled, no MSI,
 * no MSI-X; the interrupt cause registers are read directly. See docs/design/ax201.md. */
#include "iwl.h"
#include "iwl_fw.h"
#include "net.h"
#include "pci.h"
#include "hw.h"
#include "lib.h"
#include "arch.h"
#include "mm.h"
#include "fs.h"
#include "multiboot2.h"

/* ---- registers (iwl-csr.h, iwl-prph.h, iwl-fh.h) ---- */
#define CSR_HW_IF_CONFIG   0x000
#define CSR_INT_COALESCING 0x004
#define CSR_INT            0x008
#define CSR_INT_MASK       0x00c
#define CSR_FH_INT_STATUS  0x010
#define CSR_RESET          0x020
#define CSR_GP_CNTRL       0x024
#define CSR_HW_REV         0x028
#define CSR_CTXT_INFO_BA   0x040
#define CSR_UCODE_DRV_GP1  0x054
#define CSR_UCODE_GP1_CLR  0x05c
#define CSR_UCODE_DRV_GP2  0x060
#define CSR_GIO_REG        0x03c
#define CSR_MBOX_SET_REG   0x088
#define CSR_HW_RF_ID       0x09c
#define CSR_MAC_SHADOW_CTRL 0x0a8
#define CSR_GIO_CHICKEN    0x100
#define CSR_DBG_HPET_MEM   0x240
#define CSR_DBG_LINK_PWR   0x250
#define CSR_MAC_ADDR0_OTP  0x380
#define CSR_MAC_ADDR1_OTP  0x384
#define CSR_MAC_ADDR0_STRAP 0x388
#define CSR_MAC_ADDR1_STRAP 0x38c
#define HBUS_MEM_RADDR     0x40c
#define HBUS_MEM_RDAT      0x41c
#define HBUS_PRPH_WADDR    0x444
#define HBUS_PRPH_RADDR    0x448
#define HBUS_PRPH_WDAT     0x44c
#define HBUS_PRPH_RDAT     0x450
#define HBUS_TARG_WRPTR    0x460
#define RFH_Q0_FRBDCB_WIDX_TRG 0x1c80

#define HW_IF_NIC_READY    0x00400000u
#define HW_IF_HAP_WAKE_L1A 0x00080000u
#define HW_IF_PREPARE      0x08000000u
#define HW_IF_MSK_MAC_STEP_DASH 0x0000000fu
#define HW_IF_MSK_PHY_TYPE 0x00000c00u
#define HW_IF_MSK_PHY_DASH 0x00003000u
#define HW_IF_MSK_PHY_STEP 0x0000c000u
#define HW_IF_BIT_MAC_SI   0x00000100u
#define HW_IF_BIT_RADIO_SI 0x00000200u   /* also D3_DEBUG */

#define INT_ALIVE   (1u << 0)
#define INT_WAKEUP  (1u << 1)
#define INT_SW_RX   (1u << 3)
#define INT_RF_KILL (1u << 7)
#define INT_SW_ERR  (1u << 25)
#define INT_SCD     (1u << 26)
#define INT_FH_TX   (1u << 27)
#define INT_RX_PERIODIC (1u << 28)
#define INT_HW_ERR  (1u << 29)
#define INT_FH_RX   (1u << 31)
#define INT_INI_SET (INT_FH_RX | INT_HW_ERR | INT_FH_TX | INT_SW_ERR | INT_RF_KILL | INT_SW_RX | \
                     INT_WAKEUP | INT_ALIVE | INT_RX_PERIODIC)

#define RESET_SW_RESET        0x00000080u
#define RESET_MASTER_DISABLED 0x00000100u
#define RESET_STOP_MASTER     0x00000200u
#define GP_MAC_CLOCK_READY    0x00000001u
#define GP_INIT_DONE          0x00000004u
#define GP_MAC_ACCESS_REQ     0x00000008u
#define GP_GOING_TO_SLEEP     0x00000010u
#define GP_HW_RF_KILL_SW      0x08000000u   /* set = radio switch on */
#define GIO_L0S_DISABLED      0x00000002u
#define GIO_CHICKEN_L1A_NO_L0S_RX 0x00800000u
#define DBG_HPET_VAL          0xffff0000u
#define LINK_PWR_MGMT_DISABLED 0x80000000u
#define MBOX_OS_ALIVE         (1u << 5)
#define UCODE_SW_BIT_RFKILL   0x00000002u
#define UCODE_GP1_CMD_BLOCKED 0x00000004u
#define FH_INT_BIT_ERR        0x80000000u

#define UREG_CHICK            0xa05c00u
#define UREG_CHICK_MSI_ENABLE (1u << 24)
#define UREG_CPU_INIT_RUN     0xa05c44u
#define UREG_UCODE_LOAD_STATUS 0xa05c40u
#define UREG_UMAC_CURRENT_PC  0xa05c18u
#define UREG_LMAC1_CURRENT_PC 0xa05c1cu
#define UMAG_SB_CPU_1_STATUS  0xa038c0u
#define UMAG_SB_CPU_2_STATUS  0xa038c4u
#define HPM_MAC_LTR_CSR       0xa0348cu
#define HPM_UMAC_LTR          0xa03480u
#define HPM_DEBUG             0xa03440u
#define HPM_HIPM_GEN_CFG      0xa03458u
#define PERSISTENCE_BIT       (1u << 12)
#define PREG_PRPH_WPROT_22000 0xa04d00u
#define PREG_WFPM_ACCESS      (1u << 12)

/* ---- firmware interface ---- */
#define CMD_ALIVE        0x01          /* UCODE_ALIVE_NTFY, group 0 */
#define CMD_ECHO         0x03
#define CMD_INIT_COMPLETE 0x04         /* INIT_COMPLETE_NOTIF, group 0 */
#define GRP_SYSTEM       0x02
#define CMD_INIT_EXT_CFG 0x03          /* INIT_EXTENDED_CFG_CMD, system group */
#define GRP_NVM          0x0c          /* REGULATORY_AND_NVM_GROUP */
#define CMD_NVM_ACCESS_COMPLETE 0x00
#define CMD_NVM_GET_INFO 0x02
#define INIT_FLAG_NVM    (1u << 1)     /* BIT(IWL_INIT_NVM) */
#define ALIVE_STATUS_OK  0xcafe

#define RX_RING     256                /* RBDs (Linux uses 512 on this chip, any power of two 8..4096 is valid) */
#define RX_NBUF     (RX_RING - 1)
#define RB_SIZE     4096
#define CMDQ_N      32
#define TX_BUFS     64                 /* TX bounce buffers = frames in flight; divides the 256-entry TFD ring */
#define CMD_SLOT   4096               /* bytes per command buffer slot (fits UMAC scan reqs) */
#define POOL_MAX    1200

#define LOG_LINES   64
#define LOG_W       116

/* ---- hardware structures (little endian, x86 only) ---- */
struct ctxt_info {                          /* struct iwl_context_info */
    uint16_t mac_id, version, size, reserved;           /* version block */
    uint32_t control_flags, reserved_c;
    uint64_t reserved0;
    uint64_t free_rbd_addr, used_rbd_addr, status_wr_ptr;
    uint64_t cmd_queue_addr; uint8_t cmd_queue_size, hc_res[7];
    uint32_t reserved1[4];
    uint64_t core_dump_addr; uint32_t core_dump_size, cd_res;
    uint64_t early_dbg_addr; uint32_t early_dbg_size, ed_res;
    uint64_t pnvm_addr; uint32_t pnvm_size, pn_res;
    uint32_t reserved2[16];
    uint64_t umac_img[64], lmac_img[64], virtual_img[64];
    uint32_t reserved3[16];
};
_Static_assert(sizeof(struct ctxt_info) == 1792, "context info layout");

struct tfh_tb { uint16_t len; uint64_t addr; } PACKED;
struct tfh_tfd { uint16_t num_tbs; struct tfh_tb tbs[25]; uint32_t pad; } PACKED;   /* 256 bytes */
_Static_assert(sizeof(struct tfh_tfd) == 256, "TFD layout");

struct rb_status { uint16_t closed_rb_num, closed_fr_num, finished_rb_num, finished_fr_num; uint32_t spare; } PACKED;

/* RX MPDU descriptor (22000 / AX201, RX_MPDU_RES_START_API_S_VER_4 = v1, 48 bytes) */
struct iwl_rx_mpdu_desc {
    uint16_t mpdu_len;
    uint8_t  mac_flags1, mac_flags2;
    uint8_t  amsdu_info;
    uint16_t phy_info;
    uint8_t  mac_phy_idx;
    uint16_t raw_csum, l3l4_flags;
    uint32_t status;
    uint32_t reorder_data;
    uint32_t rss_hash;
    uint32_t filter_match;
    uint32_t rate_n_flags;
    uint8_t  energy_a, energy_b, channel, mac_context;
    uint32_t gp2_on_air_rise;
    uint64_t tsf_on_air_rise;
} PACKED;
_Static_assert(sizeof(struct iwl_rx_mpdu_desc) == 48, "rx mpdu desc v4 layout");

/* SCAN_CFG_CMD v5 */
struct iwl_scan_config_v5 {
    uint8_t  enable_cam_mode;
    uint8_t  enable_promiscuous_mode;
    uint8_t  bcast_sta_id;
    uint8_t  reserved;
    uint32_t tx_chains;
    uint32_t rx_chains;
} PACKED;

/* SCAN_REQ_UMAC v15 (matches Linux struct iwl_scan_req_umac_v17, API VER 14..17) */
struct iwl_scan_probe_seg { uint16_t offset, len; } PACKED;
struct iwl_scan_probe_req_v2 {
    struct iwl_scan_probe_seg mac_header;
    struct iwl_scan_probe_seg band_data[3];
    struct iwl_scan_probe_seg common_data;
    uint8_t buf[512];
} PACKED;
struct iwl_scan_ssid_ie { uint8_t id, len, ssid[32]; } PACKED;
struct iwl_scan_chan_cfg_umac {
    uint32_t flags;
    uint8_t  channel_num;
    uint8_t  psd_20;
    uint8_t  iter_count;
    uint8_t  iter_interval;
} PACKED;
struct iwl_scan_req_umac_v15 {
    uint32_t uid;
    uint32_t ooc_priority;
    /* general_params v11 (36 bytes) */
    uint16_t gen_flags;
    uint8_t  gen_reserved;
    uint8_t  scan_start_mac_id;
    uint8_t  active_dwell[2];
    uint8_t  adwell_default_2g;
    uint8_t  adwell_default_5g;
    uint8_t  adwell_default_social_chn;
    uint8_t  gen_flags2;
    uint16_t adwell_max_budget;
    uint32_t max_out_of_time[2];
    uint32_t suspend_time[2];
    uint32_t scan_priority;
    uint8_t  passive_dwell[2];
    uint8_t  num_of_fragments[2];
    /* channel_params v7 (540 bytes) */
    uint8_t  chan_flags;
    uint8_t  chan_count;
    uint8_t  n_aps_override[2];
    struct iwl_scan_chan_cfg_umac chan_cfg[67];
    /* periodic_params v1 (12 bytes) */
    struct { uint16_t interval; uint8_t iter_count, reserved; } PACKED schedule[2];
    uint16_t delay;
    uint16_t per_reserved;
    /* probe_params v4 (1344 bytes) */
    struct iwl_scan_probe_req_v2 preq;
    uint8_t  short_ssid_num;
    uint8_t  bssid_num;
    uint16_t probe_reserved;
    struct iwl_scan_ssid_ie direct_scan[20];
    uint32_t short_ssid[8];
    uint8_t  bssid_array[16][6];
} PACKED;
_Static_assert(sizeof(struct iwl_scan_req_umac_v15) == 1940, "scan req umac v15 layout");

/* ---- device table ---- */
/* the id table lives in iwl_ids.h (WP-295), built from the Linux iwlwifi device lists */
#include "iwl_ids.h"

/* ---- state ---- */
static struct {
    bool seen, running, failed, nic_dead, disabled;
    uint64_t restart_after;                       /* no restart attempt before this tick (back-off after a failed one) */
    int restart_fails, hard_resets;
    uint16_t dev, subdev;
    uint8_t pci_rev, fam;
    const char *name;
    int step_n;
    /* WP-295: per-step result table for the photographable report */
    struct { char name[56]; int8_t res; char info[112]; } sr[14];   /* res: 0 running, 1 ok, -1 failed */
    int nsr;
    uint16_t vendor, sub_vendor;
    const char *matched_by;                       /* "device id" or "class 0280 fallback" */
    int fw_err;                                   /* last firmware read error (negative errno) */
    char step[64];
    char err[120];
    struct pci_dev pd;
    volatile uint8_t *regs;
    uint32_t hw_rev, hw_rf_id;
    uint8_t mac[6];
    bool mac_ok;
    char fwfile[48];
    char fwver[48];
    uint32_t phy_sku;
    int fw_alive_notif_ver;
    /* dma pool */
    uint64_t pool_pg[POOL_MAX];
    bool pool_used[POOL_MAX];
    int pool_n, pool_topups;
    /* ctxt info */
    struct ctxt_info *ci; uint64_t ci_phys;
    /* rx */
    uint64_t *free_bd; uint64_t free_bd_phys;
    uint32_t *used_bd; uint64_t used_bd_phys;
    struct rb_status *rbs; uint64_t rbs_phys;
    uint64_t rb_phys[RX_NBUF];
    uint8_t *rb_virt[RX_NBUF];
    unsigned rx_read, rx_wr, rx_wr_actual;
    bool rx_armed;
    /* command queue */
    struct tfh_tfd *tfd; uint64_t tfd_phys;
    uint8_t *first_tb; uint64_t first_tb_phys;
    uint8_t *cmdbuf[CMDQ_N]; uint64_t cmdbuf_phys[CMDQ_N];
    unsigned q_wr;
    /* notification state */
    bool alive_ntf, init_complete, alive_irq;
    uint16_t alive_status, alive_flags;
    uint32_t lmac_major, lmac_minor, umac_major, umac_minor, scd_base, lmac_err_tbl, umac_err_tbl;
    uint8_t lmac_subtype, lmac_type;
    int pend_seq; uint8_t pend_grp, pend_cmd;
    bool pend_done; uint8_t pend_data[64]; uint32_t pend_len;
    unsigned n_rx_pkts, n_rx_late;
    uint32_t last_cmd_grp_cmd;
    /* scanning and connection */
    uint32_t tx_chains, rx_chains;
    bool scanning, scan_done;
    uint64_t scan_start;
    struct wifi_bss bsses[32];
    int nbss;
    bool connected;
    char connected_ssid[33];
    /* Stage B contexts & Gen2 TX data queue */
    bool ctx_added, sta_added, txq_ready, is_assoc;
    uint8_t cur_ch;
    uint16_t txq_id, tx_qsize;
    unsigned tx_wr;
    unsigned tx_rd;                               /* oldest TFD the firmware may still be reading (reclaimed by TX_CMD responses) */
    unsigned tx_full, tx_done;                    /* frames dropped because every bounce buffer was in flight / completions seen */
    uint64_t tx_ts[TX_BUFS];                      /* when each bounce buffer was handed to the firmware (ms) */
    uint32_t last_gp2;
    uint64_t last_tsf;
    int fw_pool_mark;
    struct tfh_tfd *tx_tfd; uint64_t tx_tfd_phys;
    uint8_t *tx_bc; uint64_t tx_bc_phys;
    uint8_t *tx_buf[TX_BUFS]; uint64_t tx_buf_phys[TX_BUFS];
    /* log ring */
    char log[LOG_LINES][LOG_W];
    unsigned log_seq;
    uint64_t last_poll;
} g;

/* ---- logging ---- */
/* The first firmware failure and what led up to it. The retry loop after a crash floods the
 * 64-line ring within minutes, so the first error tables and the lines just before them are
 * copied here the moment the first failure is seen and never overwritten. */
#define FF_CAP 12288
static char ff_buf[FF_CAP];
static size_t ff_n;
static bool ff_on;

static void ff_add(const char *l)
{
    size_t len = strlen(l);
    if (ff_n + len + 2 > FF_CAP)
        return;
    memcpy(ff_buf + ff_n, l, len);
    ff_n += len;
    ff_buf[ff_n++] = '\n';
    ff_buf[ff_n] = 0;
}

size_t iwl_first_fail_dump(char *buf, size_t cap)
{
    size_t n = ff_n < cap - 1 ? ff_n : cap - 1;
    memcpy(buf, ff_buf, n);
    buf[n] = 0;
    return n;
}

static void ilog(const char *fmt, ...) __attribute__((format(printf, 1, 2)));
static void ilog(const char *fmt, ...)
{
    char *line = g.log[g.log_seq % LOG_LINES];
    va_list ap;
    va_start(ap, fmt);
    kvsnprintf(line, LOG_W, fmt, ap);
    va_end(ap);
    g.log_seq++;
    kprintf("iwl: %s\n", line);
    if (!ff_on) {
        if (strstr(line, "error table") || strstr(line, "soft-restarting") || strstr(line, "FAIL at")) {
            ff_on = true;
            unsigned back = g.log_seq - 1 < 24 ? g.log_seq - 1 : 24;
            for (unsigned i = back; i > 0; i--)
                ff_add(g.log[(g.log_seq - 1 - i) % LOG_LINES]);
            ff_add(line);
        }
    } else {
        ff_add(line);
    }
}

size_t iwl_log_dump(char *buf, size_t cap)
{
    size_t n = 0;
    unsigned first = g.log_seq > LOG_LINES ? g.log_seq - LOG_LINES : 0;
    for (unsigned s = first; s < g.log_seq; s++) {
        const char *l = g.log[s % LOG_LINES];
        size_t len = strlen(l);
        if (n + len + 2 > cap)
            break;
        memcpy(buf + n, l, len);
        n += len;
        buf[n++] = '\n';
    }
    if (n < cap)
        buf[n] = 0;
    return n;
}


static void step(const char *name)
{
    if (g.nsr > 0 && g.sr[g.nsr - 1].res == 0)
        g.sr[g.nsr - 1].res = 1;                       /* the previous step ended without a failure */
    if (g.nsr < (int)ARRAY_SIZE(g.sr)) {
        strlcpy(g.sr[g.nsr].name, name, sizeof g.sr[g.nsr].name);
        g.sr[g.nsr].res = 0;
        g.sr[g.nsr].info[0] = 0;
        g.nsr++;
    }
    g.step_n++;
    ksnprintf(g.step, sizeof g.step, "%d %s", g.step_n, name);
    ilog("step %d: %s", g.step_n, name);
}

/* attach a short result to the running step (HW_REV, firmware file ...) */
static void note(const char *fmt, ...) __attribute__((format(printf, 1, 2)));
static void note(const char *fmt, ...)
{
    if (g.nsr <= 0)
        return;
    va_list ap;
    va_start(ap, fmt);
    kvsnprintf(g.sr[g.nsr - 1].info, sizeof g.sr[g.nsr - 1].info, fmt, ap);
    va_end(ap);
}

static void fail(const char *fmt, ...) __attribute__((format(printf, 1, 2)));
static void fail(const char *fmt, ...)
{
    char msg[120];
    va_list ap;
    va_start(ap, fmt);
    kvsnprintf(msg, sizeof msg, fmt, ap);
    va_end(ap);
    if (g.failed)
        return;
    g.failed = true;
    strlcpy(g.err, msg, sizeof g.err);
    if (g.nsr > 0) {
        g.sr[g.nsr - 1].res = -1;
        strlcpy(g.sr[g.nsr - 1].info, msg, sizeof g.sr[g.nsr - 1].info);
    }
    ilog("FAIL at step %s: %s", g.step, msg);
    boot_warn("Wi-Fi: Intel %s stopped at step %s: %s", g.name ? g.name : "AX201", g.step, msg);
}

/* ---- register access ---- */
#ifdef IWL_MOCK       /* host test (scripts/iwlmock.c): the registers are a software model of the NIC */
uint32_t mock_rd(uint32_t off);
void mock_wr(uint32_t off, uint32_t v);
static inline uint32_t rd(uint32_t off) { return mock_rd(off); }
static inline void wr(uint32_t off, uint32_t v) { mock_wr(off, v); }
static inline void wr8(uint32_t off, uint8_t v) { (void)off; (void)v; }
#else
static inline uint32_t rd(uint32_t off) { return *(volatile uint32_t *)(g.regs + off); }
static inline void wr(uint32_t off, uint32_t v) { *(volatile uint32_t *)(g.regs + off) = v; }
static inline void wr8(uint32_t off, uint8_t v) { *(volatile uint8_t *)(g.regs + off) = v; }
#endif
static inline void setbit(uint32_t off, uint32_t m) { wr(off, rd(off) | m); }
static inline void clrbit(uint32_t off, uint32_t m) { wr(off, rd(off) & ~m); }

/* wait until (reg & mask) == bits; returns microseconds waited, or -1 on timeout */
static int poll_bit(uint32_t off, uint32_t bits, uint32_t mask, int timeout_us)
{
    int t = 0;
    do {
        if ((rd(off) & mask) == (bits & mask))
            return t;
        udelay(10);
        t += 10;
    } while (t < timeout_us);
    return -1;
}

/* wake the NIC for peripheral register access (iwl_trans_pcie_grab_nic_access) */
static bool grab(void)
{
    setbit(CSR_GP_CNTRL, GP_MAC_ACCESS_REQ);
    udelay(2);
    if (poll_bit(CSR_GP_CNTRL, 1, GP_MAC_CLOCK_READY | GP_GOING_TO_SLEEP, 15000) < 0) {
        if (!g.nic_dead)
            ilog("MAC access request timed out, GP_CNTRL=%08x", rd(CSR_GP_CNTRL));
        g.nic_dead = true;
        return false;
    }
    return true;
}

static void release(void)
{
    clrbit(CSR_GP_CNTRL, GP_MAC_ACCESS_REQ);
}

static uint32_t prph_r_ng(uint32_t a)
{
    wr(HBUS_PRPH_RADDR, (a & 0x000fffffu) | (3u << 24));
    return rd(HBUS_PRPH_RDAT);
}

static void prph_w_ng(uint32_t a, uint32_t v)
{
    wr(HBUS_PRPH_WADDR, (a & 0x000fffffu) | (3u << 24));
    wr(HBUS_PRPH_WDAT, v);
}

static uint32_t prph_r(uint32_t a)
{
    if (!grab())
        return 0x5a5a5a5a;
    uint32_t v = prph_r_ng(a);
    release();
    return v;
}

static bool prph_w(uint32_t a, uint32_t v)
{
    if (!grab())
        return false;
    prph_w_ng(a, v);
    release();
    return true;
}

static void prph_setbits(uint32_t a, uint32_t m)
{
    if (!grab())
        return;
    prph_w_ng(a, prph_r_ng(a) | m);
    release();
}

static void prph_clrbits(uint32_t a, uint32_t m)
{
    if (!grab())
        return;
    prph_w_ng(a, prph_r_ng(a) & ~m);
    release();
}

/* read firmware SRAM (error tables); needs the NIC awake */
static void read_mem(uint32_t addr, uint32_t *out, int dwords)
{
    if (!grab()) {
        for (int i = 0; i < dwords; i++)
            out[i] = 0x5a5a5a5a;
        return;
    }
    wr(HBUS_MEM_RADDR, addr);
    for (int i = 0; i < dwords; i++)
        out[i] = rd(HBUS_MEM_RDAT);
    release();
}

/* waits are measured in time actually spent in wait_us(): they stay bounded even if no timer runs (interrupts off, TSC not calibrated) */
static uint64_t vus;
static void wait_us(uint64_t us) { udelay(us); vus += us; }
static uint64_t now_ms(void) { return vus / 1000; }

/* ---- DMA page pool: contiguous runs carved out of individually allocated <4 GiB pages ---- */
static int pool_fill(int pages)
{
    if (pages > POOL_MAX)
        return -1;
    for (int i = 0; i < pages; i++) {
        uint64_t p = dma_alloc_page();
        if (!p)
            return -1;
        if (g.pool_n >= POOL_MAX) {
            pmm_free(p);
            return -1;
        }
        int j = g.pool_n++;
        while (j > 0 && g.pool_pg[j - 1] > p) {          /* keep the array sorted, the used flags move with it */
            g.pool_pg[j] = g.pool_pg[j - 1];
            g.pool_used[j] = g.pool_used[j - 1];
            j--;
        }
        g.pool_pg[j] = p;
        g.pool_used[j] = false;
    }
    return 0;
}

static int pool_find_run(int pages)
{
    for (int i = 0; i + pages <= g.pool_n; i++) {
        bool ok = true;
        for (int j = 0; j < pages && ok; j++)
            if (g.pool_used[i + j] || g.pool_pg[i + j] != g.pool_pg[i] + (uint64_t)j * PAGE_SIZE)
                ok = false;
        if (ok)
            return i;
    }
    return -1;
}

/* physical address of `pages` consecutive free pages (zeroed), 0 if there is no such run. When the
 * pool has none it is topped up with more pages a few times: the page allocator hands out frames
 * in address order, so fresh pages usually extend or create runs. */
static uint64_t pool_take(int pages)
{
    for (int attempt = 0; attempt < 40; attempt++) {
        int i = pool_find_run(pages);
        if (i >= 0) {
            for (int j = 0; j < pages; j++)
                g.pool_used[i + j] = true;
            memset(P2V(g.pool_pg[i]), 0, (size_t)pages * PAGE_SIZE);
            return g.pool_pg[i];
        }
        if (pool_fill(24) < 0)
            break;
        g.pool_topups++;
    }
    return 0;
}

static int pool_free_pages(void)
{
    int n = 0;
    for (int i = 0; i < g.pool_n; i++)
        n += !g.pool_used[i];
    return n;
}

/* ---- bring-up helpers (each mirrors a Linux function named in the comment) ---- */

/* iwl_pcie_set_hw_ready */
static int set_hw_ready(void)
{
    setbit(CSR_HW_IF_CONFIG, HW_IF_NIC_READY);
    int r = poll_bit(CSR_HW_IF_CONFIG, HW_IF_NIC_READY, HW_IF_NIC_READY, 50000);
    if (r >= 0)
        setbit(CSR_MBOX_SET_REG, MBOX_OS_ALIVE);
    return r;
}

/* iwl_pcie_prepare_card_hw (waits shortened: at most about 0.3 s) */
static int prepare_card(void)
{
    if (set_hw_ready() >= 0)
        return 0;
    setbit(CSR_DBG_LINK_PWR, LINK_PWR_MGMT_DISABLED);
    mdelay(1);
    for (int iter = 0; iter < 10; iter++) {
        setbit(CSR_HW_IF_CONFIG, HW_IF_PREPARE);
        for (int t = 0; t < 50000; t += 500) {
            if (set_hw_ready() >= 0)
                return 0;
            udelay(500);
        }
        mdelay(5);
    }
    return -1;
}

/* iwl_finish_nic_init: INIT_DONE, then wait for the MAC clock */
static int finish_nic_init(void)
{
    setbit(CSR_GP_CNTRL, GP_INIT_DONE);
    return poll_bit(CSR_GP_CNTRL, GP_MAC_CLOCK_READY, GP_MAC_CLOCK_READY, 25000);
}

/* iwl_trans_pcie_sw_reset(retake_ownership = true) */
static int sw_reset_retake(void)
{
    setbit(CSR_RESET, RESET_SW_RESET);
    mdelay(6);
    return prepare_card();
}

static void disable_interrupts(void)
{
    wr(CSR_INT_MASK, 0);
    wr(CSR_INT, 0xffffffffu);
    wr(CSR_FH_INT_STATUS, 0xffffffffu);
}

/* stop the bus master and reset the chip so nothing keeps DMAing into pages we may reuse.
 * The DMA pages themselves are never returned (a stuck device could still write to them). */
static void quiesce(void)
{
    if (!g.regs || rd(CSR_HW_REV) == 0xffffffffu)
        return;
    disable_interrupts();
    setbit(CSR_RESET, RESET_STOP_MASTER);
    poll_bit(CSR_RESET, RESET_MASTER_DISABLED, RESET_MASTER_DISABLED, 100);
    setbit(CSR_RESET, RESET_SW_RESET);
    mdelay(6);
    clrbit(CSR_GP_CNTRL, GP_INIT_DONE);
    g.running = false;
}

static uint32_t le32(const uint8_t *p) { return (uint32_t)p[0] | (uint32_t)p[1] << 8 | (uint32_t)p[2] << 16 | (uint32_t)p[3] << 24; }
static uint16_t le16(const uint8_t *p) { return (uint16_t)(p[0] | p[1] << 8); }

/* iwl_flip_hw_address */
static void mac_from_csr(uint32_t a0, uint32_t a1, uint8_t *d)
{
    d[0] = (uint8_t)(a0 >> 24); d[1] = (uint8_t)(a0 >> 16); d[2] = (uint8_t)(a0 >> 8); d[3] = (uint8_t)a0;
    d[4] = (uint8_t)(a1 >> 8); d[5] = (uint8_t)a1;
}

static bool mac_valid(const uint8_t *m)
{
    bool zero = true, ff = true;
    for (int i = 0; i < 6; i++) {
        zero &= m[i] == 0;
        ff &= m[i] == 0xff;
    }
    return !zero && !ff && !(m[0] & 1);
}

static void read_mac(const char *when)
{
    uint32_t s0 = rd(CSR_MAC_ADDR0_STRAP), s1 = rd(CSR_MAC_ADDR1_STRAP);
    uint32_t o0 = rd(CSR_MAC_ADDR0_OTP), o1 = rd(CSR_MAC_ADDR1_OTP);
    uint8_t ms[6], mo[6];
    mac_from_csr(s0, s1, ms);
    mac_from_csr(o0, o1, mo);
    ilog("MAC %s: strap %08x %08x -> %02x:%02x:%02x:%02x:%02x:%02x%s", when, s0, s1, ms[0], ms[1], ms[2],
         ms[3], ms[4], ms[5], mac_valid(ms) ? "" : " (invalid)");
    ilog("MAC %s: otp   %08x %08x -> %02x:%02x:%02x:%02x:%02x:%02x%s", when, o0, o1, mo[0], mo[1], mo[2],
         mo[3], mo[4], mo[5], mac_valid(mo) ? "" : " (invalid)");
    if (mac_valid(ms)) { memcpy(g.mac, ms, 6); g.mac_ok = true; }
    else if (mac_valid(mo)) { memcpy(g.mac, mo, 6); g.mac_ok = true; }
}

/* ---- PCI helpers ---- */
static int pci_cap(const struct pci_dev *p, uint8_t id)
{
    if (!(pci_read16(p, 0x06) & 0x10))
        return 0;
    uint8_t cap = pci_read8(p, 0x34) & 0xfc;
    for (int n = 0; cap && n < 48; n++) {
        if (pci_read8(p, cap) == id)
            return cap;
        cap = pci_read8(p, cap + 1) & 0xfc;
    }
    return 0;
}

/* ---- firmware file ---- */
static uint8_t *fw_read(const char *path, size_t *len, int *err)
{
    struct file *f = vfs_open(path, O_RDONLY, err);
    if (!f) {
        if (!*err)
            *err = -ENOENT;
        return NULL;
    }
    size_t size = f->ino ? (size_t)f->ino->size : 0;
    if (!size || size > (16u << 20)) {
        file_close(f);
        *err = -EINVAL;
        return NULL;
    }
    uint8_t *buf = kmalloc(size);
    if (!buf) {
        file_close(f);
        *err = -ENOMEM;
        return NULL;
    }
    size_t n = 0;
    ssize_t r;
    while (n < size && (r = vfs_read(f, buf + n, size - n)) > 0)
        n += (size_t)r;
    file_close(f);
    if (n != size) {
        kfree(buf);
        *err = -EIO;
        return NULL;
    }
    *len = n;
    return buf;
}

/* ---- RX ---- */
static void rx_doorbell(void)
{
    unsigned actual = g.rx_wr & ~7u;
    if (actual != g.rx_wr_actual) {
        g.rx_wr_actual = actual;
        __sync_synchronize();
        wr(RFH_Q0_FRBDCB_WIDX_TRG, actual);
    }
}

/* iwl_pcie_rxmq_restock at the ALIVE interrupt: only now has the firmware configured the RFH */
static void rx_arm(void)
{
    for (unsigned i = 0; i < RX_NBUF; i++)
        g.free_bd[i] = g.rb_phys[i] | (i + 1);
    g.rx_wr = RX_NBUF;
    g.rx_wr_actual = 0;
    g.rx_armed = true;
    rx_doorbell();
    ilog("RX ring armed: %u buffers posted, write index %u", RX_NBUF, g.rx_wr_actual);
}

static void note_alive(const uint8_t *d, uint32_t len)
{
    /* UCODE_ALIVE_NTFY: status, flags, lmac_data[1 or 2] (48 bytes each), umac (16), sku (v5+), imr (v6) */
    if (len < 68) {
        ilog("ALIVE notification too short (%u bytes)", len);
        return;
    }
    g.alive_status = le16(d);
    g.alive_flags = le16(d + 2);
    g.lmac_major = le32(d + 4);
    g.lmac_minor = le32(d + 8);
    g.lmac_subtype = d[12];
    g.lmac_type = d[13];
    g.lmac_err_tbl = le32(d + 20);
    g.scd_base = le32(d + 40);
    uint32_t uo = len >= 116 ? 100 : 52;       /* v4+ carry two lmac blocks */
    if (len >= uo + 16) {
        g.umac_major = le32(d + uo);
        g.umac_minor = le32(d + uo + 4);
        g.umac_err_tbl = le32(d + uo + 8) & ~0x1u;
    }
    g.alive_ntf = true;
    ilog("ALIVE notification: %u bytes, status %04x (%s), flags %04x", len, g.alive_status,
         g.alive_status == ALIVE_STATUS_OK ? "OK" : "NOT OK", g.alive_flags);
    ilog("ALIVE lmac %u.%u subtype %u type %u, umac %u.%u, scd_base %08x", g.lmac_major, g.lmac_minor,
         g.lmac_subtype, g.lmac_type, g.umac_major, g.umac_minor, g.scd_base);
}

static void iwl_add_bss(const uint8_t *bssid, const char *ssid, uint8_t channel, int8_t rssi, uint8_t security)
{
    if (!ssid || !ssid[0])
        return;
    for (int i = 0; i < g.nbss; i++) {
        if (!memcmp(g.bsses[i].bssid, bssid, 6)) {
            strlcpy(g.bsses[i].ssid, ssid, sizeof g.bsses[i].ssid);
            g.bsses[i].channel = channel;
            g.bsses[i].rssi = rssi;
            g.bsses[i].security = security;
            return;
        }
    }
    if (g.nbss < 32) {
        struct wifi_bss *b = &g.bsses[g.nbss++];
        memcpy(b->bssid, bssid, 6);
        strlcpy(b->ssid, ssid, sizeof b->ssid);
        b->channel = channel;
        b->rssi = rssi;
        b->security = security;
        ilog("AX201: discovered '%s' (ch %d, %s)", ssid, channel, security == WIFI_OPEN ? "open" : "WPA2");
    }
}

static void iwl_parse_beacon_frame(const uint8_t *f, uint32_t flen, int8_t rx_rssi, uint8_t rx_chan)
{
    if (flen < 36)
        return;
    uint16_t fc = (uint16_t)(f[0] | (f[1] << 8));
    uint16_t subtype = fc & 0x00F0;
    if ((fc & 0x000C) != 0 || (subtype != 0x0080 && subtype != 0x0050))
        return;
    const uint8_t *bssid = f + 16;
    uint16_t cap = (uint16_t)(f[34] | (f[35] << 8));
    char ssid[33];
    memset(ssid, 0, sizeof ssid);
    uint8_t channel = rx_chan ? rx_chan : 1;
    bool rsn = false, wpa1 = false;
    uint32_t pos = 36;
    while (pos + 2 <= flen) {
        uint8_t id = f[pos];
        uint8_t elen = f[pos + 1];
        if (pos + 2 + elen > flen)
            break;
        const uint8_t *body = f + pos + 2;
        if (id == 0 && elen <= 32) {
            memcpy(ssid, body, elen);
            ssid[elen] = 0;
        } else if (id == 3 && elen >= 1) {
            channel = body[0];
        } else if (id == 48 && elen >= 2) {
            rsn = true;
        } else if (id == 221 && elen >= 4 && !memcmp(body, "\x00\x50\xF2\x01", 4)) {
            wpa1 = true;
        }
        pos += 2 + elen;
    }
    uint8_t sec = WIFI_OPEN;
    if (cap & 0x0010) {
        if (rsn)
            sec = WIFI_WPA2;
        else
            sec = WIFI_UNSUPPORTED;
    }
    (void)wpa1;
    if (ssid[0]) {
        iwl_add_bss(bssid, ssid, channel, rx_rssi ? rx_rssi : -65, sec);
    }
}

static void handle_pkt(const uint8_t *p, uint32_t len)
{
    uint8_t cmd = p[0], grp = p[1];
    uint16_t seq = le16(p + 2);
    const uint8_t *d = p + 4;
    uint32_t dlen = len - 4;
    g.n_rx_pkts++;
    g.last_cmd_grp_cmd = (uint32_t)grp << 8 | cmd;
    bool response = !(seq & 0x8000);
    if (g.pend_seq >= 0 && response && (seq & 0xff) == (unsigned)(g.pend_seq & 0xff) && cmd == g.pend_cmd &&
        grp == g.pend_grp) {
        g.pend_done = true;
        g.pend_len = dlen;
        memcpy(g.pend_data, d, MIN(dlen, (uint32_t)sizeof g.pend_data));
        return;
    }
    if (grp == 0 && cmd == CMD_ALIVE) {
        note_alive(d, dlen);
        return;
    }
    if (grp == 0 && cmd == CMD_INIT_COMPLETE) {
        g.init_complete = true;
        ilog("INIT_COMPLETE notification, %u bytes, first word %08x", dlen, dlen >= 4 ? le32(d) : 0);
        return;
    }
    if (cmd == 0xc1) {
        /* REPLY_RX_MPDU_CMD (22000): 64-byte iwl_rx_mpdu_desc + optional 2B pad */
        if (dlen > sizeof(struct iwl_rx_mpdu_desc)) {
            const struct iwl_rx_mpdu_desc *desc = (const struct iwl_rx_mpdu_desc *)d;
            uint32_t off = sizeof(struct iwl_rx_mpdu_desc) + ((desc->mac_flags2 & 0x20) ? 2u : 0u);
            if (dlen > off) {
                uint32_t mlen = desc->mpdu_len;
                if (mlen > dlen - off)
                    mlen = dlen - off;
                int8_t rssi = desc->energy_a ? -(int8_t)desc->energy_a : -65;
                g.last_gp2 = desc->gp2_on_air_rise;
                g.last_tsf = desc->tsf_on_air_rise;
                iwl_parse_beacon_frame(d + off, mlen, rssi, desc->channel);
#ifndef IWL_MOCK
                wifi_rx_mpdu(d + off, mlen, rssi, desc->channel);
#endif
            }
        }
        return;
    }
    if ((grp == 0 || grp == 1) && cmd == 0x0f) {
        /* SCAN_COMPLETE_UMAC (16 bytes: uid(4), last_sched(4), last_iter(1), status(1), ebs_status(1), ...) */
        g.scanning = false;
        g.scan_done = true;
        ilog("UMAC scan complete: %d networks found (status=%u ebs=%u iter=%u pkts=%u)", g.nbss,
             dlen >= 10 ? d[9] : 0xff, dlen >= 11 ? d[10] : 0xff, dlen >= 9 ? d[8] : 0xff, g.n_rx_pkts);
        return;
    }
    if (grp == 0x03 && cmd == 0xfb && g.running) {
        ilog("SESSION_PROT notif: mac=%u status=%u start=%u conf=%u",
             dlen >= 4 ? le32(d) : 0, dlen >= 8 ? le32(d + 4) : 0,
             dlen >= 12 ? le32(d + 8) : 0, dlen >= 16 ? le32(d + 12) : 0);
        return;
    }
    if (grp == 0 && cmd == 0x1c && g.running) {
        static int tx_rsp_cnt;
        if (++tx_rsp_cnt <= 8)
            ilog("TX_CMD rsp #%d: seq=%04x dlen=%u w0=%08x w1=%08x", tx_rsp_cnt, seq, dlen,
                 dlen >= 4 ? le32(d) : 0, dlen >= 8 ? le32(d + 4) : 0);
        /* the sequence field is (queue << 8 | TFD index) of the frame that was sent: the firmware is done with it
         * and with everything queued before it, so those bounce buffers are free again */
        if (g.txq_ready && g.tx_qsize == 256 && ((seq >> 8) & 0x1f) == g.txq_id) {
            unsigned idx = seq & 0xffu;
            unsigned done = (idx - g.tx_rd) & 0xffu;
            unsigned inflight = (g.tx_wr - g.tx_rd) & 0xffu;
            if (done < inflight) {
                g.tx_rd = (idx + 1) & 0xffu;
                g.tx_done++;
            }
        }
        return;
    }
    /* anything else: log the first few, then only count them */
    if (g.running) {
        g.n_rx_late++;
        if (g.n_rx_late <= 12)
            ilog("late notification group %02x cmd %02x seq %04x len %u", grp, cmd, seq, dlen);
    } else {
        ilog("notification group %02x cmd %02x seq %04x len %u%s", grp, cmd, seq, dlen,
             response ? " (response)" : "");
    }
}

static void rx_process_rb(const uint8_t *page)
{
    uint32_t off = 0;
    while (off + 8 <= RB_SIZE) {
        uint32_t lf = le32(page + off);
        if (lf == 0x55550000u)                         /* FH_RSCSR_FRAME_INVALID: end of this buffer */
            break;
        uint32_t len = lf & 0x3fff;
        if (len < 4 || off + len + 4 > RB_SIZE)
            break;
        handle_pkt(page + off + 4, len);
        off += (len + 4 + 63) & ~63u;                 /* frames are 64 byte aligned */
    }
}

/* returns the number of receive buffers consumed */
static int rx_drain(void)
{
    if (!g.rx_armed)
        return 0;
    int n = 0;
    __asm__ volatile("" ::: "memory");                 /* the device writes the status block behind the compiler's back */
    unsigned closed = *(volatile uint16_t *)&g.rbs->closed_rb_num & 0x0fff;
    __asm__ volatile("lfence" ::: "memory");
    closed &= RX_RING - 1;
    while (g.rx_read != closed && n < RX_RING) {
        uint32_t vid = *(volatile uint32_t *)&g.used_bd[g.rx_read] & 0x0fff;
        if (!vid) {
            __asm__ volatile("lfence" ::: "memory");
            vid = *(volatile uint32_t *)&g.used_bd[g.rx_read] & 0x0fff;
            if (!vid)
                break;                                 /* DMA write not visible yet; retry on next poll */
        }
        if (vid > RX_NBUF) {
            fail("receive ring returned a bad buffer id %u at index %u", vid, g.rx_read);
            return n;
        }
        g.rx_read = (g.rx_read + 1) & (RX_RING - 1);
        rx_process_rb(g.rb_virt[vid - 1]);
        g.free_bd[g.rx_wr & (RX_RING - 1)] = g.rb_phys[vid - 1] | vid;
        g.rx_wr = (g.rx_wr + 1) & (RX_RING - 1);
        n++;
    }
    if (n)
        rx_doorbell();
    return n;
}

/* read and acknowledge the interrupt cause registers (polling instead of an interrupt handler) */
static uint32_t ack_causes(uint32_t *fh_out)
{
    uint32_t inta = rd(CSR_INT);
    uint32_t fh = rd(CSR_FH_INT_STATUS);
    if (inta == 0xffffffffu) {
        if (fh_out)
            *fh_out = fh;
        return inta;
    }
    if (inta)
        wr(CSR_INT, inta);
    if (fh)
        wr(CSR_FH_INT_STATUS, fh);
    if (fh_out)
        *fh_out = fh;
    return inta;
}

static void dump_error_tables(const char *why)
{
    uint32_t t[10];
    if (g.lmac_err_tbl >= 0x400000 && g.lmac_err_tbl < 0x600000) {
        read_mem(g.lmac_err_tbl, t, 10);
        ilog("%s: lmac error table %08x: valid %08x id %08x hw0 %08x hw1 %08x", why, g.lmac_err_tbl, t[0], t[1],
             t[2], t[3]);
        ilog("%s: lmac blink2 %08x ilink1 %08x ilink2 %08x data1 %08x data2 %08x", why, t[4], t[5], t[6], t[7], t[8]);
    }
    if (g.umac_err_tbl >= 0x400000 && g.umac_err_tbl < 0x2000000) {
        read_mem(g.umac_err_tbl, t, 10);
        ilog("%s: umac error table %08x: valid %08x id %08x blink1 %08x blink2 %08x", why, g.umac_err_tbl, t[0],
             t[1], t[2], t[3]);
        ilog("%s: umac umac_data1 %08x data2 %08x data3 %08x", why, t[5], t[6], t[7]);
    }
}

static void dump_state(const char *why)
{
    ilog("%s: INT %08x MASK %08x FH_INT %08x GP_CNTRL %08x RESET %08x", why, rd(CSR_INT), rd(CSR_INT_MASK),
         rd(CSR_FH_INT_STATUS), rd(CSR_GP_CNTRL), rd(CSR_RESET));
    ilog("%s: HW_IF %08x DRV_GP1 %08x DRV_GP2 %08x closed_rb %u", why, rd(CSR_HW_IF_CONFIG), rd(CSR_UCODE_DRV_GP1),
         rd(CSR_UCODE_DRV_GP2), g.rbs ? g.rbs->closed_rb_num : 0);
    ilog("%s: SB_CPU1 %08x SB_CPU2 %08x UMAC_PC %08x LMAC_PC %08x LOAD_ST %08x", why, prph_r(UMAG_SB_CPU_1_STATUS),
         prph_r(UMAG_SB_CPU_2_STATUS), prph_r(UREG_UMAC_CURRENT_PC), prph_r(UREG_LMAC1_CURRENT_PC),
         prph_r(UREG_UCODE_LOAD_STATUS));
}

static struct iwl_fw fwi;

/* ---- host commands ---- */

/* send a command on queue 0 (the command queue) and wait for the firmware's response.
 * Mirrors iwl_pcie_gen2_enqueue_hcmd: wide header, TB0 = first 20 bytes, TB1 = the rest. */
static int send_cmd(uint8_t grp, uint8_t cmd, const void *data, uint32_t len, uint32_t wait_ms, const char *what)
{
    uint32_t total = 8 + len;
    if (total > CMD_SLOT) {
        ilog("%s: command too big (%u)", what, total);
        return -EINVAL;
    }
    unsigned idx = g.q_wr & (CMDQ_N - 1);
    uint8_t *cb = g.cmdbuf[idx];
    uint16_t seq = (uint16_t)(g.q_wr & 0xff);           /* queue 0: QUEUE_TO_SEQ(0) | INDEX_TO_SEQ(write_ptr) */
    memset(cb, 0, CMD_SLOT);
    cb[0] = cmd;
    cb[1] = grp;
    cb[2] = (uint8_t)seq;
    cb[3] = (uint8_t)(seq >> 8);
    cb[4] = (uint8_t)len;
    cb[5] = (uint8_t)(len >> 8);
    cb[6] = 0;                                         /* reserved */
    int cver = iwl_fw_cmd_ver(&fwi, grp, cmd);
    cb[7] = (cver > 0 && cver != 99) ? (uint8_t)cver : 0; /* version */
    if (len)
        memcpy(cb + 8, data, len);
    uint32_t tb0 = MIN(total, 20u);
    memcpy(g.first_tb + (size_t)idx * 64, cb, tb0);
    struct tfh_tfd *t = &g.tfd[idx];
    memset(t, 0, sizeof *t);
    t->tbs[0].len = (uint16_t)tb0;
    t->tbs[0].addr = g.first_tb_phys + (uint64_t)idx * 64;
    t->num_tbs = 1;
    if (total > 20) {
        t->tbs[1].len = (uint16_t)(total - 20);
        t->tbs[1].addr = g.cmdbuf_phys[idx] + 20;
        t->num_tbs = 2;
    }
    g.pend_seq = seq;
    g.pend_grp = grp;
    g.pend_cmd = cmd;
    g.pend_done = false;
    g.q_wr = (g.q_wr + 1) & 0xff;                      /* 8-bit HBUS_TARG_WRPTR (max_tfd_queue_size = 256) */
    __sync_synchronize();
    wr(HBUS_TARG_WRPTR, g.q_wr);                       /* queue id 0 in bits 16+ */
    ilog("%s: sent group %02x cmd %02x seq %04x, %u bytes, write ptr %u", what, grp, cmd, seq, total, g.q_wr);

    uint64_t t0 = now_ms();
    uint32_t spins = 0;
    while (!g.pend_done) {
        uint32_t fh, inta = ack_causes(&fh);
        if (inta & (INT_SW_ERR | INT_HW_ERR) && inta != 0xffffffffu) {
            ilog("%s: firmware/hardware error interrupt %08x (FH %08x)", what, inta, fh);
            dump_error_tables(what);
            g.running = false;
            g.failed = true;
            strlcpy(g.err, "firmware error", sizeof g.err);
            quiesce();
            g.pend_seq = -1;
            return -EIO;
        }
        rx_drain();
        if (g.failed)
            break;
        if (now_ms() - t0 > wait_ms || ++spins > wait_ms * 10u)
            break;
        wait_us(100);
    }
    g.pend_seq = -1;
    if (!g.pend_done) {
        ilog("%s: no response within %u ms (INT %08x closed_rb %u read %u)", what, wait_ms, rd(CSR_INT),
             g.rbs->closed_rb_num, g.rx_read);
        return -ETIMEDOUT;
    }
    ilog("%s: response %u bytes, first word %08x (after %lu ms)", what, g.pend_len,
         g.pend_len >= 4 ? le32(g.pend_data) : 0, (unsigned long)(now_ms() - t0));
    return 0;
}

/* wait for a notification flag set by handle_pkt */
static bool wait_flag(const bool *flag, uint32_t ms, const char *what)
{
    uint64_t t0 = now_ms();
    while (!*flag) {
        uint32_t fh, inta = ack_causes(&fh);
        if ((inta & (INT_SW_ERR | INT_HW_ERR)) && inta != 0xffffffffu) {
            ilog("%s: firmware/hardware error interrupt %08x (FH %08x)", what, inta, fh);
            dump_error_tables(what);
            g.running = false;
            g.failed = true;
            strlcpy(g.err, "firmware error", sizeof g.err);
            quiesce();
            return false;
        }
        rx_drain();
        if (g.failed || now_ms() - t0 > ms)
            break;
        wait_us(100);
    }
    return *flag;
}

/* ---- the stages ---- */

static int stage_pci(const struct pci_info *e)
{
    struct pci_dev *p = &g.pd;
    *p = e->dev;
    g.dev = p->device;
    g.subdev = e->sub_device;
    g.pci_rev = pci_read8(p, 0x08);
    uint64_t bar = pci_bar(p, 0);
    uint32_t raw0 = pci_read32(p, 0x10);
    ilog("PCI %04x:%04x subsystem %04x:%04x rev %02x at %02x:%02x.%x class %02x%02x%02x", p->vendor, p->device,
         e->sub_vendor, e->sub_device, g.pci_rev, p->bus, p->slot, p->func, p->class_code, p->subclass, p->prog_if);
    ilog("BAR0 raw %08x -> %#lx, size %#lx, PCI command %04x status %04x", raw0, (unsigned long)bar,
         (unsigned long)pci_bar_size(p, 0), pci_read16(p, 0x04), pci_read16(p, 0x06));
    pci_claim(p, "iwlwifi");
    if (!bar || (raw0 & 1)) {
        fail("BAR0 unusable (raw %08x)", raw0);
        return -1;
    }
    pci_enable_dma(p);
    /* polling driver: keep the legacy interrupt line quiet (PCI command bit 10, INTx disable) */
    pci_write16(p, 0x04, (uint16_t)(pci_read16(p, 0x04) | 0x0400));
    int pm = pci_cap(p, 0x01);
    if (pm) {
        uint16_t pmcsr = pci_read16(p, pm + 4);
        ilog("PCI power state D%u", pmcsr & 3);
        if (pmcsr & 3) {
            pci_write16(p, pm + 4, pmcsr & ~3);
            mdelay(20);
        }
    }
    pci_write8(p, 0x41, 0);                            /* PCI_CFG_RETRY_TIMEOUT: the hardware wants it 0 */
    int pcie = pci_cap(p, 0x10);
    if (pcie) {
        uint16_t lc = pci_read16(p, pcie + 0x10);
        ilog("PCIe link control %04x (ASPM bits %u)%s", lc, lc & 3, (lc & 3) ? ", clearing ASPM for stage A" : "");
        if (lc & 3)
            pci_write16(p, pcie + 0x10, lc & ~3);
    }
    uint64_t size = pci_bar_size(p, 0);
    if (size < 0x4000 || size > 0x100000)
        size = 0x4000;
    g.regs = mmio_map(bar, size);
    if (!g.regs) {
        fail("mmio_map(%#lx, %#lx) failed", (unsigned long)bar, (unsigned long)size);
        return -1;
    }
    wr(CSR_UCODE_GP1_CLR, UCODE_SW_BIT_RFKILL);
    ilog("registers mapped at %p", (void *)g.regs);
    note("BAR0 %#lx size %#lx", (unsigned long)bar, (unsigned long)size);
    return 0;
}

static int stage_identify(void)
{
    g.hw_rev = rd(CSR_HW_REV);
    if (g.hw_rev == 0xffffffffu) {
        fail("HW_REV reads all ones: the device does not respond (powered off? BIOS Wi-Fi switch?)");
        return -1;
    }
    ilog("HW_REV %08x (type %03x step/dash %x), HW_IF_CONFIG %08x GP_CNTRL %08x", g.hw_rev,
         (g.hw_rev & 0xfff0) >> 4, g.hw_rev & 0xf, rd(CSR_HW_IF_CONFIG), rd(CSR_GP_CNTRL));
    ilog("radio switch (GP_CNTRL bit 27): %s", rd(CSR_GP_CNTRL) & GP_HW_RF_KILL_SW ? "on" : "OFF (rfkill)");
    note("HW_REV %08x GP_CNTRL %08x", g.hw_rev, rd(CSR_GP_CNTRL));
    return 0;
}

static int stage_prepare(void)
{
    if (prepare_card() < 0) {
        fail("NIC_READY handshake timed out, HW_IF_CONFIG %08x (another OS/ME owns the card?)",
             rd(CSR_HW_IF_CONFIG));
        return -1;
    }
    ilog("NIC_READY ok, HW_IF_CONFIG %08x", rd(CSR_HW_IF_CONFIG));
    if (finish_nic_init() < 0) {
        fail("MAC clock did not start, GP_CNTRL %08x", rd(CSR_GP_CNTRL));
        return -1;
    }
    g.hw_rf_id = rd(CSR_HW_RF_ID);
    ilog("MAC clock ready, GP_CNTRL %08x; RF_ID %08x (type %03x step %x flavor %x dash %x)", rd(CSR_GP_CNTRL),
         g.hw_rf_id, (g.hw_rf_id >> 12) & 0xfff, (g.hw_rf_id >> 8) & 0xf, g.hw_rf_id & 0xf, (g.hw_rf_id >> 4) & 0xf);
    read_mac("early");
    return 0;
}

/* choose and parse the firmware file. Which one: Linux cfg/22000.c + pcie/drv.c say 06F0:0074 is
 * "QuZ" silicon (HW_REV type 0x35) -> iwlwifi-QuZ-a0-hr-b0-77; HW_REV 0x332 (Qu C0) -> Qu-c0; 0x331 -> Qu-b0 */
/* firmware image */
static uint8_t *fwbuf;
static size_t fwlen;

/* Every file name stage A may request. The "hr" set is the AX201 (HR radio); the "jf" set is what Linux
 * uses when a Qu-silicon CNVi carries the Jf radio of a 9560. scripts/fetch-iwlwifi-fw.sh fetches all six
 * (keep the two lists in step; the API number is 77 here, Linux IWL_22000_UCODE_API_MAX). */
#define IWL_QU_API "77"
static const char *const qu_fw_names[6] = {
    "iwlwifi-QuZ-a0-hr-b0-" IWL_QU_API ".ucode", "iwlwifi-Qu-c0-hr-b0-" IWL_QU_API ".ucode",
    "iwlwifi-Qu-b0-hr-b0-" IWL_QU_API ".ucode",
    "iwlwifi-QuZ-a0-jf-b0-" IWL_QU_API ".ucode", "iwlwifi-Qu-c0-jf-b0-" IWL_QU_API ".ucode",
    "iwlwifi-Qu-b0-jf-b0-" IWL_QU_API ".ucode",
};

static const char *const cc_fw_names[1] = {
    "iwlwifi-cc-a0-" IWL_QU_API ".ucode",
};
static const char *const f9000_fw_names[2] = {
    "iwlwifi-9260-th-b0-jf-b0-46.ucode",
    "iwlwifi-9000-pu-b0-jf-b0-46.ucode",
};

static int stage_firmware(void)
{
    const char *const *names = qu_fw_names;
    int order[6];
    int n = 0;

    if (g.fam == FAM_CC) {
        names = cc_fw_names;
        order[0] = 0;
        n = 1;
        ilog("firmware choice: AX200 (Cc), trying %s", names[0]);
    } else if (g.fam == FAM_9000) {
        names = f9000_fw_names;
        /* Discrete 9260 (0x2526/0x271b/0x271c) prefers 9260-th; CNVi 9560/9462 prefers 9000-pu */
        bool is_9260 = (g.dev == 0x2526 || g.dev == 0x271b || g.dev == 0x271c);
        order[0] = is_9260 ? 0 : 1;
        order[1] = is_9260 ? 1 : 0;
        n = 2;
        ilog("firmware choice: Intel 9000 (%04x), first try %s", g.dev, names[order[0]]);
    } else {
        unsigned type = (g.hw_rev & 0xfff0) >> 4;
        unsigned rftype = (g.hw_rf_id >> 12) & 0xfff;      /* CSR_HW_RFID_TYPE: 0x105 = Jf, 0x10a/0x10c = Hr */
        int pref = -1;                                     /* which silicon: 0 QuZ, 1 Qu C0, 2 Qu B0 */
        if (g.hw_rev == 0x351 || type == 0x35)
            pref = 0;
        else if (g.hw_rev == 0x332)
            pref = 1;
        else if (g.hw_rev == 0x331)
            pref = 2;
        int set = rftype == 0x105 ? 1 : 0;                 /* 0 = hr names, 1 = jf names */
        for (int s = 0; s < 2; s++) {                      /* the chosen radio set first, then the other as a last resort */
            int rs = s == 0 ? set : 1 - set;
            if (pref >= 0)
                order[n++] = rs * 3 + pref;
            for (int k = 0; k < 3; k++)
                if (k != pref)
                    order[n++] = rs * 3 + k;
        }
        if (pref < 0)
            ilog("unknown HW_REV %08x: trying every Qu firmware file", g.hw_rev);
        ilog("firmware choice: HW_REV %08x (%s), RF type %03x (%s), first try %s", g.hw_rev,
             pref == 0 ? "QuZ" : pref == 1 ? "Qu C0" : pref == 2 ? "Qu B0" : "unknown", rftype,
             rftype == 0x105 ? "Jf" : rftype == 0x10a || rftype == 0x10c ? "Hr" : "unknown, assuming Hr", names[order[0]]);
    }
    int err = 0, tried = 0;
    for (int i = 0; i < n && !fwbuf; i++) {
        char path[96];
        /* the firmware sits in the lazy payload (/linux/lib/firmware); /lib/firmware is the fallback */
        static const char *const dirs[] = { "/linux/lib/firmware", "/lib/firmware" };
        for (int d = 0; d < 2 && !fwbuf; d++) {
            ksnprintf(path, sizeof path, "%s/%s", dirs[d], names[order[i]]);
            tried++;
            fwbuf = fw_read(path, &fwlen, &err);
            if (!fwbuf)
                ilog("cannot read %s: error %d%s", path, err, err == -ENOENT && d == 1 ? " (not in the image: run scripts/fetch-iwlwifi-fw.sh and rebuild)" : "");
        }
        if (!fwbuf)
            continue;
        strlcpy(g.fwfile, names[order[i]], sizeof g.fwfile);
        ilog("firmware file %s, %lu bytes%s", path, (unsigned long)fwlen, i > 0 ? " (NOT the first choice)" : "");
        note("firmware loaded: %s (%lu bytes)", g.fwfile, (unsigned long)fwlen);
    }
    g.fw_err = err;
    if (!fwbuf) {
        fail("firmware missing: %d paths tried, last error %d (wanted %s)", tried, err, names[order[0]]);
        return -1;
    }
    if (fwlen < 4096) {
        fail("firmware file %s is only %lu bytes (truncated or an LFS pointer)", g.fwfile, (unsigned long)fwlen);
        return -1;
    }
    if (iwl_fw_parse(fwbuf, fwlen, &fwi)) {
        fail("firmware file rejected: %s", fwi.err);
        return -1;
    }
    strlcpy(g.fwver, fwi.have_fw_version ? fwi.version : "?", sizeof g.fwver);
    g.phy_sku = fwi.phy_sku;
    g.fw_alive_notif_ver = iwl_fw_notif_ver(&fwi, 0, CMD_ALIVE);
    ilog("firmware parsed: %s \"%s\" version %s, %d TLVs, %d command versions", g.fwfile, fwi.human, g.fwver,
         fwi.ntlv, fwi.ncmdver);
    ilog("runtime image: %d lmac + %d umac + %d paging sections, %u bytes, ALIVE notif v%d, phy_sku %08x",
         fwi.rt.lmac_cnt, fwi.rt.umac_cnt, fwi.rt.paging_cnt, fwi.rt.total_bytes, g.fw_alive_notif_ver, fwi.phy_sku);
    /* the command versions this firmware speaks, logged now because stage B (scan, association) needs them */
    ilog("cmd versions: SCAN_CFG %d SCAN_REQ_UMAC %d ADD_STA %d ADD_STA_KEY %d TX %d MAC_CTX %d PHY_CTX %d",
         iwl_fw_cmd_ver(&fwi, 1, 0x0c), iwl_fw_cmd_ver(&fwi, 1, 0x0d), iwl_fw_cmd_ver(&fwi, 1, 0x18),
         iwl_fw_cmd_ver(&fwi, 1, 0x17), iwl_fw_cmd_ver(&fwi, 1, 0x1c), iwl_fw_cmd_ver(&fwi, 1, 0x28),
         iwl_fw_cmd_ver(&fwi, 1, 0x08));
    ilog("cmd versions: BINDING %d TIME_EVENT %d TX_ANT %d MCC_UPDATE %d SHARED_MEM %d RX_MPDU(notif) %d",
         iwl_fw_cmd_ver(&fwi, 1, 0x2b), iwl_fw_cmd_ver(&fwi, 1, 0x2c), iwl_fw_cmd_ver(&fwi, 1, 0x98),
         iwl_fw_cmd_ver(&fwi, 0x0c, 0x03), iwl_fw_notif_ver(&fwi, 0x02, 0x00), iwl_fw_notif_ver(&fwi, 0, 0xc1));
    if (fwi.rt.lmac_cnt > 64 || fwi.rt.umac_cnt > 64 || fwi.rt.paging_cnt > 64) {
        fail("firmware has more sections than the context info can hold (%d/%d/%d)", fwi.rt.lmac_cnt,
             fwi.rt.umac_cnt, fwi.rt.paging_cnt);
        return -1;
    }
    if (fwi.rt.separators < 1) {
        fail("runtime image lacks the CPU1/CPU2 separator (%d separators)", fwi.rt.separators);
        return -1;
    }
    return 0;
}

/* iwl_trans_pcie_start_hw for the 22000 family */
static int stage_start_hw(void)
{
    if (prepare_card() < 0) {
        fail("prepare_card failed before start_hw");
        return -1;
    }
    uint32_t hpm = prph_r(HPM_DEBUG);
    ilog("HPM_DEBUG %08x (persistence bit %s)", hpm, hpm & PERSISTENCE_BIT ? "SET" : "clear");
    if (!g.nic_dead && hpm != 0x5a5a5a5a && (hpm & PERSISTENCE_BIT)) {
        uint32_t wprot = prph_r(PREG_PRPH_WPROT_22000);
        if (wprot & PREG_WFPM_ACCESS) {
            fail("cannot clear the persistence bit (WPROT %08x)", wprot);
            return -1;
        }
        prph_w(HPM_DEBUG, hpm & ~PERSISTENCE_BIT);
    }
    if (g.nic_dead) {
        fail("peripheral register access never became ready (GP_CNTRL %08x)", rd(CSR_GP_CNTRL));
        return -1;
    }
    if (sw_reset_retake() < 0) {
        fail("software reset: NIC_READY did not come back");
        return -1;
    }
    /* iwl_pcie_gen2_force_power_gating (integrated 22000 only) */
    if (finish_nic_init() < 0) {
        fail("force power gating: MAC clock did not start");
        return -1;
    }
    prph_setbits(HPM_HIPM_GEN_CFG, 1u << 10);
    udelay(20);
    prph_setbits(HPM_HIPM_GEN_CFG, 3u);
    udelay(20);
    prph_clrbits(HPM_HIPM_GEN_CFG, 1u << 10);
    if (sw_reset_retake() < 0) {
        fail("power gating reset: NIC_READY did not come back");
        return -1;
    }
    /* iwl_pcie_apm_init */
    setbit(CSR_GIO_CHICKEN, GIO_CHICKEN_L1A_NO_L0S_RX);
    setbit(CSR_DBG_HPET_MEM, DBG_HPET_VAL);
    setbit(CSR_HW_IF_CONFIG, HW_IF_HAP_WAKE_L1A);
    setbit(CSR_GIO_REG, GIO_L0S_DISABLED);
    if (finish_nic_init() < 0) {
        fail("apm_init: MAC clock did not start, GP_CNTRL %08x", rd(CSR_GP_CNTRL));
        return -1;
    }
    /* iwl_pcie_conf_msix_hw for the non-MSI-X case: tell the device it is in MSI mode */
    prph_w(UREG_CHICK, UREG_CHICK_MSI_ENABLE);
    wr(CSR_INT_MASK, INT_RF_KILL);
    ilog("start_hw done: GP_CNTRL %08x HW_IF_CONFIG %08x UREG_CHICK %08x", rd(CSR_GP_CNTRL), rd(CSR_HW_IF_CONFIG),
         prph_r(UREG_CHICK));
    if (g.nic_dead) {
        fail("peripheral register access failed during start_hw");
        return -1;
    }
    return 0;
}

static int alloc_rings(void)
{
    if (g.ci) {
        memset(g.ci, 0, PAGE_SIZE);
        memset(g.free_bd, 0, PAGE_SIZE);
        memset(g.used_bd, 0, PAGE_SIZE);
        memset(g.rbs, 0, PAGE_SIZE);
        memset(g.tfd, 0, 2 * PAGE_SIZE);
        memset(g.first_tb, 0, PAGE_SIZE);
        for (int i = 0; i < RX_NBUF; i++)
            memset(g.rb_virt[i], 0, PAGE_SIZE);
        return 0;
    }
    /* pages: firmware sections, RX buffers + 3 table pages, context info, command queue, +16 for 256-TFD data queue */
    int fwpages = 0;
    const struct iwl_fw_img *im = &fwi.rt;
    for (int i = 0; i < im->nsec; i++)
        if (im->sec[i].offset != IWL_SEC_SEP_CPU && im->sec[i].offset != IWL_SEC_SEP_PAGING)
            fwpages += (int)((im->sec[i].len + 4095) / 4096);
    int need = fwpages + RX_NBUF + 3 + 1 + 2 + 1 + CMDQ_N + 32;
    if (pool_fill(need) < 0) {
        fail("out of DMA memory: needed %d pages below 4 GiB, have %d", need, g.pool_n);
        return -1;
    }
    ilog("DMA pool: %d pages (%d firmware, %d rx, rest rings)", g.pool_n, fwpages, RX_NBUF);

    g.ci_phys = pool_take(1);
    g.free_bd_phys = pool_take(1);
    g.used_bd_phys = pool_take(1);
    g.rbs_phys = pool_take(1);
    g.tfd_phys = pool_take(2);
    g.first_tb_phys = pool_take(1);
    if (!g.ci_phys || !g.free_bd_phys || !g.used_bd_phys || !g.rbs_phys || !g.tfd_phys || !g.first_tb_phys) {
        fail("DMA pool is too fragmented for the rings (%d free pages)", pool_free_pages());
        return -1;
    }
    for (int i = 0; i < CMDQ_N; i++) {
        g.cmdbuf_phys[i] = pool_take(1);
        if (!g.cmdbuf_phys[i]) {
            fail("DMA pool ran out while allocating command buffer %d", i);
            return -1;
        }
        g.cmdbuf[i] = P2V(g.cmdbuf_phys[i]);
    }
    g.ci = P2V(g.ci_phys);
    g.free_bd = P2V(g.free_bd_phys);
    g.used_bd = P2V(g.used_bd_phys);
    g.rbs = P2V(g.rbs_phys);
    g.tfd = P2V(g.tfd_phys);
    g.first_tb = P2V(g.first_tb_phys);
    for (int i = 0; i < RX_NBUF; i++) {
        g.rb_phys[i] = pool_take(1);
        if (!g.rb_phys[i]) {
            fail("DMA pool ran out while allocating receive buffer %d", i);
            return -1;
        }
        g.rb_virt[i] = P2V(g.rb_phys[i]);
    }
    ilog("DMA pool after allocation: %d pages held, %d top-ups, %d unused", g.pool_n, g.pool_topups, pool_free_pages());
    return 0;
}

/* section -> contiguous DMA run, address into the context info table */
static uint64_t g_sec_phys[192];
static bool g_sec_allocated;

static int load_sections(void)
{
    const struct iwl_fw_img *im = &fwi.rt;
    int part = 0, idx[3] = { 0, 0, 0 };
    uint64_t *tbl[3] = { g.ci->lmac_img, g.ci->umac_img, g.ci->virtual_img };
    for (int i = 0; i < im->nsec && i < 192; i++) {
        const struct iwl_fw_sec *s = &im->sec[i];
        if (s->offset == IWL_SEC_SEP_CPU || s->offset == IWL_SEC_SEP_PAGING) {
            if (part < 2)
                part++;
            continue;
        }
        if (!s->len)
            continue;
        int pages = (int)((s->len + 4095) / 4096);
        uint64_t ph = g_sec_allocated ? g_sec_phys[i] : pool_take(pages);
        if (!ph) {
            fail("no contiguous DMA run of %d pages for firmware section %d", pages, i);
            return -1;
        }
        g_sec_phys[i] = ph;
        if (fwbuf && s->data)
            memcpy(P2V(ph), s->data, s->len);
        tbl[part][idx[part]++] = ph;
    }
    g_sec_allocated = true;
    ilog("firmware copied to DMA memory: %d lmac, %d umac, %d paging sections", idx[0], idx[1], idx[2]);
    return 0;
}

static int stage_start_fw(void)
{
    /* iwl_trans_pcie_gen2_start_fw */
    if (prepare_card() < 0) {
        fail("prepare_card failed before start_fw");
        return -1;
    }
    wr(CSR_INT_MASK, INT_RF_KILL);
    wr(CSR_INT, 0xffffffffu);
    disable_interrupts();
    ilog("rfkill: radio switch %s", rd(CSR_GP_CNTRL) & GP_HW_RF_KILL_SW ? "on" : "OFF (running anyway, as Linux does for the unified image)");
    wr(CSR_UCODE_GP1_CLR, UCODE_SW_BIT_RFKILL);
    wr(CSR_UCODE_GP1_CLR, UCODE_GP1_CMD_BLOCKED);
    wr(CSR_INT, 0xffffffffu);

    /* iwl_pcie_gen2_nic_init: apm_init (gen2), nic_config, rx init, command queue, shadow regs */
    setbit(CSR_GIO_CHICKEN, GIO_CHICKEN_L1A_NO_L0S_RX);
    setbit(CSR_DBG_HPET_MEM, DBG_HPET_VAL);
    setbit(CSR_HW_IF_CONFIG, HW_IF_HAP_WAKE_L1A);
    setbit(CSR_GIO_REG, GIO_L0S_DISABLED);
    if (finish_nic_init() < 0) {
        fail("gen2 apm_init: MAC clock did not start, GP_CNTRL %08x", rd(CSR_GP_CNTRL));
        return -1;
    }
    /* iwl_mvm_nic_config: MAC step/dash from HW_REV, radio type/step/dash from the firmware's PHY_SKU */
    {
        uint32_t phy = g.phy_sku, v = g.hw_rev & HW_IF_MSK_MAC_STEP_DASH;
        v |= (phy & 3) << 10;                           /* radio type */
        v |= ((phy >> 2) & 3) << 14;                    /* radio step */
        v |= ((phy >> 4) & 3) << 12;                    /* radio dash */
        uint32_t mask = HW_IF_MSK_MAC_STEP_DASH | HW_IF_MSK_PHY_TYPE | HW_IF_MSK_PHY_STEP | HW_IF_MSK_PHY_DASH |
                        HW_IF_BIT_RADIO_SI | HW_IF_BIT_MAC_SI;
        wr(CSR_HW_IF_CONFIG, (rd(CSR_HW_IF_CONFIG) & ~mask) | v);
        ilog("nic_config: HW_IF_CONFIG now %08x (radio type %u step %u dash %u)", rd(CSR_HW_IF_CONFIG), phy & 3,
             (phy >> 2) & 3, (phy >> 4) & 3);
    }
    wr8(CSR_INT_COALESCING, 0x40);      /* IWL_HOST_INT_TIMEOUT_DEF, a byte write like Linux's iwl_write8 */

    step("allocate rings and firmware memory");
    if (alloc_rings() < 0)
        return -1;
    g.q_wr = 0;
    g.rx_read = 0;
    g.pend_seq = -1;
    wr(CSR_MAC_SHADOW_CTRL, rd(CSR_MAC_SHADOW_CTRL) | 0x800fffffu);

    step("build context info");
    struct ctxt_info *ci = g.ci;
    ci->mac_id = (uint16_t)g.hw_rev;
    ci->version = 0;
    ci->size = (uint16_t)(sizeof *ci / 4);
    /* control: long TFD format (0x100), RBD ring size exponent in bits 4..7, RB size code in bits 9..12 */
    ci->control_flags = 0x100u | (8u << 4) | (4u << 9);        /* 256 RBDs (2^8), 4K buffers */
    ci->free_rbd_addr = g.free_bd_phys;
    ci->used_rbd_addr = g.used_bd_phys;
    ci->status_wr_ptr = g.rbs_phys;
    ci->cmd_queue_addr = g.tfd_phys;
    ci->cmd_queue_size = 2;                                    /* TFD_QUEUE_CB_SIZE(32) = ilog2(32) - 3 */
    if (load_sections() < 0)
        return -1;
    ilog("context info %p (phys %#lx, %lu bytes): rbd ring 2^8, cmd queue %lx size code %u, mac_id %04x",
         (void *)ci, (unsigned long)g.ci_phys, (unsigned long)sizeof *ci, (unsigned long)ci->cmd_queue_addr,
         ci->cmd_queue_size, ci->mac_id);

    /* enable only ALIVE and FH_RX causes, then kick the firmware's self load */
    wr(CSR_INT_MASK, INT_ALIVE | INT_FH_RX);
    __sync_synchronize();
    step("kick firmware load (CTXT_INFO_BA, CPU_INIT_RUN)");
    wr(CSR_CTXT_INFO_BA, (uint32_t)g.ci_phys);
    wr(CSR_CTXT_INFO_BA + 4, (uint32_t)(g.ci_phys >> 32));
    /* iwl_pcie_set_ltr, integrated 22000 */
    prph_w(HPM_MAC_LTR_CSR, 0xf);
    prph_w(HPM_UMAC_LTR, 0x88fa88fau);
    if (!prph_w(UREG_CPU_INIT_RUN, 1)) {
        fail("could not start the firmware CPUs (UREG_CPU_INIT_RUN write)");
        return -1;
    }
    ilog("firmware CPUs released, CTXT_INFO_BA %08x%08x", rd(CSR_CTXT_INFO_BA + 4), rd(CSR_CTXT_INFO_BA));
    return 0;
}

static int stage_alive(void)
{
    uint64_t t0 = now_ms();
    uint32_t last_inta = 0;
    while (!g.alive_ntf) {
        uint32_t fh, inta = ack_causes(&fh);
        if (inta != 0xffffffffu && inta) {
            if (inta != last_inta)
                ilog("interrupt cause %08x FH %08x after %lu ms", inta, fh, (unsigned long)(now_ms() - t0));
            last_inta = inta;
        }
        if (inta == 0xffffffffu) {
            fail("device vanished while waiting for ALIVE (registers read all ones)");
            return -1;
        }
        if (inta & (INT_SW_ERR | INT_HW_ERR)) {
            fail("error interrupt %08x (FH %08x) before ALIVE", inta, fh);
            dump_state("pre-alive error");
            return -1;
        }
        if ((inta & INT_ALIVE) && !g.rx_armed) {
            g.alive_irq = true;
            rx_arm();
        }
        rx_drain();
        if (g.failed)
            return -1;
        if (now_ms() - t0 > 2500) {
            fail("no ALIVE after 2500 ms (alive interrupt %s)", g.alive_irq ? "seen, notification missing" : "never seen");
            dump_state("alive timeout");
            return -1;
        }
        wait_us(200);
    }
    ilog("ALIVE after %lu ms", (unsigned long)(now_ms() - t0));
    if (g.alive_status != ALIVE_STATUS_OK) {
        fail("firmware reports status %04x instead of %04x", g.alive_status, ALIVE_STATUS_OK);
        dump_error_tables("bad alive");
        return -1;
    }
    wr(CSR_INT_MASK, INT_INI_SET);
    return 0;
}

static int stage_init_cmds(void)
{
    /* mvm/fw.c iwl_run_unified_mvm_ucode: INIT_EXTENDED_CFG(NVM), NVM_ACCESS_COMPLETE, wait INIT_COMPLETE */
    uint32_t flags = INIT_FLAG_NVM;
    int r = send_cmd(GRP_SYSTEM, CMD_INIT_EXT_CFG, &flags, 4, 2000, "INIT_EXTENDED_CFG");
    if (r) {
        fail("INIT_EXTENDED_CFG_CMD got no response (%d)", r);
        return -1;
    }
    uint32_t zero = 0;
    r = send_cmd(GRP_NVM, CMD_NVM_ACCESS_COMPLETE, &zero, 4, 2000, "NVM_ACCESS_COMPLETE");
    if (r) {
        fail("NVM_ACCESS_COMPLETE got no response (%d)", r);
        return -1;
    }
    /* PHY_CONFIGURATION_CMD is skipped for unified images without tx_with_siso_diversity (as Linux does) */
    if (!wait_flag(&g.init_complete, 3000, "INIT_COMPLETE")) {
        fail("no INIT_COMPLETE notification within 3000 ms");
        dump_state("init timeout");
        return -1;
    }
    return 0;
}

static void stage_extras(void)
{
    /* NVM_GET_INFO: takes struct iwl_nvm_get_info { __le32 reserved; } (4 bytes) */
    uint32_t nvm_req = 0;
    if (send_cmd(GRP_NVM, CMD_NVM_GET_INFO, &nvm_req, sizeof nvm_req, 2000, "NVM_GET_INFO") == 0 && g.pend_len >= 8) {
        const uint8_t *d = g.pend_data;
        ilog("NVM info: %u bytes; flags %08x nvm_version %u board_type %u n_hw_addrs %u", g.pend_len, le32(d),
             le16(d + 4), d[6], d[7]);
        if (g.pend_len >= 20) {
            g.tx_chains = le32(d + 12);
            g.rx_chains = le32(d + 16);
            ilog("NVM info: mac_sku_flags %08x tx_chains %08x rx_chains %08x", le32(d + 8), g.tx_chains, g.rx_chains);
        }
    }
    /* SHARED_MEM_CFG_CMD (GRP_SYSTEM 0x02, cmd 0x00) */
    send_cmd(GRP_SYSTEM, 0x00, NULL, 0, 1000, "SHARED_MEM_CFG");
    /* TX_ANT_CONFIGURATION_CMD (GRP_LEGACY 0x01, cmd 0x98) */
    uint32_t tx_ant = g.tx_chains ? g.tx_chains : 3;
    send_cmd(1, 0x98, &tx_ant, sizeof tx_ant, 1000, "TX_ANT_CFG");
    /* SCAN_CFG_CMD (GRP_LEGACY 0x01, cmd 0x0c, v5) */
    struct iwl_scan_config_v5 scfg;
    memset(&scfg, 0, sizeof scfg);
    scfg.tx_chains = g.tx_chains ? g.tx_chains : 3;
    scfg.rx_chains = g.rx_chains ? g.rx_chains : 3;
    send_cmd(1, 0x0c, &scfg, sizeof scfg, 1000, "SCAN_CFG");
    read_mac("running");
}

void iwl_probe(const struct pci_info *e)
{
    const struct iwl_idtab *tab = iwl_lookup(e->dev.vendor, e->dev.device);
    static const struct iwl_idtab unlisted_qu = { 0, FAM_QU, "AX201" };
    if (!tab && e->dev.vendor == 0x8086 && e->dev.class_code == 0x02 && e->dev.subclass == 0x80) {
        tab = &unlisted_qu;
    }
    g.seen = true;
    g.vendor = e->dev.vendor;
    g.dev = e->dev.device;
    g.sub_vendor = e->sub_vendor;
    g.subdev = e->sub_device;
    g.pci_rev = e->rev;
    g.pd = e->dev;
    g.matched_by = tab ? ((tab == &unlisted_qu) ? "class 0280 fallback" : "device id") : "unknown";
    g.name = tab ? tab->name : "unknown";
    g.fam = tab ? tab->fam : 0xff;
    ksnprintf(g.step, sizeof g.step, "0 start");
    step("match the PCI id");
    ilog("PCI function %02x:%02x.%x %04x:%04x sub %04x:%04x class %02x%02x%02x rev %02x%s", e->dev.bus, e->dev.slot,
         e->dev.func, e->dev.vendor, e->dev.device, e->sub_vendor, e->sub_device, e->dev.class_code,
         e->dev.subclass, e->dev.prog_if, e->rev, e->via_ecam ? " (found through ECAM)" : "");
    if (!tab) {
        pci_claim(&e->dev, "iwlwifi-unmatched");
        fail("id %04x:%04x not in the iwlwifi table (%u ids), taken by class 0280 only", e->dev.vendor, e->dev.device,
             (unsigned)IWL_NIDS);
        return;
    }
    note("%04x:%04x = %s (family %d), by %s", e->dev.vendor, e->dev.device, tab->name, tab->fam, g.matched_by);
    step("driver enabled");
    if (cmdline_has("noiwl")) {
        g.disabled = true;
        note("NOT RUN: boot option noiwl specified");
        g.sr[g.nsr - 1].res = 2;
        ilog("AX201 present, driver disabled by noiwl boot option");
        return;
    }
    ilog("Intel Wi-Fi %04x:%04x (%s), Monis iwlwifi stage A", e->dev.vendor, e->dev.device, g.name);
    step("chip family supported (Qu/AX201, Cc/AX200, 9000/9260/9560)");
    if (g.fam != FAM_QU && g.fam != FAM_CC && g.fam != FAM_9000) {
        ilog("this chip family needs context info gen3 (AX210/BE200); leaving it alone");
        pci_claim(&e->dev, "iwlwifi");
        fail("family %d (%s) recognised (needs Gen3 context info)", g.fam, g.name);
        boot_warn("Wi-Fi: Intel %s (%04x:%04x) recognised, Gen3 driver planned for V2", g.name, e->dev.vendor,
                  e->dev.device);
        return;
    }
    g.pend_seq = -1;

    step("PCI setup and register mapping");
    if (stage_pci(e) < 0) goto out;
    step("identify (HW_REV)");
    if (stage_identify() < 0) goto out;
    step("prepare card (NIC_READY) and MAC clock");
    if (stage_prepare() < 0) goto out;
    step("select and parse firmware file");
    if (stage_firmware() < 0) goto out;
    step("start hardware (reset, power gating, APM)");
    if (stage_start_hw() < 0) goto out;
    step("start firmware (nic init, rings, context info)");
    if (stage_start_fw() < 0) goto out;
    step("wait for ALIVE");
    if (stage_alive() < 0) goto out;
    step("init commands (INIT_EXTENDED_CFG, NVM_ACCESS_COMPLETE, INIT_COMPLETE)");
    if (stage_init_cmds() < 0) goto out;
    g.running = true;
    step("extra commands (NVM_GET_INFO, ECHO)");
    stage_extras();
    step("firmware running");
    g.sr[g.nsr - 1].res = 1;
    boot_ok("Wi-Fi: Intel %s, firmware %s running, MAC %02x:%02x:%02x:%02x:%02x:%02x", g.name, g.fwver,
            g.mac[0], g.mac[1], g.mac[2], g.mac[3], g.mac[4], g.mac[5]);
    return;
out:
    if (fwbuf) {
        kfree(fwbuf);
        fwbuf = NULL;
    }
    dump_error_tables("failure");
    quiesce();
    ilog("device stopped after the failure; stage A gives up, boot continues");
}

bool iwl_match(uint16_t vendor, uint16_t device)
{
    return iwl_lookup(vendor, device) != NULL;
}

/* an Intel function that is either in the id table (any class) or an unlisted Intel network controller
 * of class 0280: the second kind only gets a diagnostic, never a driver run */
bool iwl_candidate(const struct pci_info *e)
{
    if (e->dev.vendor != 0x8086)
        return false;
    if (iwl_lookup(e->dev.vendor, e->dev.device))
        return true;
    return e->dev.class_code == 0x02 && e->dev.subclass == 0x80;
}

/* The photographable report: what PCI saw, which table entry matched, and each driver step with its
 * result. Short lines (<= 100 columns) so one photo of the screen holds all of it. */
void iwl_diag_lines(void (*out)(const char *line))
{
    char l[200];
    if (!g.seen) {
        out("IWL: no Intel Wi-Fi function was handed to the driver");
        return;
    }
    ksnprintf(l, sizeof l, "IWL: %04x:%04x sub %04x:%04x rev %02x at %02x:%02x.%x class %02x%02x%02x", g.vendor, g.dev,
              g.sub_vendor, g.subdev, g.pci_rev, g.pd.bus, g.pd.slot, g.pd.func, g.pd.class_code, g.pd.subclass,
              g.pd.prog_if);
    out(l);
    ksnprintf(l, sizeof l, "IWL: chip %s, matched by %s, driver %s", g.name ? g.name : "?", g.matched_by ? g.matched_by : "?",
              g.disabled ? "DISABLED (boot option noiwl specified)" : "enabled");
    out(l);
    for (int i = 0; i < g.nsr; i++) {
        ksnprintf(l, sizeof l, "IWL step %d %s: %s%s%s", i + 1, g.sr[i].name,
                  g.sr[i].res == 2 ? "SKIPPED" : g.sr[i].res > 0 ? "ok" : g.sr[i].res < 0 ? "FAILED" : "not finished",
                  g.sr[i].info[0] ? ", " : "",
                  g.sr[i].info);
        out(l);
    }
    ksnprintf(l, sizeof l, "IWL result: %s", g.running ? "firmware running" : g.err[0] ? g.err : g.disabled ? "not started (disabled by noiwl)" : "stopped");
    out(l);
    if (g.hw_rev || g.hw_rf_id) {
        ksnprintf(l, sizeof l, "IWL: HW_REV %08x RF_ID %08x firmware %s (read error %d)", g.hw_rev, g.hw_rf_id,
                  g.fwfile[0] ? g.fwfile : "none", g.fw_err);
        out(l);
    }
}

bool iwl_seen(void) { return g.seen; }
bool iwl_running(void) { return g.running; }

/* Function level reset (or D3hot then D0 when the function has no FLR). After a firmware error the AX201 can stay
 * wedged: "MAC access never became ready" on every try, and the soft reset through CSR_RESET never brings it back
 * (the 2026-12-12 Tulpar run lost its Wi-Fi for good that way). A function reset does. PCI config space is lost
 * across the reset, so BAR0, the command register and the setup from stage_pci are redone. */
static bool hard_reset(void)
{
    struct pci_dev *p = &g.pd;
    int pcie = pci_cap(p, 0x10), pm = pci_cap(p, 0x01);
    bool flr = pcie && (pci_read32(p, (uint8_t)(pcie + 4)) & (1u << 28));
    if (!flr && !pm) {
        ilog("AX201: no function reset and no power management capability, cannot hard reset");
        return false;
    }
    uint32_t bar0 = pci_read32(p, 0x10), bar1 = pci_read32(p, 0x14);
    uint16_t cmd = pci_read16(p, 0x04);
    uint8_t cls = pci_read8(p, 0x0c);
    g.hard_resets++;
    ilog("AX201: hard reset #%d (%s)", g.hard_resets, flr ? "function level reset" : "D3hot then D0");
    pci_write16(p, 0x04, (uint16_t)(cmd & ~0x0006));          /* memory space and bus master off */
    mdelay(10);
    if (flr) {
        for (int i = 0; i < 100 && (pci_read16(p, (uint8_t)(pcie + 0x0a)) & 0x20); i++)
            mdelay(1);                                        /* transactions pending */
        pci_write16(p, (uint8_t)(pcie + 8), (uint16_t)(pci_read16(p, (uint8_t)(pcie + 8)) | 0x8000));
        mdelay(100);                                          /* the PCIe spec gives the function 100 ms */
    } else {
        uint16_t pmcsr = pci_read16(p, (uint8_t)(pm + 4));
        pci_write16(p, (uint8_t)(pm + 4), (uint16_t)((pmcsr & ~3) | 3));
        mdelay(10);
        pci_write16(p, (uint8_t)(pm + 4), (uint16_t)(pmcsr & ~3));
        mdelay(20);
    }
    for (int i = 0; i < 200 && pci_read16(p, 0x00) == 0xffff; i++)
        mdelay(5);
    if (pci_read16(p, 0x00) != 0x8086) {
        ilog("AX201: the function does not answer after the reset");
        return false;
    }
    pci_write32(p, 0x10, bar0);
    pci_write32(p, 0x14, bar1);
    pci_write8(p, 0x0c, cls);
    pci_enable_dma(p);
    pci_write16(p, 0x04, (uint16_t)(pci_read16(p, 0x04) | 0x0400));     /* INTx off, this driver polls */
    pci_write8(p, 0x41, 0);
    if (pcie) {
        uint16_t lc = pci_read16(p, (uint8_t)(pcie + 0x10));
        if (lc & 3)
            pci_write16(p, (uint8_t)(pcie + 0x10), (uint16_t)(lc & ~3));
    }
    uint32_t rev = rd(CSR_HW_REV);
    ilog("AX201: hard reset done, HW_REV %08x GP_CNTRL %08x", rev, rd(CSR_GP_CNTRL));
    return rev != 0xffffffffu;
}

static void restart_state_reset(void)
{
    g.running = false;
    g.failed = false;
    g.err[0] = 0;
    g.nic_dead = false;
    g.alive_ntf = false;
    g.init_complete = false;
    g.alive_irq = false;
    g.rx_armed = false;
    g.rx_read = 0;
    g.rx_wr = 0;
    g.rx_wr_actual = 0;
    g.q_wr = 0;
    g.pend_seq = -1;
    g.scanning = false;
    g.ctx_added = false;
    g.sta_added = false;
    g.txq_ready = false;
    g.is_assoc = false;
    g.cur_ch = 0;
}

static int restart_sequence(void)
{
    restart_state_reset();
    /* stage_prepare (NIC_READY + INIT_DONE + MAC clock) comes first, as at boot: quiesce() cleared INIT_DONE, and
     * without the MAC clock the very first peripheral register read in stage_start_hw can never be granted
     * ("MAC access request timed out", GP_CNTRL 08040008). Every restart failed that way on Tulpar, which looked
     * like a wedged card; the hard reset did not help for the same reason. */
    return stage_prepare() < 0 || stage_start_hw() < 0 || stage_start_fw() < 0 || stage_alive() < 0 ||
                   stage_init_cmds() < 0 ? -EIO : 0;
}

static int iwl_restart_fw(void)
{
    if (!g.seen || g.disabled || !fwbuf)
        return -ENODEV;
    uint64_t now = timer_ticks();
    if (now < g.restart_after)
        return -EIO;                    /* a recent restart failed: do not spend the timer tick on another one yet */
    ilog("AX201: soft-restarting firmware...");
    quiesce();
    int rc = restart_sequence();
    if (rc < 0) {
        /* the soft restart did not bring it back: reset the whole PCI function and try once more */
        quiesce();
        if (hard_reset())
            rc = restart_sequence();
        if (rc < 0)
            quiesce();
    }
    if (rc < 0) {
        g.restart_fails++;
        uint64_t wait = 2000ull << (g.restart_fails > 4 ? 4 : g.restart_fails);       /* 4 s, 8 s, 16 s, 32 s */
        g.restart_after = timer_ticks() + wait;
        ilog("AX201: restart failed (%d in a row), next try in %lu ms", g.restart_fails, (unsigned long)wait);
        return -EIO;
    }
    g.restart_fails = 0;
    g.restart_after = 0;
    g.running = true;
    stage_extras();
    ilog("AX201: firmware restart complete");
    return 0;
}

void iwl_poll(void)
{
    if (!g.running)
        return;
    uint64_t now = timer_ticks();
    if (now - g.last_poll < 5)
        return;
    g.last_poll = now;
    if (g.scanning && now - g.scan_start >= 8000) {
        struct { uint32_t uid; } ab = { 1 };
        send_cmd(1, 0x0e, &ab, sizeof ab, 1000, "SCAN_ABORT_UMAC");
        g.scanning = false;
        ilog("AX201: scan timed out at 8000 ms, %d networks discovered", g.nbss);
    }
    uint32_t inta = ack_causes(NULL);
    if (inta & (INT_SW_ERR | INT_HW_ERR)) {
        if (inta != 0xffffffffu) {
            ilog("error interrupt %08x while running", inta);
            ilog("TX state at the error: wr %u rd %u (%u in flight), %u completions seen, %u frames dropped", g.tx_wr,
                 g.tx_rd, (g.tx_wr - g.tx_rd) & 0xffu, g.tx_done, g.tx_full);
            dump_error_tables("running");
        }
        g.running = false;
        g.failed = true;
        strlcpy(g.err, "firmware error after start", sizeof g.err);
        quiesce();
        return;
    }
    rx_drain();
}

const char *iwl_diag(void)
{
    static char d[96];
    if (!g.seen)
        return "wifi: no Intel Wi-Fi";
    if (g.disabled)
        return "AX201 present, driver disabled by noiwl";
    ksnprintf(d, sizeof d, "wifi: Intel %s step %s: %s", g.name ? g.name : "AX201", g.step,
              g.err[0] ? g.err : "ok");
    return d;
}

const uint8_t *iwl_mac(void) { return g.mac; }
bool iwl_scan_done(void) { return g.scan_done; }

int iwl_start_scan(void)
{
    if (!g.running && iwl_restart_fw() != 0)
        return -ENETDOWN;
    if (g.scanning && timer_ticks() - g.scan_start < 5000)
        return 0;
    if (!g.ctx_added && iwl_tune_channel(1, NULL) != 0)
        return -EIO;
    static struct iwl_scan_req_umac_v15 req;
    memset(&req, 0, sizeof req);
    req.uid = 1;
    req.ooc_priority = 2; /* IWL_SCAN_PRIORITY_EXT_6 */
    req.gen_flags = (1u << 1) | (1u << 6) | (1u << 7) | (1u << 11); /* PASS_ALL | USE_ALL_RX_CHAINS | ADAPTIVE_DWELL | FORCE_PASSIVE */
    req.active_dwell[0] = 20;
    req.active_dwell[1] = 20;
    req.adwell_default_2g = 10;
    req.adwell_default_5g = 10;
    req.adwell_default_social_chn = 10;
    req.adwell_max_budget = 300;
    req.scan_priority = 6; /* IWL_SCAN_PRIORITY_EXT_6 */
    req.passive_dwell[0] = 110;
    req.passive_dwell[1] = 110;

    static const uint8_t ch5[] = { 36, 40, 44, 48, 149, 153, 157, 161, 165 };
    uint8_t nch = 0;
    for (uint8_t ch = 1; ch <= 11; ch++) {
        req.chan_cfg[nch].flags = 0;
        req.chan_cfg[nch].channel_num = ch;
        req.chan_cfg[nch].psd_20 = 1; /* v2.band = PHY_BAND_24 (1) for SCAN_REQ_UMAC v15 (< 17) */
        req.chan_cfg[nch].iter_count = 1;
        nch++;
    }
    for (size_t i = 0; i < ARRAY_SIZE(ch5); i++) {
        req.chan_cfg[nch].flags = 0;
        req.chan_cfg[nch].channel_num = ch5[i];
        req.chan_cfg[nch].psd_20 = 0; /* v2.band = PHY_BAND_5 (0) for SCAN_REQ_UMAC v15 (< 17) */
        req.chan_cfg[nch].iter_count = 1;
        nch++;
    }
    req.chan_count = nch;
    req.schedule[0].iter_count = 1;

    /* Probe Request template: 24-byte 802.11 header + 2.4GHz rates + 5GHz rates */
    uint8_t *b = req.preq.buf;
    b[0] = 0x40; b[1] = 0x00; /* Probe Request */
    memset(b + 4, 0xff, 6);   /* DA = broadcast */
    memcpy(b + 10, g.mac, 6); /* SA = our MAC */
    memset(b + 16, 0xff, 6);  /* BSSID = broadcast */
    req.preq.mac_header.offset = 0;
    req.preq.mac_header.len = 24;

    static const uint8_t r2g[12] = { 0x00, 0x00, 0x01, 0x08, 0x82, 0x84, 0x8b, 0x96, 0x0c, 0x12, 0x18, 0x24 };
    static const uint8_t r5g[12] = { 0x00, 0x00, 0x01, 0x08, 0x8c, 0x12, 0x98, 0x24, 0xb0, 0x48, 0x60, 0x6c };
    memcpy(b + 24, r2g, 12);
    req.preq.band_data[0].offset = 24;
    req.preq.band_data[0].len = 12;
    memcpy(b + 36, r5g, 12);
    req.preq.band_data[1].offset = 36;
    req.preq.band_data[1].len = 12;
    req.preq.common_data.offset = 48;
    req.preq.common_data.len = 0;

    g.nbss = 0;
    g.scanning = true;
    g.scan_done = false;
    g.scan_start = timer_ticks();
    int rc = send_cmd(1, 0x0d, &req, sizeof req, 3000, "SCAN_REQ_UMAC");
    if (rc != 0)
        g.scanning = false;
    return rc;
}

/* Stage B.2/B.3: PHY/MAC/Binding/STA contexts, Gen2 TX queue, and raw 802.11 TX */
struct iwl_phy_ctx_cmd_v4 {
    uint32_t id_and_color, action;
    uint32_t channel; uint8_t band, width, ctrl_pos, res_ch;
    uint32_t lmac_id, rxchain_info, dsp_cfg_flags, reserved;
} PACKED;

struct iwl_mac_ctx_cmd_v5 {
    uint32_t id_and_color, action, mac_type, tsf_id;
    uint8_t  node_addr[6]; uint16_t res1;
    uint8_t  bssid_addr[6]; uint16_t res2;
    uint32_t cck_rates, ofdm_rates, protection_flags, cck_short_preamble, short_slot, filter_flags;
    uint32_t qos_flags;
    struct { uint16_t cw_min, cw_max; uint8_t aifsn, fifos_mask; uint16_t edca_txop; } PACKED ac[5];
    /* iwl_mac_data_sta (44 bytes) + 4B union tail from iwl_mac_data_p2p_sta = 148 bytes total */
    uint32_t is_assoc, dtim_time;
    uint64_t dtim_tsf;
    uint32_t bi, res_sta, dtim_interval, data_policy, listen_interval, assoc_id, assoc_beacon_arrive_time;
    uint32_t union_pad;
} PACKED;
_Static_assert(sizeof(struct iwl_mac_ctx_cmd_v5) == 148, "mac ctx cmd v5 layout");

struct iwl_binding_cmd_v2 {
    uint32_t id_and_color, action;
    uint32_t macs[3];
    uint32_t phy, lmac_id;
} PACKED;

struct iwl_add_sta_cmd_v12 {
    uint8_t  add_modify, awake_acs;
    uint16_t tid_disable_tx;
    uint32_t mac_id_n_color;
    uint8_t  addr[6]; uint16_t res2;
    uint8_t  sta_id, modify_mask; uint16_t res3;
    uint32_t station_flags, station_flags_msk;
    uint8_t  add_ba_tid, rem_ba_tid; uint16_t add_ba_ssn, sleep_tx_count;
    uint8_t  sleep_state_flags, station_type;
    uint16_t assoc_id, beamform_flags;
    uint32_t tfd_queue_msk;
    uint16_t rx_ba_window;
    uint8_t  sp_length, uapsd_acs;
} PACKED;

struct iwl_scd_qcfg_add_cmd {
    uint32_t operation;
    uint32_t sta_mask;
    uint8_t  tid, res[3];
    uint32_t flags, cb_size;
    uint64_t bc_dram_addr, tfdq_dram_addr;
} PACKED;

struct iwl_session_prot_cmd {
    uint32_t id_and_color, action, conf_id, duration_tu, repetition_count, interval;
} PACKED;

struct iwl_rlc_config_cmd {
    uint32_t phy_id;
    uint32_t rx_chain_info, rlc_reserved;
    uint32_t chain_a_sad_mode, chain_b_sad_mode, mac_id, sad_reserved;
    uint8_t  flags, reserved[3];
} PACKED;
_Static_assert(sizeof(struct iwl_rlc_config_cmd) == 32, "rlc config cmd layout");

struct iwl_tx_cmd_gen2_hdr {
    uint16_t len, offload_assist;
    uint32_t flags;
    uint32_t pn_low; uint16_t pn_high, aux_info;
    uint32_t rate_n_flags;
} PACKED;

struct iwl_mac_power_cmd {
    uint32_t id_and_color;
    uint16_t flags, keep_alive_seconds;
    uint32_t rx_data_timeout, tx_data_timeout;
    uint32_t rx_data_timeout_uapsd, tx_data_timeout_uapsd;
    uint8_t  lprx_rssi_threshold, skip_dtim_periods;
    uint16_t snooze_interval, snooze_window;
    uint8_t  snooze_step, qndp_tid, uapsd_ac_flags, uapsd_max_sp;
    uint8_t  heavy_tx_thld_packets, heavy_rx_thld_packets;
    uint8_t  heavy_tx_thld_percentage, heavy_rx_thld_percentage;
    uint8_t  limited_ps_threshold, reserved;
} PACKED;
_Static_assert(sizeof(struct iwl_mac_power_cmd) == 40, "mac power cmd layout");

static int iwl_ensure_txq(void)
{
    if (g.txq_ready)
        return 0;
#ifndef IWL_MOCK
    if (!g.tx_tfd) {
        uint64_t tfd_p = pool_take(16); /* 256 TFDs * 256B = 64 KiB (16 contiguous pages) */
        if (tfd_p) {
            g.tx_qsize = 256;
        } else {
            tfd_p = dma_alloc_page();
            g.tx_qsize = 16;
        }
        uint64_t bc_p = dma_alloc_page();
        if (!tfd_p || !bc_p)
            return -ENOMEM;
        g.tx_tfd_phys = tfd_p;
        g.tx_tfd = P2V(tfd_p);
        g.tx_bc_phys = bc_p;
        g.tx_bc = P2V(bc_p);
        for (int i = 0; i < TX_BUFS; i++) {
            uint64_t p = dma_alloc_page();
            if (!p)
                return -ENOMEM;
            g.tx_buf_phys[i] = p;
            g.tx_buf[i] = P2V(p);
        }
    }
    memset(g.tx_tfd, 0, (size_t)g.tx_qsize * 256);
    memset(g.tx_bc, 0, 4096);
#else
    g.tx_qsize = 256;
#endif
    struct iwl_scd_qcfg_add_cmd qcfg;
    memset(&qcfg, 0, sizeof qcfg);
    qcfg.operation = 0; /* IWL_SCD_QUEUE_ADD */
    qcfg.sta_mask = 1u << 0;
    qcfg.tid = 15;      /* IWL_MGMT_TID (non-QoS mgmt + data) */
    qcfg.cb_size = (g.tx_qsize == 256) ? 5 : 1; /* TFD_QUEUE_CB_SIZE(256)=5, TFD_QUEUE_CB_SIZE(16)=1 */
    qcfg.bc_dram_addr = g.tx_bc_phys;
    qcfg.tfdq_dram_addr = g.tx_tfd_phys;
    int rc = send_cmd(0x05, 0x17, &qcfg, sizeof qcfg, 1000, "SCD_QUEUE_CFG");
    if (rc != 0)
        return rc;
    uint16_t qid = g.pend_len >= 2 ? le16(g.pend_data) : 1;
    uint16_t qflags = g.pend_len >= 4 ? le16(g.pend_data + 2) : 0;
    uint16_t qwr = g.pend_len >= 6 ? le16(g.pend_data + 4) : 0;
    g.txq_id = qid;
    g.tx_wr = qwr & 0xffu;
    g.tx_rd = g.tx_wr;
    g.txq_ready = true;
    ilog("AX201: allocated Gen2 TX queue %u (qsize=%u len=%u flags=%04x wr=%u)", g.txq_id, g.tx_qsize, g.pend_len, qflags, g.tx_wr);
    return 0;
}

static int iwl_tune_channel_once(uint8_t ch, const uint8_t *bssid)
{
    if (!g.running && iwl_restart_fw() != 0) {
        ilog("tune(ch %u): firmware not running (%s)", ch, g.err[0] ? g.err : "stopped");
        return -ENETDOWN;
    }
    if (g.scanning) {
        struct { uint32_t uid; } ab = { 1 };
        send_cmd(1, 0x0e, &ab, sizeof ab, 1000, "SCAN_ABORT_UMAC");
        uint64_t t0 = timer_ticks();
        while (g.scanning && timer_ticks() - t0 < 500) {
            rx_drain();
            mdelay(5);
        }
        if (g.scanning) {
            ilog("tune(ch %u): SCAN_COMPLETE_UMAC did not arrive within 500 ms after abort", ch);
            g.scanning = false;
        }
    }
    if (g.ctx_added && g.is_assoc)
        iwl_set_assoc(bssid, 0);

    uint32_t act = g.ctx_added ? 2 : 1; /* MODIFY : ADD */
    if (!g.ctx_added || g.cur_ch != ch) {
        struct iwl_phy_ctx_cmd_v4 phy;
        memset(&phy, 0, sizeof phy);
        phy.action = act;
        phy.channel = ch;
        phy.band = (ch <= 14) ? 1 : 0; /* PHY_BAND_24 = 1, PHY_BAND_5 = 0 */
        phy.lmac_id = 0;
        if (send_cmd(1, 0x08, &phy, sizeof phy, 2000, "PHY_CTX") != 0) {
            ilog("tune(ch %u): PHY_CTX failed (act=%u band=%u)", ch, act, phy.band);
            return -EIO;
        }

        struct iwl_rlc_config_cmd rlc;
        memset(&rlc, 0, sizeof rlc);
        rlc.phy_id = 0;
        rlc.rx_chain_info = (0x3u << 1) | (2u << 10) | (2u << 12); /* valid A|B, idle=2, active=2 */
        if (send_cmd(0x05, 0x08, &rlc, sizeof rlc, 1000, "RLC_CONFIG") != 0) {
            ilog("tune(ch %u): RLC_CONFIG failed", ch);
            return -EIO;
        }
        g.cur_ch = ch;
    }

    struct iwl_mac_ctx_cmd_v5 mac;
    memset(&mac, 0, sizeof mac);
    mac.action = act;
    mac.mac_type = 5; /* FW_MAC_TYPE_BSS_STA */
    memcpy(mac.node_addr, g.mac, 6);
    if (bssid)
        memcpy(mac.bssid_addr, bssid, 6);
    mac.cck_rates = 0x0f;
    mac.ofdm_rates = 0xff;
    mac.filter_flags = 0x46; /* MAC_FILTER_IN_BEACON (0x40) | ACCEPT_GRP (0x04) | CONTROL_AND_MGMT (0x02) */
    mac.bi = 100;
    mac.dtim_interval = 100;
    mac.listen_interval = 1;
    mac.data_policy = (1u << 3); /* COEX_HIGH_PRIORITY_ENABLE */
    for (int i = 0; i < 4; i++) {
        mac.ac[i].cw_min = 15;
        mac.ac[i].cw_max = 1023;
        mac.ac[i].aifsn = 2;
        mac.ac[i].fifos_mask = (uint8_t)(1u << i);
    }
    if (send_cmd(1, 0x28, &mac, sizeof mac, 1000, "MAC_CTX") != 0) {
        ilog("tune(ch %u): MAC_CTX failed (act=%u)", ch, act);
        return -EIO;
    }
    g.is_assoc = false;

    if (!g.ctx_added) {
        struct iwl_binding_cmd_v2 bind;
        memset(&bind, 0, sizeof bind);
        bind.action = 1; /* ADD */
        bind.macs[0] = 0;
        bind.macs[1] = bind.macs[2] = 0xffffffffu;
        bind.phy = 0;
        if (send_cmd(1, 0x2b, &bind, sizeof bind, 1000, "BINDING_CTX") != 0) {
            ilog("tune(ch %u): BINDING_CTX failed", ch);
            return -EIO;
        }
        g.ctx_added = true;

        /* Disable MAC power management (CAM mode) and set 25s keep-alive NDP period */
        struct iwl_mac_power_cmd pwr;
        memset(&pwr, 0, sizeof pwr);
        pwr.id_and_color = 0;
        pwr.flags = 0; /* PM disabled: Continuously Aware Mode */
        pwr.keep_alive_seconds = 25;
        send_cmd(1, 0xa9, &pwr, sizeof pwr, 1000, "MAC_PM_POWER");
    }

    if (bssid) {
        static uint8_t sta_bssid[6];
        if (!g.sta_added || memcmp(sta_bssid, bssid, 6) != 0) {
            if (g.sta_added && memcmp(sta_bssid, bssid, 6) != 0) {
                /* REMOVE_STA (group 1, cmd 0x19) before adding a different BSSID at sta_id 0 */
                struct { uint8_t sta_id, rsvd[3]; } PACKED rm = { 0, { 0, 0, 0 } };
                send_cmd(1, 0x19, &rm, sizeof rm, 500, "REMOVE_STA");
                g.sta_added = false;
            }
            struct iwl_add_sta_cmd_v12 sta;
            memset(&sta, 0, sizeof sta);
            sta.add_modify = g.sta_added ? 1 : 0;
            sta.tid_disable_tx = 0;
            memcpy(sta.addr, bssid, 6);
            sta.sta_id = 0;
            sta.station_type = 0; /* IWL_STA_LINK */
            if (send_cmd(1, 0x18, &sta, sizeof sta, 1000, "ADD_STA") != 0)
                return -EIO;
            g.sta_added = true;
            memcpy(sta_bssid, bssid, 6);
        }
        if (iwl_ensure_txq() != 0)
            return -EIO;

        struct iwl_session_prot_cmd sp;
        memset(&sp, 0, sizeof sp);
        sp.id_and_color = 0; /* MAC 0, color 0 */
        sp.action = 1;       /* FW_CTXT_ACTION_ADD */
        sp.conf_id = 0;      /* SESSION_PROTECT_CONF_ASSOC */
        sp.duration_tu = 4000;
        send_cmd(0x03, 0x05, &sp, sizeof sp, 1000, "SESSION_PROT");
    }
    return 0;
}

int iwl_tune_channel(uint8_t ch, const uint8_t *bssid)
{
    int rc = iwl_tune_channel_once(ch, bssid);
    if (rc != 0 && iwl_restart_fw() == 0)
        rc = iwl_tune_channel_once(ch, bssid);
    return rc;
}

int iwl_set_assoc(const uint8_t *bssid, uint16_t aid)
{
    if (!g.running)
        return -ENETDOWN;
    struct iwl_mac_ctx_cmd_v5 mac;
    memset(&mac, 0, sizeof mac);
    mac.action = 2; /* MODIFY */
    mac.mac_type = 5;
    memcpy(mac.node_addr, g.mac, 6);
    if (bssid)
        memcpy(mac.bssid_addr, bssid, 6);
    mac.cck_rates = 0x0f;
    mac.ofdm_rates = 0xff;
    mac.filter_flags = 0x46;
    mac.is_assoc = aid ? 1 : 0;
    mac.bi = 100;
    mac.dtim_interval = 100;
    mac.listen_interval = 1;
    mac.assoc_id = aid;
    mac.data_policy = (1u << 3); /* COEX_HIGH_PRIORITY_ENABLE */
    if (aid && g.last_gp2) {
        mac.dtim_tsf = g.last_tsf + 100ULL * 1024ULL;
        mac.dtim_time = g.last_gp2 + 100u * 1024u;
        mac.assoc_beacon_arrive_time = g.last_gp2;
    }
    for (int i = 0; i < 4; i++) {
        mac.ac[i].cw_min = 15;
        mac.ac[i].cw_max = 1023;
        mac.ac[i].aifsn = 2;
        mac.ac[i].fifos_mask = (uint8_t)(1u << i);
    }
    int rc = send_cmd(1, 0x28, &mac, sizeof mac, 1000, "MAC_CTX_ASSOC");
    if (rc == 0) {
        g.is_assoc = (aid != 0);
        struct iwl_mac_power_cmd pwr;
        memset(&pwr, 0, sizeof pwr);
        pwr.id_and_color = 0;
        pwr.flags = 0; /* PM disabled: Continuously Aware Mode */
        pwr.keep_alive_seconds = 25;
        send_cmd(1, 0xa9, &pwr, sizeof pwr, 1000, "MAC_PM_POWER");
    }
    return rc;
}

int iwl_tx_frame(const void *mpdu, size_t len)
{
    if (!g.running || !g.txq_ready)
        return -ENETDOWN;
    if (len > 3800)
        return -EMSGSIZE;
    unsigned qmask = (g.tx_qsize ? g.tx_qsize : 16u) - 1u;
    /* Every frame owns one bounce buffer until the firmware reports it sent (TX_CMD response). Reusing a buffer
     * that is still queued makes the card read a half-overwritten TX command, and the firmware asserts (the
     * 2026-12-12 Tulpar runs: ADVANCED_SYSASSERT 0x4216 within seconds of the first burst of TCP traffic, the
     * link and the radio dead from then on). So when all of them are in flight the frame is dropped, and TCP
     * resends it. Buffers whose response never came (flushed by the firmware) are given up after 300 ms. */
    unsigned limit = qmask < TX_BUFS - 1 ? qmask : TX_BUFS - 1;
    uint64_t nowt = timer_ticks();
    unsigned inflight = (g.tx_wr - g.tx_rd) & 0xffu;
    while (inflight >= limit && nowt - g.tx_ts[g.tx_rd % TX_BUFS] > 300) {
        g.tx_rd = (g.tx_rd + 1) & 0xffu;
        inflight--;
    }
    if (inflight >= limit) {
        g.tx_full++;
        if (g.tx_full == 1 || (g.tx_full & 255) == 0)
            ilog("TX ring full (%u in flight, limit %u): %u frames dropped so far, %u completions seen", inflight, limit,
                 g.tx_full, g.tx_done);
        return -ENOSPC;
    }
    unsigned idx = g.tx_wr & qmask;
    unsigned bidx = g.tx_wr % TX_BUFS;
    g.tx_ts[bidx] = nowt;
    uint8_t *buf = g.tx_buf[bidx];
    buf[0] = 0x1c; /* TX_CMD */
    buf[1] = 0x00; /* legacy group 0 */
    buf[2] = (uint8_t)idx;
    buf[3] = (uint8_t)g.txq_id;
    struct iwl_tx_cmd_gen2_hdr *tx = (struct iwl_tx_cmd_gen2_hdr *)(buf + 4);
    memset(tx, 0, sizeof *tx);
    tx->len = (uint16_t)len;
    tx->flags = (1u << 0) | (1u << 1) | (1u << 2); /* CMD_RATE | ENCRYPT_DIS | HIGH_PRI */
    tx->rate_n_flags = 0x00004100u;                /* 6 Mbps legacy OFDM (v2 rate=0) on Ant A */
    memcpy(buf + 4 + sizeof *tx, mpdu, len);

    /* Gen2 TFD: TB0 = 20B (4B cmd_hdr + 16B tx_cmd_gen2), TB1 = 4B rate_n_flags + 802.11 hdr, TB2 = payload */
    struct tfh_tfd *t = &g.tx_tfd[idx];
    memset(t, 0, sizeof *t);
    t->tbs[0].len = 20;
    t->tbs[0].addr = g.tx_buf_phys[bidx];
    t->tbs[1].addr = g.tx_buf_phys[bidx] + 20;
    if (len > 24) {
        t->num_tbs = 3;
        t->tbs[1].len = 4 + 24;
        t->tbs[2].len = (uint16_t)(len - 24);
        t->tbs[2].addr = g.tx_buf_phys[bidx] + 48;
    } else {
        t->num_tbs = 2;
        t->tbs[1].len = (uint16_t)(4 + len);
    }
    uint16_t bc = (uint16_t)((len + 3u) / 4u);
    uint16_t *bc_tbl = (uint16_t *)g.tx_bc;
    if (g.tx_qsize == 256) {
        bc_tbl[idx] = bc;
        if (idx < 64)
            bc_tbl[256 + idx] = bc;
    } else {
        for (unsigned k = idx; k < 320; k += 16)
            bc_tbl[k] = bc;
    }
    g.tx_wr = (g.tx_wr + 1) & 0xffu; /* 8-bit HBUS_TARG_WRPTR (max_tfd_queue_size = 256) */
    __asm__ volatile("" ::: "memory");
    wr(HBUS_TARG_WRPTR, ((uint32_t)g.txq_id << 16) | g.tx_wr);

    static int tx_log_cnt;
    if (++tx_log_cnt <= 4) {
        const uint8_t *m = (const uint8_t *)mpdu;
        ilog("TX_FRAME #%d: q=%u idx=%u->%u len=%zu bc=%u fc=%02x%02x", tx_log_cnt, g.txq_id, idx, g.tx_wr, len,
             bc, len >= 2 ? m[1] : 0, len >= 1 ? m[0] : 0);
    }
    return 0;
}

int iwl_ctl(int op, void *arg, size_t count)
{
    if (!g.seen || g.disabled)
        return -ENODEV;
    rx_drain();
    if (op == WIFI_STATUS) {
        struct wifi_status *s = arg;
        memset(s, 0, sizeof *s);
        if (g.scanning && timer_ticks() - g.scan_start >= 5000) {
            g.scanning = false;
        }
        s->state = g.running ? (g.connected ? WIFI_S_CONNECTED : g.scanning ? WIFI_S_SCANNING : WIFI_S_IDLE) : WIFI_S_NONE;
        ksnprintf(s->chip, sizeof s->chip, "Intel %s", g.name ? g.name : "AX201");
        if (g.running) {
            if (g.connected && g.connected_ssid[0]) {
                strlcpy(s->ssid, g.connected_ssid, sizeof s->ssid);
                s->rssi = 90;
                s->rate_kbps = 866000;
                ksnprintf(s->message, sizeof s->message, "Connected to %s", g.connected_ssid);
            } else if (g.scanning) {
                ksnprintf(s->message, sizeof s->message, "Scanning for Wi-Fi networks...");
            } else if (g.nbss > 0) {
                ksnprintf(s->message, sizeof s->message, "Ready (%d networks found)", g.nbss);
            } else if (g.mac_ok) {
                ksnprintf(s->message, sizeof s->message, "Intel AX201 Stage B ready (MAC %02x:%02x:%02x:%02x:%02x:%02x)",
                          g.mac[0], g.mac[1], g.mac[2], g.mac[3], g.mac[4], g.mac[5]);
            } else {
                ksnprintf(s->message, sizeof s->message, "Intel AX201 Stage B ready (firmware running)");
            }
        } else if (g.failed) {
            ksnprintf(s->message, sizeof s->message, "Failed at step %s: %s", g.step, g.err[0] ? g.err : "error");
        } else if (g.seen) {
            ksnprintf(s->message, sizeof s->message, "Stopped at step %s", g.step);
        } else {
            ksnprintf(s->message, sizeof s->message, "No Intel Wi-Fi card detected");
        }
        s->rssi = g.running ? 100 : 0;
        ksnprintf(s->counters, sizeof s->counters,
                  "AX201: %s%s%s\n"
                  "hw rev %08x, rf id %08x, pci %04x:%04x rev %02x\n"
                  "firmware %s, version %s\n"
                  "MAC %02x:%02x:%02x:%02x:%02x:%02x%s\n"
                  "rx packets %u, late notifications %u\n",
                  g.step, g.failed ? ", FAILED: " : "", g.failed ? g.err : "", g.hw_rev, g.hw_rf_id, 0x8086, g.dev,
                  g.pci_rev, g.fwfile[0] ? g.fwfile : "(none)", g.fwver[0] ? g.fwver : "(none)", g.mac[0], g.mac[1],
                  g.mac[2], g.mac[3], g.mac[4], g.mac[5], g.mac_ok ? "" : " (not read)", g.n_rx_pkts, g.n_rx_late);
        return 0;
    }
    if (op == WIFI_SCAN) {
        if (!g.running)
            return -ENETDOWN;
        return iwl_start_scan();
    }
    if (op == WIFI_RESULTS) {
        struct wifi_bss *out = arg;
        size_t n = 0;
        for (int i = 0; i < g.nbss && n < count; i++, n++) {
            out[n] = g.bsses[i];
        }
        return (int)n;
    }
    if (op == WIFI_CONNECT) {
        return -ENOSYS;
    }
    if (op == WIFI_DISCONNECT) {
        g.connected = false;
        g.connected_ssid[0] = 0;
        ilog("AX201: disconnected");
        return 0;
    }
    return -ENOSYS;
}
