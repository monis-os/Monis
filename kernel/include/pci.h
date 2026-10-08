#pragma once
#include "types.h"

struct pci_dev {
    uint8_t bus, slot, func;
    uint16_t vendor, device;
    uint8_t class_code, subclass, prog_if;
};

uint32_t pci_read32(const struct pci_dev *d, uint8_t off);
uint16_t pci_read16(const struct pci_dev *d, uint8_t off);
uint8_t pci_read8(const struct pci_dev *d, uint8_t off);
void pci_write32(const struct pci_dev *d, uint8_t off, uint32_t v);
void pci_write16(const struct pci_dev *d, uint8_t off, uint16_t v);
void pci_write8(const struct pci_dev *d, uint8_t off, uint8_t v);
int pci_find_class(uint8_t cls, uint8_t sub, uint8_t prog_if, struct pci_dev *out, int max);
uint64_t pci_bar(const struct pci_dev *d, int index);
uint64_t pci_bar_size(const struct pci_dev *d, int index);
void pci_enable_dma(const struct pci_dev *d);

/* Hardware report (WP-212): every PCI function seen at boot, who claimed it. */
struct pci_info {
    struct pci_dev dev;
    uint16_t sub_vendor, sub_device;
    const char *driver;                         /* NULL = no driver */
};
void pci_scan(void);                            /* idempotent */
int pci_count(void);
const struct pci_info *pci_info_at(int i);
void pci_claim(const struct pci_dev *d, const char *driver);
const char *pci_class_name(uint8_t cls, uint8_t sub);
void pci_report(void);                          /* log the table and write /proc/pci */
