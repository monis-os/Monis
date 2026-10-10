#pragma once
#include "types.h"

/* ACPI support: table discovery, S5 soft-off, reset register, CPU count.
 * rsdp: pointer to an RSDP copy (from the Multiboot2 ACPI tag) or NULL to scan
 * the EBDA and the BIOS area 0xE0000-0xFFFFF. Never panics; logs one line. */
void acpi_init(const void *rsdp);
bool acpi_available(void);
/* Enter S5 (soft off). Returns false if unsupported or the machine is still running. */
bool acpi_poweroff(void);
/* Reset via the FADT reset register (ACPI 2.0+). Returns false if unsupported. */
bool acpi_reset(void);
/* Number of enabled CPUs in the MADT, 0 if unknown. */
int acpi_cpu_count(void);
const void *acpi_madt_table(uint32_t *len);
/* WP-295: the MCFG table (PCIe ECAM windows) or NULL */
const void *acpi_mcfg_table(uint32_t *len);
