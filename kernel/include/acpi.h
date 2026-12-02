#pragma once
#include "types.h"

/* ACPI support: table discovery, S5 soft-off, reset register, CPU count.
 * rsdp: pointer to an RSDP copy (from the Multiboot2 ACPI tag) or NULL to scan
 * the EBDA and the BIOS area 0xE0000-0xFFFFF. Never panics; logs one line. */
void acpi_init(const void *rsdp);
bool acpi_available(void);
/* Switch hardware from SMI/legacy mode to ACPI mode (SCI_EN active). */
bool acpi_enable_mode(void);
/* Enter S5 (soft off). Returns false if unsupported or the machine is still running. */
bool acpi_poweroff(void);
/* Reset via the FADT reset register (ACPI 2.0+). Returns false if unsupported. */
bool acpi_reset(void);
/* Number of enabled CPUs in the MADT, 0 if unknown. */
int acpi_cpu_count(void);
const void *acpi_madt_table(uint32_t *len);
/* Standard System Description Table (SDT) Header - 36 bytes */
struct PACKED acpi_sdt_hdr {
    char signature[4];
    uint32_t length;
    uint8_t revision;
    uint8_t checksum;
    char oem_id[6];
    char oem_table_id[8];
    uint32_t oem_revision;
    uint32_t creator_id;
    uint32_t creator_revision;
};

/* WP-295: the MCFG table (PCIe ECAM windows) or NULL */
const void *acpi_mcfg_table(uint32_t *len);
/* DSDT table or NULL */
const struct acpi_sdt_hdr *acpi_dsdt(uint32_t *len);
/* SSDT tables (0..acpi_ssdt_count()-1) */
int acpi_ssdt_count(void);
const struct acpi_sdt_hdr *acpi_ssdt(int idx, uint32_t *len);
/* ECDT EC I/O ports if present */
bool acpi_ecdt_ports(uint16_t *cmd_port, uint16_t *dat_port);
