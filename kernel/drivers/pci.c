/* PCI configuration space through the legacy 0xCF8/0xCFC ports. */
#include "pci.h"
#include "arch.h"
#include "lib.h"
#include "fs.h"
#include "gfx.h"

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

uint64_t pci_bar_size(const struct pci_dev *d, int index)
{
    uint8_t off = (uint8_t)(0x10 + index * 4);
    uint16_t cmd = pci_read16(d, 0x04);
    uint32_t lo = pci_read32(d, off);
    if (lo & 1)
        return 0;
    bool is64 = ((lo >> 1) & 3) == 2;
    uint32_t hi = is64 ? pci_read32(d, (uint8_t)(off + 4)) : 0;
    pci_write16(d, 0x04, (uint16_t)(cmd & ~0x0003));   /* no decoding while the BAR holds all-ones */
    pci_write32(d, off, 0xFFFFFFFF);
    uint32_t mlo = pci_read32(d, off);
    uint32_t mhi = 0xFFFFFFFF;
    if (is64) {
        pci_write32(d, (uint8_t)(off + 4), 0xFFFFFFFF);
        mhi = pci_read32(d, (uint8_t)(off + 4));
        pci_write32(d, (uint8_t)(off + 4), hi);
    }
    pci_write32(d, off, lo);
    pci_write16(d, 0x04, cmd);
    uint64_t mask = ((uint64_t)mhi << 32) | (mlo & ~0xFull);
    if (!(mask & 0xFFFFFFF0ull))
        return 0;
    return ~mask + 1;
}

void pci_enable_dma(const struct pci_dev *d)
{
    uint16_t cmd = pci_read16(d, 0x04);
    cmd |= 0x0006;                              /* memory space + bus master */
    cmd |= 0x0400;                              /* no legacy interrupts: we poll */
    pci_write16(d, 0x04, cmd);
}

/* ---- hardware report ---- */

#define MAX_PCI 96
static struct pci_info table[MAX_PCI];
static int ntable;
static bool scanned;

const char *pci_class_name(uint8_t cls, uint8_t sub)
{
    switch (cls) {
    case 0x00: return "unclassified";
    case 0x01:
        return sub == 0x01 ? "storage/ide" : sub == 0x06 ? "storage/sata" : sub == 0x08 ? "storage/nvme" :
               sub == 0x00 ? "storage/scsi" : sub == 0x05 ? "storage/ata" : "storage";
    case 0x02:
        return sub == 0x00 ? "network/ethernet" : sub == 0x80 ? "network/wireless" : "network";
    case 0x03: return sub == 0x00 ? "display/vga" : "display";
    case 0x04: return sub == 0x01 ? "audio" : sub == 0x03 ? "audio/hda" : "multimedia";
    case 0x05: return "memory";
    case 0x06: return sub == 0x00 ? "bridge/host" : sub == 0x01 ? "bridge/isa" : sub == 0x04 ? "bridge/pci" : "bridge";
    case 0x07: return "communication";
    case 0x08: return "system";
    case 0x09: return "input";
    case 0x0C: return sub == 0x03 ? "usb" : sub == 0x05 ? "smbus" : sub == 0x00 ? "firewire" : "serial-bus";
    case 0x0D: return "wireless";
    default:   return "other";
    }
}

void pci_scan(void)
{
    if (scanned)
        return;
    scanned = true;
    for (int bus = 0; bus < 256; bus++) {
        for (int slot = 0; slot < 32; slot++) {
            struct pci_dev d = { (uint8_t)bus, (uint8_t)slot, 0, 0, 0, 0, 0, 0 };
            if (pci_read16(&d, 0x00) == 0xFFFF)
                continue;
            int nfunc = (pci_read8(&d, 0x0E) & 0x80) ? 8 : 1;
            for (int f = 0; f < nfunc && ntable < MAX_PCI; f++) {
                d.func = (uint8_t)f;
                uint16_t vendor = pci_read16(&d, 0x00);
                if (vendor == 0xFFFF)
                    continue;
                uint32_t cc = pci_read32(&d, 0x08);
                struct pci_info *e = &table[ntable++];
                e->dev = d;
                e->dev.vendor = vendor;
                e->dev.device = pci_read16(&d, 0x02);
                e->dev.class_code = (uint8_t)(cc >> 24);
                e->dev.subclass = (uint8_t)(cc >> 16);
                e->dev.prog_if = (uint8_t)(cc >> 8);
                if ((pci_read8(&d, 0x0E) & 0x7F) == 0) {     /* endpoint: has subsystem ids */
                    uint32_t sub = pci_read32(&d, 0x2C);
                    e->sub_vendor = (uint16_t)sub;
                    e->sub_device = (uint16_t)(sub >> 16);
                }
            }
        }
    }
}

int pci_count(void) { pci_scan(); return ntable; }

const struct pci_info *pci_info_at(int i)
{
    pci_scan();
    return i >= 0 && i < ntable ? &table[i] : NULL;
}

void pci_claim(const struct pci_dev *d, const char *driver)
{
    pci_scan();
    for (int i = 0; i < ntable; i++)
        if (table[i].dev.bus == d->bus && table[i].dev.slot == d->slot && table[i].dev.func == d->func)
            table[i].driver = driver;
}

void pci_report(void)
{
    pci_scan();
    static char text[MAX_PCI * 96];
    size_t len = 0;
    kprintf("pci: %d function%s\n", ntable, ntable == 1 ? "" : "s");
    for (int i = 0; i < ntable; i++) {
        const struct pci_info *e = &table[i];
        const char *drv = e->driver;
        if (!drv && e->dev.class_code == 0x03 && fb_present())
            drv = "boot-framebuffer";
        if (!drv && e->dev.class_code == 0x06)
            drv = "bridge";
        const char *cn = pci_class_name(e->dev.class_code, e->dev.subclass);
        kprintf("pci: %02x:%02x.%x %04x:%04x sub %04x:%04x class %02x%02x%02x %s, %s\n",
                e->dev.bus, e->dev.slot, e->dev.func, e->dev.vendor, e->dev.device,
                e->sub_vendor, e->sub_device, e->dev.class_code, e->dev.subclass, e->dev.prog_if, cn,
                drv ? drv : "no driver");
        /* /proc/pci: BB:DD.F VVVV:DDDD SSSS:SSSS CCSSPP class driver ("-" = none) */
        len += (size_t)ksnprintf(text + len, sizeof text - len, "%02x:%02x.%x %04x:%04x %04x:%04x %02x%02x%02x %s %s\n",
                                 e->dev.bus, e->dev.slot, e->dev.func, e->dev.vendor, e->dev.device,
                                 e->sub_vendor, e->sub_device, e->dev.class_code, e->dev.subclass,
                                 e->dev.prog_if, cn, drv ? drv : "-");
    }
    vfs_write_file("/proc/pci", text, len);
}
