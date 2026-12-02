/*
 * Monis Universal Display Engine & EDID 1.3 / 1.4 Parser
 * Supports connector discovery, native DTD timing calculation,
 * and Anti-Dizziness Refresh Rate Clamping (60 Hz vs 120 Hz).
 */
#pragma once

#ifdef __KERNEL__
#include "types.h"
#include "lib.h"
#else
#include <stdint.h>
#include <stdbool.h>
#include <stddef.h>
#include <string.h>
#endif
#include <monis/abi.h>

#define EDID_BLOCK_SIZE     128
#define EDID_HEADER_LEN     8

/* Display connector types */
typedef enum {
    DISP_CONN_INTERNAL = 0, /* eDP / LVDS internal laptop panel */
    DISP_CONN_HDMI     = 1, /* HDMI external display / TV */
    DISP_CONN_DP       = 2, /* DisplayPort external display */
    DISP_CONN_VGA      = 3, /* Analog VGA connector */
    DISP_CONN_MAX
} disp_connector_t;

/* Preferred Detailed Timing Descriptor (Native Mode) */
struct edid_timing {
    uint32_t pixel_clock_khz; /* Pixel clock in kHz */
    uint16_t h_active;        /* Horizontal addressable pixels */
    uint16_t h_blank;         /* Horizontal blanking pixels */
    uint16_t v_active;        /* Vertical addressable lines */
    uint16_t v_blank;         /* Vertical blanking lines */
    uint16_t h_sync_offset;   /* Horizontal sync offset (front porch) */
    uint16_t h_sync_width;    /* Horizontal sync pulse width */
    uint16_t v_sync_offset;   /* Vertical sync offset (lines) */
    uint16_t v_sync_width;    /* Vertical sync pulse width (lines) */
    uint32_t refresh_rate;    /* Native refresh rate in Hz */
};

/* Display Range Limits Descriptor (Tag 0xFD) */
struct edid_range_limits {
    bool present;
    uint8_t min_v_rate_hz;    /* Min vertical rate in Hz (e.g. 48) */
    uint8_t max_v_rate_hz;    /* Max vertical rate in Hz (e.g. 144) */
    uint8_t min_h_rate_khz;   /* Min horizontal rate in kHz */
    uint8_t max_h_rate_khz;   /* Max horizontal rate in kHz */
    uint32_t max_pixel_clock_khz; /* Max pixel clock in kHz */
};

/* Parsed EDID structure representation */
struct edid_info {
    bool valid;
    char mfg_id[4];           /* 3-character manufacturer EISA code + NULL */
    uint16_t product_code;    /* 16-bit vendor product code */
    uint32_t serial_number;   /* 32-bit serial number */
    uint8_t mfg_week;         /* Manufacture week */
    uint16_t mfg_year;        /* Manufacture year (1990 + byte) */
    uint8_t edid_version;     /* EDID major version (1) */
    uint8_t edid_revision;    /* EDID minor revision (3 or 4) */
    char monitor_name[14];    /* Up to 13 ASCII chars from tag 0xFC + NULL */

    /* Preferred Detailed Timing (1st descriptor) */
    struct edid_timing preferred_timing;

    /* Range Limits (tag 0xFD) */
    struct edid_range_limits range_limits;
};

/* Connected display device state */
struct display_device {
    bool connected;
    disp_connector_t connector;
    char connector_name[16];  /* "INTERNAL", "HDMI", "DP", "VGA" */
    char monitor_name[32];    /* e.g. "Color LCD", "LG Ultra HD 4K" */
    uint32_t width;           /* Active / native horizontal resolution */
    uint32_t height;          /* Active / native vertical resolution */
    uint32_t native_hz;       /* Native refresh rate (Hz) */
    uint32_t active_hz;       /* Current active/clamped refresh rate (Hz) */
    bool is_primary;
    bool is_clamped;          /* True if clamped down for anti-dizziness pacing */
    struct edid_info edid;
    uint8_t raw_edid[EDID_BLOCK_SIZE];
};

#define DISPLAY_MAX_DEVICES 4

struct display_manager {
    struct display_device displays[DISPLAY_MAX_DEVICES];
    int count;
    bool mirroring;           /* Screen mirroring or clone mode active */
    uint32_t clamped_hz;      /* Unified frame-pacing refresh rate (e.g. 60) */
};

/* Calculate refresh rate in Hz with rounding */
static inline uint32_t edid_calc_refresh_rate(uint32_t pixel_clock_khz, uint16_t h_total, uint16_t v_total)
{
    uint64_t total_px = (uint64_t)h_total * (uint64_t)v_total;
    if (!total_px || !pixel_clock_khz)
        return 0;
    uint64_t clock_hz = (uint64_t)pixel_clock_khz * 1000ULL;
    return (uint32_t)((clock_hz + (total_px / 2)) / total_px);
}

/* Parse 128-byte EDID 1.3/1.4 data block */
static inline int edid_parse(const uint8_t *data, size_t len, struct edid_info *out)
{
    if (!data || len < EDID_BLOCK_SIZE || !out)
        return -1;

    memset(out, 0, sizeof(*out));

    /* 1. Validate 8-byte magic header: 00 FF FF FF FF FF FF 00 */
    static const uint8_t magic[8] = { 0x00, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0x00 };
    if (memcmp(data, magic, 8) != 0)
        return -2;

    /* 2. Validate Checksum: Sum of all 128 bytes must be 0 modulo 256 */
    uint8_t csum = 0;
    for (int i = 0; i < EDID_BLOCK_SIZE; i++)
        csum += data[i];
    if (csum != 0)
        return -3;

    /* 3. Extract 3-character manufacturer EISA ID (bytes 8-9) */
    uint16_t mfg = ((uint16_t)data[8] << 8) | data[9];
    char c1 = (char)(((mfg >> 10) & 0x1F) + 'A' - 1);
    char c2 = (char)(((mfg >> 5) & 0x1F) + 'A' - 1);
    char c3 = (char)((mfg & 0x1F) + 'A' - 1);
    out->mfg_id[0] = (c1 >= 'A' && c1 <= 'Z') ? c1 : '?';
    out->mfg_id[1] = (c2 >= 'A' && c2 <= 'Z') ? c2 : '?';
    out->mfg_id[2] = (c3 >= 'A' && c3 <= 'Z') ? c3 : '?';
    out->mfg_id[3] = '\0';

    /* 4. Product code and serial number */
    out->product_code = (uint16_t)data[10] | ((uint16_t)data[11] << 8);
    out->serial_number = (uint32_t)data[12] | ((uint32_t)data[13] << 8) |
                         ((uint32_t)data[14] << 16) | ((uint32_t)data[15] << 24);
    out->mfg_week = data[16];
    out->mfg_year = 1990 + (uint16_t)data[17];
    out->edid_version = data[18];
    out->edid_revision = data[19];

    /* 5. Parse 4 x 18-byte descriptors (offsets 54, 72, 90, 108) */
    bool found_dtd = false;
    for (int d = 0; d < 4; d++) {
        const uint8_t *desc = data + 54 + (d * 18);
        uint16_t pclk_10khz = (uint16_t)desc[0] | ((uint16_t)desc[1] << 8);

        if (pclk_10khz != 0) {
            /* Detailed Timing Descriptor (DTD) */
            if (!found_dtd) {
                found_dtd = true;
                out->preferred_timing.pixel_clock_khz = (uint32_t)pclk_10khz * 10;
                out->preferred_timing.h_active = (uint16_t)desc[2] | (((uint16_t)desc[4] >> 4) << 8);
                out->preferred_timing.h_blank  = (uint16_t)desc[3] | (((uint16_t)desc[4] & 0x0F) << 8);
                out->preferred_timing.v_active = (uint16_t)desc[5] | (((uint16_t)desc[7] >> 4) << 8);
                out->preferred_timing.v_blank  = (uint16_t)desc[6] | (((uint16_t)desc[7] & 0x0F) << 8);
                out->preferred_timing.h_sync_offset = (uint16_t)desc[8] | ((((uint16_t)desc[11] >> 6) & 3) << 8);
                out->preferred_timing.h_sync_width  = (uint16_t)desc[9] | ((((uint16_t)desc[11] >> 4) & 3) << 8);
                out->preferred_timing.v_sync_offset = ((desc[10] >> 4) & 0x0F) | ((((uint16_t)desc[11] >> 2) & 3) << 4);
                out->preferred_timing.v_sync_width  = (desc[10] & 0x0F) | (((uint16_t)desc[11] & 3) << 4);

                uint16_t h_total = out->preferred_timing.h_active + out->preferred_timing.h_blank;
                uint16_t v_total = out->preferred_timing.v_active + out->preferred_timing.v_blank;
                out->preferred_timing.refresh_rate = edid_calc_refresh_rate(
                    out->preferred_timing.pixel_clock_khz, h_total, v_total);
            }
        } else {
            /* Display Descriptor */
            uint8_t tag = desc[3];
            if (tag == 0xFC) {
                /* Tag 0xFC: Monitor Name (up to 13 ASCII characters) */
                int len_str = 0;
                for (int i = 0; i < 13; i++) {
                    char ch = (char)desc[5 + i];
                    if (ch == 0x0A || ch == 0x00)
                        break;
                    out->monitor_name[len_str++] = ch;
                }
                while (len_str > 0 && out->monitor_name[len_str - 1] == ' ')
                    len_str--;
                out->monitor_name[len_str] = '\0';
            } else if (tag == 0xFD) {
                /* Tag 0xFD: Range Limits Descriptor */
                out->range_limits.present = true;
                out->range_limits.min_v_rate_hz = desc[5];
                out->range_limits.max_v_rate_hz = desc[6];
                out->range_limits.min_h_rate_khz = desc[7];
                out->range_limits.max_h_rate_khz = desc[8];
                out->range_limits.max_pixel_clock_khz = (uint32_t)desc[9] * 10000;
            }
        }
    }

    out->valid = true;
    return 0;
}

/* Anti-Dizziness Refresh Rate Clamping Logic:
 * Clamps active Hz to match 1:1 frame pacing between PC display and external TV */
static inline uint32_t display_manager_clamp_hz(uint32_t pc_hz, uint32_t ext_hz)
{
    if (ext_hz == 0)
        return pc_hz;
    if (pc_hz == 0)
        return ext_hz;
    return (ext_hz < pc_hz) ? ext_hz : pc_hz;
}

#ifdef __cplusplus
extern "C" {
#endif

/* Universal Display Manager & Refresh Clamping functions (kernel) */
void display_manager_init(void);
int display_manager_register(disp_connector_t conn, const uint8_t *raw_edid, size_t len, bool connected);
int display_manager_hotplug(disp_connector_t conn, bool connected, const uint8_t *raw_edid, size_t len);
void display_manager_set_mirroring(bool enable);
void display_manager_update_clamping(void);
void display_manager_publish_proc(void);
struct display_manager *display_manager_get(void);
int display_manager_handle_command(const char *cmd, size_t len);

#ifdef __cplusplus
}
#endif
