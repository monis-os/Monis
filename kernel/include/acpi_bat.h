#pragma once
#include "types.h"

struct acpi_bat_ops {
    int (*ec_read)(uint8_t addr);
    uint32_t (*io_read)(uint16_t port, int width_bytes);
};

struct acpi_bat_result {
    bool valid;
    bool ac_known;
    bool ac_online;
    bool bat_present;
    bool charging;
    bool discharging;
    int percent;          /* 0..100 or -1 if unknown */
    uint32_t rem_cap;
    uint32_t full_cap;
    uint32_t bst_state;
};

/* Scan DSDT (+ optional SSDTs) for ACPI0003 (AC) and PNP0C0A (Battery). */
void acpi_bat_init(const void *dsdt, uint32_t dsdt_len,
                   const void *const *ssdts, const uint32_t *ssdt_lens, int nssdt,
                   const struct acpi_bat_ops *ops);

/* Evaluate _PSR, _STA, _BIF/_BIX, _BST using real EC/IO reads. */
bool acpi_bat_poll(struct acpi_bat_result *out);
