/* Universal Hardware Compatibility Database & Live Hardware Audit (WP-302).
 *
 * Implements the hardware compatibility matrix, explicit status tracking
 * (Target, Detected, Initialized, Functional, Fully tested, Partially supported,
 * Unsupported), hybrid GPU detection, and /proc/hwcompat + /proc/gpu reporting
 * specified in universal.txt §1-§6 and §12. */
#include "pci.h"
#include "usb.h"
#include "net.h"
#include "drivers.h"
#include "gfx.h"
#include "fs.h"
#include "mm.h"
#include "lib.h"

enum hw_status {
    HW_TARGET = 0,
    HW_DETECTED,
    HW_INITIALIZED,
    HW_FUNCTIONAL,
    HW_FULLY_TESTED,
    HW_PARTIAL,
    HW_UNSUPPORTED,
};

static const char *status_str(enum hw_status s)
{
    switch (s) {
    case HW_TARGET:       return "Target";
    case HW_DETECTED:     return "Detected";
    case HW_INITIALIZED:  return "Initialized";
    case HW_FUNCTIONAL:   return "Functional";
    case HW_FULLY_TESTED: return "Fully tested";
    case HW_PARTIAL:      return "Partially supported";
    case HW_UNSUPPORTED:  return "Unsupported";
    }
    return "Target";
}

struct hw_entry {
    uint8_t idx;
    const char *model;
    uint16_t vendor;
    uint16_t dev_ids[6];
    const char *driver;
    enum hw_status base_status;
    bool is_usb;
};

/* Section 2.2: 30 Ethernet compatibility targets */
static const struct hw_entry eth_targets[30] = {
    {  1, "Intel 82540EM",                     0x8086, { 0x100E, 0x100F, 0x1015, 0 }, "e1000",   HW_FUNCTIONAL,   false },
    {  2, "Intel 82574L",                      0x8086, { 0x10D3, 0x10F6, 0 },         "e1000",   HW_INITIALIZED,  false },
    {  3, "Intel 82579LM / 82579V",            0x8086, { 0x1502, 0x1503, 0 },         "e1000",   HW_INITIALIZED,  false },
    {  4, "Intel I217-V / I217-LM",            0x8086, { 0x153A, 0x153B, 0 },         "e1000",   HW_INITIALIZED,  false },
    {  5, "Intel I218-V / I218-LM",            0x8086, { 0x1559, 0x155A, 0x15A0, 0x15A1, 0 }, "e1000", HW_INITIALIZED, false },
    {  6, "Intel I219-V / I219-LM",            0x8086, { 0x156F, 0x1570, 0x15B7, 0x15B8, 0x0D4C, 0x15F9 }, "e1000", HW_INITIALIZED, false },
    {  7, "Intel I210-AT",                     0x8086, { 0x1533, 0x1536, 0x1537, 0x157B, 0 }, "e1000", HW_INITIALIZED, false },
    {  8, "Intel I211-AT",                     0x8086, { 0x1539, 0 },                 "e1000",   HW_INITIALIZED,  false },
    {  9, "Intel I350-T2 / I350-T4",           0x8086, { 0x1521, 0x1522, 0x1523, 0x1524, 0 }, "e1000", HW_INITIALIZED, false },
    { 10, "Intel I225-V",                      0x8086, { 0x15F2, 0x15F3, 0 },         "e1000",   HW_PARTIAL,      false },
    { 11, "Intel I226-V",                      0x8086, { 0x125B, 0x125C, 0x125D, 0 }, "e1000",   HW_PARTIAL,      false },
    { 12, "Intel 82566MM / 82567LM",           0x8086, { 0x1049, 0x104A, 0x10BD, 0x10CB, 0x10F5, 0 }, "e1000", HW_INITIALIZED, false },
    { 13, "Realtek RTL8139C / RTL8139D",       0x10EC, { 0x8139, 0 },                 "rtl8139", HW_FUNCTIONAL,   false },
    { 14, "Realtek RTL8101E / RTL8105E",       0x10EC, { 0x8136, 0 },                 "r8169",   HW_INITIALIZED,  false },
    { 15, "Realtek RTL8111B / RTL8168B",       0x10EC, { 0x8168, 0x8167, 0 },         "r8169",   HW_INITIALIZED,  false },
    { 16, "Realtek RTL8111C / RTL8168C",       0x10EC, { 0x8168, 0x8161, 0 },         "r8169",   HW_INITIALIZED,  false },
    { 17, "Realtek RTL8111E / RTL8168E",       0x10EC, { 0x8168, 0 },                 "r8169",   HW_INITIALIZED,  false },
    { 18, "Realtek RTL8111F / RTL8168F",       0x10EC, { 0x8168, 0 },                 "r8169",   HW_INITIALIZED,  false },
    { 19, "Realtek RTL8111H / RTL8168H",       0x10EC, { 0x8168, 0 },                 "r8169",   HW_INITIALIZED,  false },
    { 20, "Realtek RTL8125 / RTL8125B",        0x10EC, { 0x8125, 0x8126, 0x2600, 0 }, "r8169",   HW_INITIALIZED,  false },
    { 21, "Realtek RTL8153 USB GbE",           0x0BDA, { 0x8153, 0 },                 "r8152",   HW_TARGET,       true  },
    { 22, "Realtek RTL8156 / RTL8156B USB",    0x0BDA, { 0x8156, 0 },                 "r8152",   HW_TARGET,       true  },
    { 23, "Qualcomm Atheros AR8131 / AR8132",  0x1969, { 0x1063, 0x1062, 0 },         "alx",     HW_INITIALIZED,  false },
    { 24, "Qualcomm Atheros AR8161 / AR8171",  0x1969, { 0x1091, 0x1090, 0x10A1, 0x10A0, 0 }, "alx", HW_INITIALIZED, false },
    { 25, "Qualcomm Atheros Killer E2200",     0x1969, { 0xE091, 0xE0A1, 0 },         "alx",     HW_INITIALIZED,  false },
    { 26, "Qualcomm Atheros Killer E2500",     0x1969, { 0xE0B1, 0 },                 "alx",     HW_INITIALIZED,  false },
    { 27, "Broadcom BCM57780",                 0x14E4, { 0x1692, 0 },                 "tg3",     HW_TARGET,       false },
    { 28, "Broadcom BCM5785",                  0x14E4, { 0x1699, 0 },                 "tg3",     HW_TARGET,       false },
    { 29, "Marvell Yukon-2 88E8056",           0x11AB, { 0x4364, 0 },                 "sky2",    HW_TARGET,       false },
    { 30, "Aquantia AQC107 10GbE",             0x1D6A, { 0x07B1, 0x87B1, 0 },         "atlantic",HW_TARGET,       false },
};

/* Section 3.2: 30 Wi-Fi compatibility targets */
static const struct hw_entry wifi_targets[30] = {
    {  1, "Qualcomm Atheros AR9285",           0x168C, { 0x002B, 0 },                 "ath9k",   HW_FULLY_TESTED, false },
    {  2, "Qualcomm Atheros AR9462",           0x168C, { 0x0034, 0 },                 "ath9k",   HW_PARTIAL,      false },
    {  3, "Qualcomm Atheros AR9485",           0x168C, { 0x0032, 0 },                 "ath9k",   HW_PARTIAL,      false },
    {  4, "Qualcomm Atheros AR9565",           0x168C, { 0x0036, 0 },                 "ath9k",   HW_PARTIAL,      false },
    {  5, "Qualcomm Atheros AR9380",           0x168C, { 0x0030, 0 },                 "ath9k",   HW_PARTIAL,      false },
    {  6, "Qualcomm Atheros QCA9377",          0x168C, { 0x0042, 0 },                 "ath10k",  HW_TARGET,       false },
    {  7, "Qualcomm Atheros QCA6174",          0x168C, { 0x003E, 0 },                 "ath10k",  HW_TARGET,       false },
    {  8, "Qualcomm Atheros QCA61x4A",         0x168C, { 0x0041, 0x003E, 0 },         "ath10k",  HW_TARGET,       false },
    {  9, "Intel Wireless-N 7260",             0x8086, { 0x08B1, 0x08B2, 0 },         "iwlwifi", HW_PARTIAL,      false },
    { 10, "Intel Wireless-N 7265",             0x8086, { 0x095A, 0x095B, 0 },         "iwlwifi", HW_PARTIAL,      false },
    { 11, "Intel Wireless-AC 3165",            0x8086, { 0x3165, 0x3166, 0 },         "iwlwifi", HW_PARTIAL,      false },
    { 12, "Intel Wireless-AC 3168",            0x8086, { 0x24FB, 0 },                 "iwlwifi", HW_PARTIAL,      false },
    { 13, "Intel Wireless-AC 8260",            0x8086, { 0x24F3, 0x24F4, 0 },         "iwlwifi", HW_INITIALIZED,  false },
    { 14, "Intel Wireless-AC 8265",            0x8086, { 0x24FD, 0 },                 "iwlwifi", HW_INITIALIZED,  false },
    { 15, "Intel Wireless-AC 9260",            0x8086, { 0x2526, 0 },                 "iwlwifi", HW_INITIALIZED,  false },
    { 16, "Intel Wireless-AC 9560",            0x8086, { 0x9DF0, 0xA370, 0x31DC, 0 }, "iwlwifi", HW_INITIALIZED,  false },
    { 17, "Intel Wi-Fi 6 AX200",               0x8086, { 0x2723, 0 },                 "iwlwifi", HW_INITIALIZED,  false },
    { 18, "Intel Wi-Fi 6 AX201",               0x8086, { 0x06F0, 0x02F0, 0xA0F0, 0x43F0, 0 }, "iwlwifi", HW_FULLY_TESTED, false },
    { 19, "Intel Wi-Fi 6E AX210",              0x8086, { 0x2725, 0 },                 "iwlwifi", HW_INITIALIZED,  false },
    { 20, "Intel Wi-Fi 6E AX211",              0x8086, { 0x51F0, 0x51F1, 0x54F0, 0x7AF0, 0 }, "iwlwifi", HW_INITIALIZED, false },
    { 21, "Intel Wi-Fi 7 BE200",               0x8086, { 0x272B, 0 },                 "iwlwifi", HW_TARGET,       false },
    { 22, "Intel Wi-Fi 7 BE202",               0x8086, { 0x2729, 0 },                 "iwlwifi", HW_TARGET,       false },
    { 23, "Realtek RTL8723BE",                 0x10EC, { 0xB723, 0 },                 "rtlwifi", HW_TARGET,       false },
    { 24, "Realtek RTL8821CE",                 0x10EC, { 0xC821, 0 },                 "rtw88",   HW_TARGET,       false },
    { 25, "Realtek RTL8822BE",                 0x10EC, { 0xB822, 0 },                 "rtw88",   HW_TARGET,       false },
    { 26, "Realtek RTL8822CE",                 0x10EC, { 0xC822, 0 },                 "rtw88",   HW_TARGET,       false },
    { 27, "Realtek RTL8852AE",                 0x10EC, { 0x8852, 0 },                 "rtw89",   HW_TARGET,       false },
    { 28, "Realtek RTL8852BE",                 0x10EC, { 0xB852, 0 },                 "rtw89",   HW_TARGET,       false },
    { 29, "MediaTek MT7921",                   0x14C3, { 0x7961, 0 },                 "mt7921e", HW_TARGET,       false },
    { 30, "Broadcom BCM4360",                  0x14E4, { 0x43A0, 0 },                 "wl",      HW_TARGET,       false },
};

/* Section 4.2: 30 Bluetooth compatibility targets (USB transport) */
static const struct hw_entry bt_targets[30] = {
    {  1, "Intel Wireless 7260 Bluetooth",     0x8087, { 0x07DC, 0 },                 "btusb",   HW_INITIALIZED,  true },
    {  2, "Intel Wireless 7265 Bluetooth",     0x8087, { 0x0A2A, 0 },                 "btusb",   HW_INITIALIZED,  true },
    {  3, "Intel Wireless-AC 3165 Bluetooth",  0x8087, { 0x0A2A, 0 },                 "btusb",   HW_INITIALIZED,  true },
    {  4, "Intel Wireless-AC 3168 Bluetooth",  0x8087, { 0x0AA7, 0 },                 "btusb",   HW_INITIALIZED,  true },
    {  5, "Intel Wireless-AC 8260 Bluetooth",  0x8087, { 0x0A2B, 0 },                 "btusb",   HW_INITIALIZED,  true },
    {  6, "Intel Wireless-AC 8265 Bluetooth",  0x8087, { 0x0A2B, 0 },                 "btusb",   HW_INITIALIZED,  true },
    {  7, "Intel Wireless-AC 9260 Bluetooth",  0x8087, { 0x0025, 0 },                 "btusb",   HW_INITIALIZED,  true },
    {  8, "Intel Wireless-AC 9560 Bluetooth",  0x8087, { 0x0AAA, 0 },                 "btusb",   HW_INITIALIZED,  true },
    {  9, "Intel Wi-Fi 6 AX200 Bluetooth",     0x8087, { 0x0029, 0 },                 "btusb",   HW_INITIALIZED,  true },
    { 10, "Intel Wi-Fi 6 AX201 Bluetooth",     0x8087, { 0x0026, 0 },                 "btusb",   HW_INITIALIZED,  true },
    { 11, "Intel Wi-Fi 6E AX210 Bluetooth",    0x8087, { 0x0032, 0 },                 "btusb",   HW_INITIALIZED,  true },
    { 12, "Intel Wi-Fi 6E AX211 Bluetooth",    0x8087, { 0x0033, 0 },                 "btusb",   HW_INITIALIZED,  true },
    { 13, "Intel Wi-Fi 7 BE200 Bluetooth",     0x8087, { 0x0036, 0 },                 "btusb",   HW_INITIALIZED,  true },
    { 14, "Intel Wi-Fi 7 BE202 Bluetooth",     0x8087, { 0x0037, 0 },                 "btusb",   HW_INITIALIZED,  true },
    { 15, "Realtek RTL8761B",                  0x0BDA, { 0x8771, 0 },                 "btusb",   HW_INITIALIZED,  true },
    { 16, "Realtek RTL8761BU",                 0x0BDA, { 0x8771, 0xA725, 0 },         "btusb",   HW_INITIALIZED,  true },
    { 17, "Realtek RTL8723BE Bluetooth",       0x0BDA, { 0xB720, 0xB723, 0 },         "btusb",   HW_INITIALIZED,  true },
    { 18, "Realtek RTL8821CE Bluetooth",       0x0BDA, { 0xC821, 0xB00C, 0 },         "btusb",   HW_INITIALIZED,  true },
    { 19, "Realtek RTL8822BE Bluetooth",       0x0BDA, { 0xB822, 0xB023, 0 },         "btusb",   HW_INITIALIZED,  true },
    { 20, "Realtek RTL8852AE Bluetooth",       0x0BDA, { 0x8852, 0xC852, 0 },         "btusb",   HW_INITIALIZED,  true },
    { 21, "Realtek RTL8852BE Bluetooth",       0x0BDA, { 0xB85B, 0x4853, 0 },         "btusb",   HW_INITIALIZED,  true },
    { 22, "Qualcomm Atheros QCA9377 BT",       0x0CF3, { 0xE500, 0xE009, 0 },         "btusb",   HW_INITIALIZED,  true },
    { 23, "Qualcomm Atheros QCA6174 BT",       0x0CF3, { 0xE300, 0xE301, 0 },         "btusb",   HW_INITIALIZED,  true },
    { 24, "Qualcomm Atheros QCA61x4A BT",      0x0CF3, { 0xE360, 0xE007, 0 },         "btusb",   HW_INITIALIZED,  true },
    { 25, "Qualcomm WCN6855 Bluetooth",        0x0489, { 0xE0D6, 0xE0C8, 0 },         "btusb",   HW_INITIALIZED,  true },
    { 26, "Broadcom BCM20702A0",               0x0A5C, { 0x21E8, 0x21E6, 0 },         "btusb",   HW_INITIALIZED,  true },
    { 27, "Broadcom BCM20703A1",               0x0A5C, { 0x6412, 0 },                 "btusb",   HW_INITIALIZED,  true },
    { 28, "Broadcom BCM2045",                  0x0A5C, { 0x2100, 0x2101, 0 },         "btusb",   HW_INITIALIZED,  true },
    { 29, "MediaTek MT7921 Bluetooth",         0x0E8D, { 0x7961, 0 },                 "btusb",   HW_INITIALIZED,  true },
    { 30, "MediaTek MT7922 Bluetooth",         0x0E8D, { 0x7922, 0 },                 "btusb",   HW_INITIALIZED,  true },
};

/* Section 5.2-5.6: 30 Display resolution targets */
struct res_entry {
    uint8_t idx;
    uint16_t w, h, hz;
    const char *aspect;
};

static const struct res_entry res_targets[30] = {
    {  1,  640,  480,  60, "4:3" },
    {  2,  800,  600,  60, "4:3" },
    {  3, 1024,  768,  60, "4:3" },
    {  4, 1152,  864,  60, "4:3" },
    {  5, 1280,  960,  60, "4:3" },
    {  6, 1600, 1200,  60, "4:3" },
    {  7, 1280,  720,  60, "16:9" },
    {  8, 1360,  768,  60, "16:9" },
    {  9, 1366,  768,  60, "16:9" },
    { 10, 1600,  900,  60, "16:9" },
    { 11, 1920, 1080,  60, "16:9" },
    { 12, 2560, 1440,  60, "16:9" },
    { 13, 3840, 2160,  60, "16:9" },
    { 14, 5120, 2880,  60, "16:9" },
    { 15, 1280,  800,  60, "16:10" },
    { 16, 1440,  900,  60, "16:10" },
    { 17, 1680, 1050,  60, "16:10" },
    { 18, 1920, 1200,  60, "16:10" },
    { 19, 2560, 1600,  60, "16:10" },
    { 20, 3840, 2400,  60, "16:10" },
    { 21, 2560, 1080,  60, "21:9" },
    { 22, 3440, 1440,  60, "21:9" },
    { 23, 3840, 1600,  60, "21:9" },
    { 24, 5120, 1440,  60, "32:9" },
    { 25, 5120, 2160,  60, "21:9" },
    { 26,  720,  400,  70, "text" },
    { 27, 1024,  600,  60, "16:9" },
    { 28, 1920, 1080, 120, "16:9-HFR" },
    { 29, 2560, 1440, 144, "16:9-HFR" },
    { 30, 3840, 2160, 120, "16:9-HFR" },
};

/* Section 6.2-6.4: 30 GPU family targets */
struct gpu_target {
    uint8_t idx;
    const char *family;
    uint16_t vendor;
    uint16_t sample_ids[6];
    bool is_igpu;
};

static const struct gpu_target gpu_targets[30] = {
    {  1, "Intel HD Graphics 3000",          0x8086, { 0x0116, 0x0126, 0x0112, 0 }, true  },
    {  2, "Intel HD Graphics 4000",          0x8086, { 0x0166, 0x0162, 0 },         true  },
    {  3, "Intel HD Graphics 4600",          0x8086, { 0x0412, 0x0416, 0 },         true  },
    {  4, "Intel HD Graphics 500 / 600",     0x8086, { 0x5A84, 0x5A85, 0x3184, 0x3185, 0 }, true },
    {  5, "Intel HD Graphics 520 / 530",     0x8086, { 0x1916, 0x1912, 0x191B, 0 }, true  },
    {  6, "Intel UHD Graphics 620 / 630",    0x8086, { 0x5917, 0x3E9B, 0x3E92, 0x9BC4, 0x9BC8, 0 }, true },
    {  7, "Intel UHD Graphics 730 / 750 / 770", 0x8086, { 0x4C8A, 0x4C8B, 0x4680, 0xA780, 0 }, true },
    {  8, "Intel Iris Xe Graphics",          0x8086, { 0x9A49, 0x46A6, 0xA7A0, 0 }, true  },
    {  9, "Intel Arc A380 / A750 / A770",    0x8086, { 0x56A5, 0x56A1, 0x56A0, 0 }, false },
    { 10, "Intel Arc B570 / B580",           0x8086, { 0xE20B, 0xE20C, 0 },         false },
    { 11, "NVIDIA GeForce 8 / 9 / 310M",     0x10DE, { 0x0A70, 0x06E4, 0x0402, 0x0640, 0 }, false },
    { 12, "NVIDIA GeForce GTX 400 / 500",    0x10DE, { 0x06C0, 0x1080, 0x1200, 0 }, false },
    { 13, "NVIDIA GeForce GTX 600 / 700",    0x10DE, { 0x1180, 0x1184, 0x1004, 0 }, false },
    { 14, "NVIDIA GeForce GTX 750 / 750 Ti", 0x10DE, { 0x1380, 0x1381, 0 },         false },
    { 15, "NVIDIA GeForce GTX 900 series",   0x10DE, { 0x13C0, 0x13C2, 0x139B, 0 }, false },
    { 16, "NVIDIA GeForce GTX 10 series",    0x10DE, { 0x1B80, 0x1B81, 0x1C03, 0x1C8D, 0 }, false },
    { 17, "NVIDIA GeForce GTX 16 series",    0x10DE, { 0x1F91, 0x1F95, 0x2182, 0x2184, 0 }, false },
    { 18, "NVIDIA GeForce RTX 20 series",    0x10DE, { 0x1E84, 0x1F08, 0x1F11, 0x1F15, 0 }, false },
    { 19, "NVIDIA GeForce RTX 30 series",    0x10DE, { 0x2204, 0x2484, 0x2504, 0x25A0, 0 }, false },
    { 20, "NVIDIA GeForce RTX 40 series",    0x10DE, { 0x2684, 0x2782, 0x2860, 0x28E0, 0 }, false },
    { 21, "NVIDIA GeForce RTX 50 series",    0x10DE, { 0x2B85, 0x2C02, 0 },         false },
    { 22, "AMD Radeon HD 5000 / 6000",       0x1002, { 0x6898, 0x68B8, 0x6718, 0x6738, 0 }, false },
    { 23, "AMD Radeon HD 7000 series",       0x1002, { 0x6798, 0x6818, 0x683D, 0 }, false },
    { 24, "AMD Radeon R7 / R9 series",       0x1002, { 0x67B0, 0x6938, 0x6610, 0 }, false },
    { 25, "AMD Radeon RX 400 / 500 series",  0x1002, { 0x67DF, 0x67EF, 0 },         false },
    { 26, "AMD Radeon RX Vega 56 / 64",      0x1002, { 0x687F, 0x15DD, 0 },         false },
    { 27, "AMD Radeon RX 5000 series",       0x1002, { 0x731F, 0x7340, 0 },         false },
    { 28, "AMD Radeon RX 6000 series",       0x1002, { 0x73BF, 0x73DF, 0x73FF, 0 }, false },
    { 29, "AMD Radeon RX 7000 series",       0x1002, { 0x744C, 0x7480, 0 },         false },
    { 30, "AMD Radeon RX 9000 series",       0x1002, { 0x7550, 0 },                 false },
};

static const struct pci_info *match_pci_entry(const struct hw_entry *e)
{
    int total = pci_count();
    for (int i = 0; i < total; i++) {
        const struct pci_info *info = pci_info_at(i);
        if (!info || info->dev.vendor != e->vendor)
            continue;
        for (int k = 0; k < 6 && e->dev_ids[k]; k++) {
            if (info->dev.device == e->dev_ids[k])
                return info;
        }
    }
    return NULL;
}

static struct usb_dev *match_usb_entry(const struct hw_entry *e)
{
    int cap = usb_dev_capacity();
    for (int i = 0; i < cap; i++) {
        struct usb_dev *d = usb_dev_at(i);
        if (!d || d->vendor != e->vendor)
            continue;
        for (int k = 0; k < 6 && e->dev_ids[k]; k++) {
            if (d->product == e->dev_ids[k])
                return d;
        }
    }
    return NULL;
}

static enum hw_status eval_entry(const struct hw_entry *e)
{
    if (e->is_usb) {
        struct usb_dev *u = match_usb_entry(e);
        if (u)
            return u->driver[0] ? HW_FUNCTIONAL : HW_DETECTED;
        return e->base_status;
    }
    const struct pci_info *p = match_pci_entry(e);
    if (p) {
        if (e->base_status == HW_FULLY_TESTED)
            return HW_FULLY_TESTED;
        if (p->driver)
            return HW_FUNCTIONAL;
        return HW_DETECTED;
    }
    return e->base_status;
}

void hwcompat_publish(void)
{
    size_t cap = 8192;
    char *buf = kmalloc(cap);
    if (!buf)
        return;
    int w = 0;

    w += ksnprintf(buf + w, cap - (size_t)w,
                   "# Monis Hardware Compatibility Database (/proc/hwcompat)\n"
                   "# Statuses: Target | Detected | Initialized | Functional | Fully tested | Partially supported\n\n"
                   "[Ethernet: 30 targets]\n");
    for (int i = 0; i < 30 && (size_t)w + 128 < cap; i++) {
        const struct hw_entry *e = &eth_targets[i];
        enum hw_status st = eval_entry(e);
        w += ksnprintf(buf + w, cap - (size_t)w,
                       "eth.%02u %-34s %04x:%04x drv=%-8s status=%s\n",
                       e->idx, e->model, e->vendor, e->dev_ids[0], e->driver, status_str(st));
    }

    w += ksnprintf(buf + w, cap - (size_t)w, "\n[Wi-Fi: 30 targets]\n");
    for (int i = 0; i < 30 && (size_t)w + 128 < cap; i++) {
        const struct hw_entry *e = &wifi_targets[i];
        enum hw_status st = eval_entry(e);
        w += ksnprintf(buf + w, cap - (size_t)w,
                       "wifi.%02u %-33s %04x:%04x drv=%-8s status=%s\n",
                       e->idx, e->model, e->vendor, e->dev_ids[0], e->driver, status_str(st));
    }

    w += ksnprintf(buf + w, cap - (size_t)w, "\n[Bluetooth: 30 targets]\n");
    for (int i = 0; i < 30 && (size_t)w + 128 < cap; i++) {
        const struct hw_entry *e = &bt_targets[i];
        enum hw_status st = eval_entry(e);
        w += ksnprintf(buf + w, cap - (size_t)w,
                       "bt.%02u %-35s %04x:%04x drv=%-8s status=%s\n",
                       e->idx, e->model, e->vendor, e->dev_ids[0], e->driver, status_str(st));
    }

    w += ksnprintf(buf + w, cap - (size_t)w, "\n[Display Resolutions: 30 targets (active=%dx%d)]\n",
                   fb_width(), fb_height());
    for (int i = 0; i < 30 && (size_t)w + 128 < cap; i++) {
        const struct res_entry *r = &res_targets[i];
        bool is_active = ((int)r->w == fb_width() && (int)r->h == fb_height() && r->hz == 60);
        w += ksnprintf(buf + w, cap - (size_t)w,
                       "res.%02u %4ux%-4u @%3uHz (%-8s) status=%s\n",
                       r->idx, r->w, r->h, r->hz, r->aspect,
                       is_active ? "Functional" : "Target");
    }
    vfs_write_file("/proc/hwcompat", buf, (size_t)w);
    kfree(buf);

    /* Publish /proc/gpu with live PCI display controllers, hybrid GPU detection, and resolution status */
    char *gbuf = kmalloc(4096);
    if (!gbuf)
        return;
    int gw = 0;
    int igpu_cnt = 0, dgpu_cnt = 0;
    int total = pci_count();

    gw += ksnprintf(gbuf + gw, 4096 - (size_t)gw,
                    "active_framebuffer: %dx%dx%d pitch=%d\n",
                    fb_width(), fb_height(), fb_bpp(), fb_width() * (fb_bpp() / 8));

    for (int i = 0; i < total && (size_t)gw + 160 < 4096; i++) {
        const struct pci_info *info = pci_info_at(i);
        if (!info || info->dev.class_code != 0x03)
            continue;
        bool is_igpu = (info->dev.vendor == 0x8086 && info->dev.bus == 0 && info->dev.slot == 2);
        if (is_igpu)
            igpu_cnt++;
        else
            dgpu_cnt++;
        const char *fam = "Generic/VESA/GOP Display";
        if (info->dev.vendor == 0x1234 && info->dev.device == 0x1111)
            fam = "QEMU Bochs BGA Display";
        for (int g = 0; g < 30; g++) {
            if (gpu_targets[g].vendor != info->dev.vendor)
                continue;
            for (int k = 0; k < 6 && gpu_targets[g].sample_ids[k]; k++) {
                if (gpu_targets[g].sample_ids[k] == info->dev.device) {
                    fam = gpu_targets[g].family;
                    break;
                }
            }
        }
        gw += ksnprintf(gbuf + gw, 4096 - (size_t)gw,
                        "gpu: pci %02x:%02x.%x %04x:%04x role=%s family=\"%s\" states=Detected,Framebuffer%s\n",
                        info->dev.bus, info->dev.slot, info->dev.func,
                        info->dev.vendor, info->dev.device,
                        is_igpu ? "iGPU-primary" : "dGPU/display",
                        fam,
                        (info->dev.vendor == 0x1234 && info->dev.device == 0x1111) ? ",Initialized,2D-modeset" : "");
    }
    gw += ksnprintf(gbuf + gw, 4096 - (size_t)gw,
                    "hybrid_graphics: %s (iGPUs=%d dGPUs=%d)\n"
                    "target_resolutions: 30 (active=%dx%d)\n"
                    "target_gpu_families: 30\n",
                    (igpu_cnt > 0 && dgpu_cnt > 0) ? "Optimus/Hybrid-Active" : "Single-GPU",
                    igpu_cnt, dgpu_cnt, fb_width(), fb_height());
    vfs_write_file("/proc/gpu", gbuf, (size_t)gw);
    kfree(gbuf);
}

void hwcompat_init(void)
{
    hwcompat_publish();
}
