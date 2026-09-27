/* PCI configuration space through the legacy 0xCF8/0xCFC ports. */
#include "pci.h"
#include "arch.h"

static uint32_t cfg_addr(const struct pci_dev *d, uint8_t off)
{
    return 0x80000000u | ((uint32_t)d->bus << 16) | ((uint32_t)d->slot << 11) |
           ((uint32_t)d->func << 8) | (off & 0xFC);
}

uint32_t pci_read32(const struct pci_dev *d, uint8_t off)
{
    outl(0xCF8, cfg_addr(d, off));
    return inl(0xCFC);
}

uint16_t pci_read16(const struct pci_dev *d, uint8_t off)
{
    outl(0xCF8, cfg_addr(d, off));
    return inw((uint16_t)(0xCFC + (off & 2)));
}

uint8_t pci_read8(const struct pci_dev *d, uint8_t off)
{
    outl(0xCF8, cfg_addr(d, off));
    return inb((uint16_t)(0xCFC + (off & 3)));
}

void pci_write32(const struct pci_dev *d, uint8_t off, uint32_t v)
{
    outl(0xCF8, cfg_addr(d, off));
    outl(0xCFC, v);
}

void pci_write16(const struct pci_dev *d, uint8_t off, uint16_t v)
{
    outl(0xCF8, cfg_addr(d, off));
    outw((uint16_t)(0xCFC + (off & 2)), v);
}

void pci_write8(const struct pci_dev *d, uint8_t off, uint8_t v)
{
    outl(0xCF8, cfg_addr(d, off));
    outb((uint16_t)(0xCFC + (off & 3)), v);
}

int pci_find_class(uint8_t cls, uint8_t sub, uint8_t prog_if, struct pci_dev *out, int max)
{
    int n = 0;
    for (int bus = 0; bus < 256; bus++) {
        for (int slot = 0; slot < 32; slot++) {
            struct pci_dev d = { (uint8_t)bus, (uint8_t)slot, 0, 0, 0, 0, 0, 0 };
            if (pci_read16(&d, 0x00) == 0xFFFF)
                continue;
            int nfunc = (pci_read8(&d, 0x0E) & 0x80) ? 8 : 1;
            for (int f = 0; f < nfunc; f++) {
                d.func = (uint8_t)f;
                uint16_t vendor = pci_read16(&d, 0x00);
                if (vendor == 0xFFFF)
                    continue;
                uint32_t cc = pci_read32(&d, 0x08);
                d.vendor = vendor;
                d.device = pci_read16(&d, 0x02);
                d.class_code = (uint8_t)(cc >> 24);
                d.subclass = (uint8_t)(cc >> 16);
                d.prog_if = (uint8_t)(cc >> 8);
                if (d.class_code == cls && d.subclass == sub && d.prog_if == prog_if && n < max)
                    out[n++] = d;
            }
        }
    }
    return n;
}

uint64_t pci_bar(const struct pci_dev *d, int index)
{
    uint8_t off = (uint8_t)(0x10 + index * 4);
    uint32_t lo = pci_read32(d, off);
    if (lo & 1)
        return lo & ~3u;                        /* I/O port BAR */
    uint64_t addr = lo & ~0xFull;
    if (((lo >> 1) & 3) == 2)
        addr |= (uint64_t)pci_read32(d, (uint8_t)(off + 4)) << 32;
    return addr;
}

void pci_enable_dma(const struct pci_dev *d)
{
    uint16_t cmd = pci_read16(d, 0x04);
    cmd |= 0x0006;                              /* memory space + bus master */
    cmd |= 0x0400;                              /* no legacy interrupts: we poll */
    pci_write16(d, 0x04, cmd);
}
