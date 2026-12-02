/* Intel LPSS DesignWare I2C controller + HID-over-I2C (i2c-hid v1.0) touchpad driver (WP-301).
 * Targets the Monster Tulpar T5 V19.2 ("UNIW0001" on Intel Comet Lake LPSS I2C 8086:06E8)
 * as well as Synaptics, Elan, ALPS, PixArt and Goodix I2C-HID touchpads across Skylake..Raptor Lake. */
#include "drivers.h"
#include "pci.h"
#include "gui.h"
#include "arch.h"
#include "lib.h"
#include "fs.h"
#include "hw.h"

/* DesignWare APB I2C register offsets */
#define DW_IC_CON                0x00
#define DW_IC_TAR                0x04
#define DW_IC_DATA_CMD           0x10
#define DW_IC_SS_SCL_HCNT        0x14
#define DW_IC_SS_SCL_LCNT        0x18
#define DW_IC_FS_SCL_HCNT        0x1C
#define DW_IC_FS_SCL_LCNT        0x20
#define DW_IC_INTR_STAT          0x2C
#define DW_IC_INTR_MASK          0x30
#define DW_IC_RAW_INTR_STAT      0x34
#define DW_IC_RX_TL              0x38
#define DW_IC_TX_TL              0x3C
#define DW_IC_CLR_INTR           0x40
#define DW_IC_CLR_TX_ABRT        0x54
#define DW_IC_ENABLE             0x6C
#define DW_IC_STATUS             0x70
#define DW_IC_TXFLR              0x74
#define DW_IC_RXFLR              0x78
#define DW_IC_SDA_HOLD           0x7C
#define DW_IC_TX_ABRT_SOURCE     0x80
#define DW_IC_ENABLE_STATUS      0x9C
#define DW_IC_COMP_PARAM_1       0xF4
#define DW_IC_COMP_TYPE          0xFC

/* Intel LPSS private register block (inside the same 4 KiB BAR0 window) */
#define LPSS_PRIV_OFFSET         0x200
#define LPSS_PRV_RESETS          0x204
#define LPSS_RESETS_FUNC         0x03
#define LPSS_RESETS_IDMA         0x04

/* DW_IC_CON bits */
#define DW_IC_CON_MASTER         (1u << 0)
#define DW_IC_CON_SPEED_STD      (1u << 1)
#define DW_IC_CON_SPEED_FAST     (2u << 1)
#define DW_IC_CON_RESTART_EN     (1u << 5)
#define DW_IC_CON_SLAVE_DISABLE  (1u << 6)

/* DW_IC_DATA_CMD bits */
#define DW_IC_CMD_READ           (1u << 8)
#define DW_IC_CMD_STOP           (1u << 9)
#define DW_IC_CMD_RESTART        (1u << 10)

/* DW_IC_STATUS bits */
#define DW_IC_STATUS_ACTIVITY    (1u << 0)
#define DW_IC_STATUS_TFNF        (1u << 1)
#define DW_IC_STATUS_TFE         (1u << 2)
#define DW_IC_STATUS_RFNE        (1u << 3)

/*DW_IC_RAW_INTR_STAT bits */
#define DW_IC_INTR_TX_ABRT       (1u << 6)

struct i2c_hid_desc {
    uint16_t wHIDDescLength;
    uint16_t bcdVersion;
    uint16_t wReportDescLength;
    uint16_t wReportDescRegister;
    uint16_t wInputRegister;
    uint16_t wMaxInputLength;
    uint16_t wOutputRegister;
    uint16_t wMaxOutputLength;
    uint16_t wCommandRegister;
    uint16_t wDataRegister;
    uint16_t wVendorID;
    uint16_t wProductID;
    uint16_t wVersionID;
    uint32_t reserved;
} PACKED;

struct lpss_i2c {
    struct pci_dev dev;
    volatile uint8_t *mmio;
    bool active;
    uint8_t slave_addr;
    uint16_t desc_reg;
    struct i2c_hid_desc desc;
    /* Touchpad tracking state */
    bool finger_down;
    int last_x, last_y;
    int max_x, max_y;
    uint8_t pt_report_id;
    uint8_t mouse_report_id;
    uint64_t packets_ok;
    uint64_t polls;
};

#define MAX_LPSS_I2C 8
static struct lpss_i2c ctrls[MAX_LPSS_I2C];
static int nctrls;
static int active_tp = -1;

/* Intel LPSS I2C PCI device IDs (Skylake, Kaby Lake, Coffee Lake, Comet Lake, Ice Lake, Tiger Lake, Alder/Raptor Lake) */
static const uint16_t lpss_i2c_ids[] = {
    /* Comet Lake-H (Monster Tulpar T5 V19.2: 06E8..06EB) */
    0x06E8, 0x06E9, 0x06EA, 0x06EB,
    /* Comet Lake-LP */
    0x02E8, 0x02E9, 0x02EA, 0x02EB, 0x02C5, 0x02C6,
    /* Cannon Lake / Coffee Lake-H / WHL */
    0xA368, 0xA369, 0xA36A, 0xA36B, 0x9DE8, 0x9DE9, 0x9DEA, 0x9DEB, 0x9DC5, 0x9DC6,
    /* Sunrise Point (Skylake / Kaby Lake) */
    0x9D60, 0x9D61, 0x9D62, 0x9D63, 0x9D64, 0x9D65,
    0xA160, 0xA161, 0xA162, 0xA163,
    /* Ice Lake */
    0x34E8, 0x34E9, 0x34EA, 0x34EB, 0x34C5, 0x34C6,
    /* Tiger Lake */
    0xA0E8, 0xA0E9, 0xA0EA, 0xA0EB, 0xA0C5, 0xA0C6,
    0x43E8, 0x43E9, 0x43EA, 0x43EB, 0x43AD, 0x43AE,
    /* Alder Lake / Raptor Lake */
    0x51E8, 0x51E9, 0x51EA, 0x51EB, 0x51C5, 0x51C6,
    0x7A4C, 0x7A4D, 0x7A4E, 0x7A4F, 0x7A7C, 0x7A7D, 0x7A7E, 0x7A7F,
    /* Apollo / Gemini / Jasper / Elkhart Lake */
    0x5AAC, 0x5AAD, 0x5AAE, 0x5AAF, 0x5AB0, 0x5AB1, 0x5AB2, 0x5AB3,
    0x31AC, 0x31AD, 0x31AE, 0x31AF, 0x31B0, 0x31B1, 0x31B2, 0x31B3,
    0x4DE8, 0x4DE9, 0x4DEA, 0x4DEB, 0x4DC5, 0x4DC6,
    0
};

static bool is_lpss_i2c_id(uint16_t vendor, uint16_t device)
{
    if (vendor != 0x8086)
        return false;
    for (int i = 0; lpss_i2c_ids[i]; i++)
        if (lpss_i2c_ids[i] == device)
            return true;
    return false;
}

static inline uint32_t dw_read(struct lpss_i2c *c, uint32_t reg)
{
    return *(volatile uint32_t *)(c->mmio + reg);
}

static inline void dw_write(struct lpss_i2c *c, uint32_t reg, uint32_t val)
{
    *(volatile uint32_t *)(c->mmio + reg) = val;
}

/* Put PCI function into D0 power state if firmware left it in D3hot */
static void pci_set_d0(const struct pci_dev *d)
{
    if (!(pci_read16(d, 0x06) & (1u << 4)))
        return;
    uint8_t pos = pci_read8(d, 0x34);
    for (int hop = 0; hop < 32 && pos >= 0x40; hop++) {
        uint8_t id = pci_read8(d, pos);
        if (id == 0x01) { /* PCI Power Management */
            uint16_t pmcsr = pci_read16(d, (uint8_t)(pos + 4));
            if ((pmcsr & 3u) != 0) {
                pci_write16(d, (uint8_t)(pos + 4), (uint16_t)(pmcsr & ~3u));
                udelay(10000);
            }
            return;
        }
        pos = pci_read8(d, (uint8_t)(pos + 1));
    }
}

static bool dw_enable(struct lpss_i2c *c, bool en)
{
    uint32_t want = en ? 1u : 0u;
    dw_write(c, DW_IC_ENABLE, want);
    for (int i = 0; i < 1000; i++) {
        if ((dw_read(c, DW_IC_ENABLE_STATUS) & 1u) == want)
            return true;
        udelay(10);
    }
    return false;
}

static bool dw_init_controller(struct lpss_i2c *c)
{
    /* Deassert Intel LPSS functional & IDMA resets */
    dw_write(c, LPSS_PRV_RESETS, 0);
    udelay(100);
    dw_write(c, LPSS_PRV_RESETS, LPSS_RESETS_FUNC | LPSS_RESETS_IDMA);
    udelay(100);

    uint32_t comp = dw_read(c, DW_IC_COMP_TYPE);
    if (comp == 0xFFFFFFFFu || comp == 0)
        return false;

    dw_enable(c, false);
    /* Configure 400 kHz Fast Mode for a 120-133 MHz LPSS clock */
    dw_write(c, DW_IC_SS_SCL_HCNT, 520);
    dw_write(c, DW_IC_SS_SCL_LCNT, 600);
    dw_write(c, DW_IC_FS_SCL_HCNT, 110);
    dw_write(c, DW_IC_FS_SCL_LCNT, 190);
    dw_write(c, DW_IC_SDA_HOLD, 28);
    dw_write(c, DW_IC_TX_TL, 0);
    dw_write(c, DW_IC_RX_TL, 0);
    dw_write(c, DW_IC_INTR_MASK, 0);
    (void)dw_read(c, DW_IC_CLR_INTR);
    dw_write(c, DW_IC_CON, DW_IC_CON_MASTER | DW_IC_CON_SPEED_FAST | DW_IC_CON_RESTART_EN | DW_IC_CON_SLAVE_DISABLE);
    return true;
}

static void dw_set_target(struct lpss_i2c *c, uint8_t addr)
{
    if (c->slave_addr == addr && (dw_read(c, DW_IC_ENABLE_STATUS) & 1u))
        return;
    dw_enable(c, false);
    dw_write(c, DW_IC_TAR, addr & 0x7Fu);
    dw_enable(c, true);
    c->slave_addr = addr;
}

static bool dw_check_abort(struct lpss_i2c *c)
{
    if (dw_read(c, DW_IC_RAW_INTR_STAT) & DW_IC_INTR_TX_ABRT) {
        (void)dw_read(c, DW_IC_CLR_TX_ABRT);
        return true;
    }
    return false;
}

/* Write `wlen` command bytes, then (optionally) repeated-start and read `rlen` bytes. */
static bool dw_xfer(struct lpss_i2c *c, uint8_t addr, const uint8_t *wbuf, size_t wlen, uint8_t *rbuf, size_t rlen)
{
    dw_set_target(c, addr);
    (void)dw_read(c, DW_IC_CLR_INTR);
    (void)dw_read(c, DW_IC_CLR_TX_ABRT);
    while (dw_read(c, DW_IC_STATUS) & DW_IC_STATUS_RFNE)
        (void)dw_read(c, DW_IC_DATA_CMD);

    for (size_t i = 0; i < wlen; i++) {
        int spins = 20000;
        while (!(dw_read(c, DW_IC_STATUS) & DW_IC_STATUS_TFNF) && --spins > 0) {
            if (dw_check_abort(c))
                return false;
            io_wait();
        }
        if (spins <= 0 || dw_check_abort(c))
            return false;
        uint32_t cmd = wbuf[i];
        if (i == wlen - 1 && rlen == 0)
            cmd |= DW_IC_CMD_STOP;
        dw_write(c, DW_IC_DATA_CMD, cmd);
    }

    size_t rx_sent = 0, rx_got = 0;
    int guard = 80000;
    while ((rx_sent < rlen || rx_got < rlen) && --guard > 0) {
        if (dw_check_abort(c))
            return false;
        uint32_t st = dw_read(c, DW_IC_STATUS);
        if (rx_sent < rlen && (st & DW_IC_STATUS_TFNF) && (rx_sent - rx_got) < 8) {
            uint32_t cmd = DW_IC_CMD_READ;
            if (rx_sent == 0 && wlen > 0)
                cmd |= DW_IC_CMD_RESTART;
            if (rx_sent == rlen - 1)
                cmd |= DW_IC_CMD_STOP;
            dw_write(c, DW_IC_DATA_CMD, cmd);
            rx_sent++;
        }
        if (rx_got < rlen && (st & DW_IC_STATUS_RFNE)) {
            rbuf[rx_got++] = (uint8_t)(dw_read(c, DW_IC_DATA_CMD) & 0xFFu);
        }
    }
    if (rx_got < rlen)
        return false;

    for (int i = 0; i < 5000; i++) {
        if (dw_check_abort(c))
            return false;
        uint32_t st = dw_read(c, DW_IC_STATUS);
        if ((st & DW_IC_STATUS_TFE) && !(st & DW_IC_STATUS_ACTIVITY))
            return true;
        io_wait();
    }
    return !dw_check_abort(c);
}

static bool i2c_hid_cmd(struct lpss_i2c *c, uint16_t opcode)
{
    uint8_t buf[4];
    buf[0] = (uint8_t)(c->desc.wCommandRegister & 0xFF);
    buf[1] = (uint8_t)(c->desc.wCommandRegister >> 8);
    buf[2] = (uint8_t)(opcode & 0xFF);
    buf[3] = (uint8_t)(opcode >> 8);
    return dw_xfer(c, c->slave_addr, buf, 4, NULL, 0);
}

static bool probe_touchpad(struct lpss_i2c *c)
{
    static const uint8_t addrs[] = { 0x2C, 0x15, 0x20, 0x10, 0x38, 0x40, 0x4C, 0 };
    static const uint16_t dregs[] = { 0x0001, 0x0020, 0 };

    for (int a = 0; addrs[a]; a++) {
        for (int r = 0; dregs[r]; r++) {
            uint8_t reg[2] = { (uint8_t)(dregs[r] & 0xFF), (uint8_t)(dregs[r] >> 8) };
            struct i2c_hid_desc d;
            memset(&d, 0, sizeof d);
            if (!dw_xfer(c, addrs[a], reg, 2, (uint8_t *)&d, sizeof d))
                continue;
            if (d.wHIDDescLength != 0x001E || d.bcdVersion != 0x0100 ||
                d.wMaxInputLength < 4 || d.wMaxInputLength > 128)
                continue;

            c->slave_addr = addrs[a];
            c->desc_reg = dregs[r];
            c->desc = d;
            c->max_x = 3200;
            c->max_y = 2000;
            c->mouse_report_id = 1;
            c->pt_report_id = 4;

            /* Power ON (0x0800) and RESET (0x0100) per Microsoft HID-over-I2C v1.0 */
            i2c_hid_cmd(c, 0x0800);
            udelay(5000);
            i2c_hid_cmd(c, 0x0100);
            udelay(15000);

            /* Drain the 2-byte reset response (0x0000) if ready */
            uint8_t rst[2];
            (void)dw_xfer(c, c->slave_addr, NULL, 0, rst, 2);
            c->active = true;
            return true;
        }
    }
    return false;
}

static void i2c_hid_publish(void)
{
    char buf[1024];
    int w = ksnprintf(buf, sizeof buf, "lpss_i2c_controllers: %d\n", nctrls);
    for (int i = 0; i < nctrls; i++) {
        struct lpss_i2c *c = &ctrls[i];
        w += ksnprintf(buf + w, sizeof buf - (size_t)w,
                       "i2c%d: pci %02x:%02x.%x %04x:%04x status=%s",
                       i, c->dev.bus, c->dev.slot, c->dev.func, c->dev.vendor, c->dev.device,
                       c->active ? "touchpad-active" : (c->mmio ? "controller-ready" : "no-bar"));
        if (c->active) {
            w += ksnprintf(buf + w, sizeof buf - (size_t)w,
                           " addr=0x%02x hid_vid=%04x hid_pid=%04x max_in=%u packets=%lu",
                           c->slave_addr, c->desc.wVendorID, c->desc.wProductID,
                           c->desc.wMaxInputLength, (unsigned long)c->packets_ok);
        }
        w += ksnprintf(buf + w, sizeof buf - (size_t)w, "\n");
    }
    vfs_write_file("/proc/touchpad", buf, (size_t)w);
}

void i2c_hid_init(void)
{
    pci_scan();
    int total = pci_count();
    for (int i = 0; i < total && nctrls < MAX_LPSS_I2C; i++) {
        const struct pci_info *info = pci_info_at(i);
        if (!info)
            continue;
        bool match = is_lpss_i2c_id(info->dev.vendor, info->dev.device) ||
                     (info->dev.vendor == 0x8086 && info->dev.class_code == 0x0C && info->dev.subclass == 0x80);
        if (!match)
            continue;

        struct lpss_i2c *c = &ctrls[nctrls++];
        memset(c, 0, sizeof *c);
        c->dev = info->dev;
        pci_set_d0(&c->dev);
        pci_enable_dma(&c->dev);
        uint64_t bar0 = pci_bar(&c->dev, 0);
        if (!bar0 || (bar0 & 1))
            continue;
        c->mmio = mmio_map(bar0, 4096);
        if (!c->mmio)
            continue;
        pci_claim(&c->dev, "lpss-i2c");
        if (!dw_init_controller(c))
            continue;
        if (probe_touchpad(c)) {
            pci_claim(&c->dev, "i2c-hid");
            if (active_tp < 0)
                active_tp = nctrls - 1;
            boot_ok("Touchpad: I2C-HID %04x:%04x at I2C 0x%02x on PCI %02x:%02x.%x",
                    c->desc.wVendorID, c->desc.wProductID, c->slave_addr,
                    c->dev.bus, c->dev.slot, c->dev.func);
        }
    }
    i2c_hid_publish();
}

void i2c_hid_poll(void)
{
    if (active_tp < 0 || !mouse_touchpad_enabled())
        return;
    struct lpss_i2c *c = &ctrls[active_tp];
    if (!c->active || !c->mmio)
        return;
    /* Poll at ~250 Hz (every 4 ticks) so empty I2C reads never slow the 1 kHz tick */
    if ((++c->polls & 3u) != 0)
        return;

    uint16_t max_len = c->desc.wMaxInputLength;
    if (max_len > 32)
        max_len = 32;
    uint8_t pkt[32];
    memset(pkt, 0, sizeof pkt);
    if (!dw_xfer(c, c->slave_addr, NULL, 0, pkt, max_len))
        return;

    uint16_t len = (uint16_t)(pkt[0] | (pkt[1] << 8));
    if (len < 4 || len == 0xFFFF || len > max_len)
        return;

    c->packets_ok++;
    uint8_t rid = pkt[2];
    const uint8_t *d = &pkt[3];
    size_t dlen = len - 3;

    /* Standard HID Relative Mouse boot/fallback report (report ID 1, 3..6 bytes) */
    if (rid == c->mouse_report_id || dlen <= 5) {
        int btns = d[0] & 0x07;
        int dx = (int)(int8_t)d[1];
        int dy = (int)(int8_t)d[2];
        int dz = dlen >= 4 ? (int)(int8_t)d[3] : 0;
        if (dx || dy || btns)
            gui_mouse(dx, dy, btns);
        if (dz)
            gui_wheel(dz);
        return;
    }

    /* Precision Touchpad absolute report (tip switch + 16-bit X, 16-bit Y) */
    if (dlen >= 5) {
        bool tip = (d[0] & 0x03) == 0x03 || (d[0] & 0x02); /* confidence + tip switch */
        bool btn_left = (d[0] & 0x01) != 0 && !(d[0] & 0x02);
        int x = (int)(d[1] | (d[2] << 8));
        int y = (int)(d[3] | (d[4] << 8));
        if (dlen >= 6 && (d[5] & 0x01))
            btn_left = true;
        if (tip && x >= 0 && y >= 0) {
            int dx = 0, dy = 0;
            if (c->finger_down) {
                dx = (x - c->last_x) / 2;
                dy = (y - c->last_y) / 2;
                if (dx > 64) dx = 64;
                if (dx < -64) dx = -64;
                if (dy > 64) dy = 64;
                if (dy < -64) dy = -64;
            }
            c->last_x = x;
            c->last_y = y;
            c->finger_down = true;
            if (dx || dy || btn_left)
                gui_mouse(dx, dy, btn_left ? 1 : 0);
        } else {
            if (c->finger_down && btn_left)
                gui_mouse(0, 0, 1);
            else if (c->finger_down)
                gui_mouse(0, 0, 0);
            c->finger_down = false;
        }
    }
}
