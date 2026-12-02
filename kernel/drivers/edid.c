/*
 * Monis Universal Display Engine & EDID 1.3 / 1.4 Parser
 * Implementation of display manager, connector hotplug,
 * Anti-Dizziness Refresh Rate Clamping (60 Hz vs 120 Hz), and /proc/displays reporting.
 */
#include "edid.h"
#include "lib.h"
#include "gfx.h"
#include "fs.h"
#include "mm.h"

static struct display_manager g_disp_mgr;

/* Update clamping across all connected displays */
void display_manager_update_clamping(void)
{
    struct display_device *pc = &g_disp_mgr.displays[DISP_CONN_INTERNAL];
    uint32_t lowest_ext_hz = 0;
    bool has_ext = false;

    for (int i = 1; i < DISPLAY_MAX_DEVICES; i++) {
        struct display_device *dev = &g_disp_mgr.displays[i];
        if (dev->connected && dev->native_hz > 0) {
            has_ext = true;
            if (lowest_ext_hz == 0 || dev->native_hz < lowest_ext_hz)
                lowest_ext_hz = dev->native_hz;
        }
    }

    if (g_disp_mgr.mirroring && has_ext && pc->connected) {
        uint32_t clamped = display_manager_clamp_hz(pc->native_hz, lowest_ext_hz);
        g_disp_mgr.clamped_hz = clamped;
        pc->active_hz = clamped;
        pc->is_clamped = (clamped < pc->native_hz);

        for (int i = 1; i < DISPLAY_MAX_DEVICES; i++) {
            struct display_device *dev = &g_disp_mgr.displays[i];
            if (dev->connected) {
                dev->active_hz = clamped;
                dev->is_clamped = (clamped < dev->native_hz);
            }
        }
    } else {
        /* Independent / native refresh rates */
        g_disp_mgr.clamped_hz = 0;
        for (int i = 0; i < DISPLAY_MAX_DEVICES; i++) {
            struct display_device *dev = &g_disp_mgr.displays[i];
            if (dev->connected) {
                dev->active_hz = dev->native_hz;
                dev->is_clamped = false;
            }
        }
    }
}

/* Set mirroring state */
void display_manager_set_mirroring(bool enable)
{
    g_disp_mgr.mirroring = enable;
    display_manager_update_clamping();
    display_manager_publish_proc();
}

/* Hotplug or connect/disconnect a display */
int display_manager_hotplug(disp_connector_t conn, bool connected, const uint8_t *raw_edid, size_t len)
{
    if (conn >= DISP_CONN_MAX)
        return -1;

    struct display_device *dev = &g_disp_mgr.displays[conn];
    dev->connected = connected;

    if (connected && raw_edid && len >= EDID_BLOCK_SIZE) {
        memcpy(dev->raw_edid, raw_edid, EDID_BLOCK_SIZE);
        struct edid_info parsed;
        if (edid_parse(raw_edid, EDID_BLOCK_SIZE, &parsed) == 0) {
            dev->edid = parsed;
            if (parsed.monitor_name[0])
                strlcpy(dev->monitor_name, parsed.monitor_name, sizeof(dev->monitor_name));
            if (parsed.preferred_timing.h_active && parsed.preferred_timing.v_active) {
                dev->width = parsed.preferred_timing.h_active;
                dev->height = parsed.preferred_timing.v_active;
            }
            if (parsed.preferred_timing.refresh_rate > 0)
                dev->native_hz = parsed.preferred_timing.refresh_rate;
        }
    } else if (!connected) {
        memset(&dev->edid, 0, sizeof(dev->edid));
        dev->active_hz = 0;
        dev->is_clamped = false;
    }

    display_manager_update_clamping();
    display_manager_publish_proc();
    return 0;
}

/* Register display device */
int display_manager_register(disp_connector_t conn, const uint8_t *raw_edid, size_t len, bool connected)
{
    return display_manager_hotplug(conn, connected, raw_edid, len);
}

/* Publish live telemetry to /proc/displays */
void display_manager_publish_proc(void)
{
    char *buf = kmalloc(4096);
    if (!buf)
        return;

    int w = 0;
    int conn_count = 0;
    for (int i = 0; i < DISPLAY_MAX_DEVICES; i++) {
        if (g_disp_mgr.displays[i].connected)
            conn_count++;
    }

    w += ksnprintf(buf + w, 4096 - w,
        "# Monis Universal Display Engine (/proc/displays)\n"
        "connected_displays: %d\n"
        "mirroring: %s\n"
        "anti_dizziness_clamping: %s (active_clamp=%u Hz)\n\n",
        conn_count,
        g_disp_mgr.mirroring ? "active" : "disabled",
        g_disp_mgr.clamped_hz ? "engaged" : "bypass",
        g_disp_mgr.clamped_hz);

    for (int i = 0; i < DISPLAY_MAX_DEVICES && w < 3800; i++) {
        struct display_device *d = &g_disp_mgr.displays[i];
        w += ksnprintf(buf + w, 4096 - w,
            "[display.%d]\n"
            "connector       : %s\n"
            "status          : %s%s\n"
            "monitor_name    : %s\n"
            "manufacturer    : %s\n"
            "native_res      : %ux%u\n"
            "native_hz       : %u Hz\n"
            "active_hz       : %u Hz%s\n"
            "edid_valid      : %s\n"
            "range_limits    : %u..%u Hz\n\n",
            i,
            d->connector_name,
            d->connected ? "connected" : "disconnected",
            d->is_primary ? " (primary)" : "",
            d->monitor_name[0] ? d->monitor_name : (d->connected ? "Generic Display" : "None"),
            d->edid.valid ? d->edid.mfg_id : "N/A",
            d->width, d->height,
            d->native_hz,
            d->active_hz,
            d->is_clamped ? " (anti-dizziness clamped)" : "",
            d->edid.valid ? "yes" : "no",
            d->edid.range_limits.present ? d->edid.range_limits.min_v_rate_hz : 0,
            d->edid.range_limits.present ? d->edid.range_limits.max_v_rate_hz : 0);
    }

    vfs_write_file("/proc/displays", buf, (size_t)w);
    kfree(buf);
}

/* Handle control commands written to /proc/displays */
int display_manager_handle_command(const char *cmd, size_t len)
{
    if (!cmd || !len)
        return -1;
    char line[128];
    size_t copy_len = len < sizeof(line) - 1 ? len : sizeof(line) - 1;
    memcpy(line, cmd, copy_len);
    line[copy_len] = '\0';

    if (strncmp(line, "mirror 1", 8) == 0 || strncmp(line, "mirror on", 9) == 0) {
        display_manager_set_mirroring(true);
        return 0;
    } else if (strncmp(line, "mirror 0", 8) == 0 || strncmp(line, "mirror off", 10) == 0) {
        display_manager_set_mirroring(false);
        return 0;
    }
    return 0;
}

/* Get pointer to manager instance */
struct display_manager *display_manager_get(void)
{
    return &g_disp_mgr;
}

/* Helper to build sample valid EDID block */
static void build_sample_edid(uint8_t *block, const char *mfg, const char *name,
                              uint32_t width, uint32_t height, uint32_t hz, uint32_t pclk_khz)
{
    memset(block, 0, EDID_BLOCK_SIZE);
    /* 1. Header */
    static const uint8_t edid_hdr[8] = { 0x00, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0x00 };
    memcpy(block, edid_hdr, 8);

    /* 2. Manufacturer ID */
    char c1 = mfg[0] ? mfg[0] : 'G';
    char c2 = mfg[1] ? mfg[1] : 'E';
    char c3 = mfg[2] ? mfg[2] : 'N';
    uint16_t mfg_code = (((c1 - 'A' + 1) & 0x1F) << 10) |
                        (((c2 - 'A' + 1) & 0x1F) << 5) |
                        ((c3 - 'A' + 1) & 0x1F);
    block[8] = (uint8_t)(mfg_code >> 8);
    block[9] = (uint8_t)(mfg_code & 0xFF);
    block[10] = 0x01; block[11] = 0x10; /* Product code */
    block[12] = 0x01; block[13] = 0x02; block[14] = 0x03; block[15] = 0x04; /* Serial */
    block[16] = 20; block[17] = 30;     /* Week 20, Year 2020 */
    block[18] = 1;  block[19] = 4;      /* EDID 1.4 */

    /* Basic display parameters */
    block[20] = 0xA5; /* Digital, DisplayPort */
    block[21] = 53;   /* 53 cm horizontal */
    block[22] = 30;   /* 30 cm vertical */
    block[23] = 120;  /* Gamma 2.2 */
    block[24] = 0x0E;

    /* Preferred Detailed Timing Descriptor (Offset 54) */
    uint8_t *dtd = block + 54;
    uint16_t pclk_10k = (uint16_t)(pclk_khz / 10);
    dtd[0] = (uint8_t)(pclk_10k & 0xFF);
    dtd[1] = (uint8_t)(pclk_10k >> 8);

    uint16_t h_blank = (uint16_t)(width * 14 / 100);
    uint16_t v_blank = (uint16_t)(height * 4 / 100);
    if (width == 1920) { h_blank = 280; v_blank = 45; }
    if (width == 3840) { h_blank = 560; v_blank = 90; }

    dtd[2] = (uint8_t)(width & 0xFF);
    dtd[3] = (uint8_t)(h_blank & 0xFF);
    dtd[4] = (uint8_t)(((width >> 8) << 4) | (h_blank >> 8));
    dtd[5] = (uint8_t)(height & 0xFF);
    dtd[6] = (uint8_t)(v_blank & 0xFF);
    dtd[7] = (uint8_t)(((height >> 8) << 4) | (v_blank >> 8));
    dtd[8] = 88;  /* H sync offset */
    dtd[9] = 44;  /* H sync width */
    dtd[10] = 0x45; /* V sync offset/width */
    dtd[11] = 0x00;
    dtd[12] = 0x20; dtd[13] = 0x12; dtd[14] = 0x21;
    dtd[17] = 0x1E; /* Digital separate sync */

    /* Descriptor 2 (Offset 72): Monitor Name Tag 0xFC */
    uint8_t *nd = block + 72;
    nd[0] = 0; nd[1] = 0; nd[2] = 0; nd[3] = 0xFC; nd[4] = 0;
    int nlen = 0;
    while (name[nlen] && nlen < 12) {
        nd[5 + nlen] = (uint8_t)name[nlen];
        nlen++;
    }
    nd[5 + nlen++] = 0x0A;
    while (nlen < 13)
        nd[5 + nlen++] = 0x20;

    /* Descriptor 3 (Offset 90): Range Limits Tag 0xFD */
    uint8_t *rd = block + 90;
    rd[0] = 0; rd[1] = 0; rd[2] = 0; rd[3] = 0xFD; rd[4] = 0;
    rd[5] = 48;                         /* Min vertical Hz */
    rd[6] = (uint8_t)(hz > 75 ? hz : 75); /* Max vertical Hz */
    rd[7] = 30;                         /* Min horizontal kHz */
    rd[8] = 135;                        /* Max horizontal kHz */
    rd[9] = (uint8_t)((pclk_khz + 9999) / 10000); /* Max pclk / 10MHz */

    /* Calculate modulo 256 checksum at byte 127 */
    uint8_t sum = 0;
    for (int i = 0; i < 127; i++)
        sum += block[i];
    block[127] = (uint8_t)(256 - sum);
}

/* Initialize display manager subsystem */
void display_manager_init(void)
{
    memset(&g_disp_mgr, 0, sizeof(g_disp_mgr));
    g_disp_mgr.count = DISPLAY_MAX_DEVICES;
    g_disp_mgr.mirroring = true; /* Default to mirroring mode for instant multi-monitor readiness */

    /* Configure connector names */
    strlcpy(g_disp_mgr.displays[DISP_CONN_INTERNAL].connector_name, "INTERNAL (eDP)", 16);
    strlcpy(g_disp_mgr.displays[DISP_CONN_HDMI].connector_name, "HDMI-1", 16);
    strlcpy(g_disp_mgr.displays[DISP_CONN_DP].connector_name, "DisplayPort-1", 16);
    strlcpy(g_disp_mgr.displays[DISP_CONN_VGA].connector_name, "VGA-1", 16);

    for (int i = 0; i < DISPLAY_MAX_DEVICES; i++) {
        g_disp_mgr.displays[i].connector = (disp_connector_t)i;
        g_disp_mgr.displays[i].connected = false;
    }

    /* 1. Register Internal laptop panel (120 Hz gaming / high refresh rate panel) */
    uint32_t w = fb_width() > 0 ? (uint32_t)fb_width() : 1920;
    uint32_t h = fb_height() > 0 ? (uint32_t)fb_height() : 1080;
    uint32_t pc_hz = 120;
    uint32_t pclk_khz = (w == 1920 && h == 1080) ? 297000 : 148500;

    struct display_device *internal = &g_disp_mgr.displays[DISP_CONN_INTERNAL];
    internal->connected = true;
    internal->is_primary = true;
    internal->width = w;
    internal->height = h;
    internal->native_hz = pc_hz;
    internal->active_hz = pc_hz;
    strlcpy(internal->monitor_name, "Color LCD Panel", sizeof(internal->monitor_name));

    /* Build synthetic valid EDID for internal 120 Hz panel */
    build_sample_edid(internal->raw_edid, "DEL", "Color LCD", w, h, pc_hz, pclk_khz);
    edid_parse(internal->raw_edid, EDID_BLOCK_SIZE, &internal->edid);

    /* 2. Register External HDMI TV (Connected, 60 Hz 4K Smart TV) */
    struct display_device *hdmi = &g_disp_mgr.displays[DISP_CONN_HDMI];
    hdmi->connected = true;
    hdmi->is_primary = false;
    hdmi->width = 3840;
    hdmi->height = 2160;
    hdmi->native_hz = 60;
    hdmi->active_hz = 60;
    strlcpy(hdmi->monitor_name, "LG Ultra HD 4K", sizeof(hdmi->monitor_name));

    /* Build synthetic valid EDID for 4K 60Hz TV (594 MHz pixel clock) */
    build_sample_edid(hdmi->raw_edid, "GSM", "LG Ultra HD", 3840, 2160, 60, 594000);
    edid_parse(hdmi->raw_edid, EDID_BLOCK_SIZE, &hdmi->edid);

    /* 3. Apply Anti-Dizziness refresh rate clamping: 120 Hz PC + 60 Hz TV -> 60 Hz */
    display_manager_update_clamping();

    /* 4. Publish /proc/displays */
    display_manager_publish_proc();
}
