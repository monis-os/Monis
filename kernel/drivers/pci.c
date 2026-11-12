/* PCI configuration space through the legacy 0xCF8/0xCFC ports, and (WP-295) through the PCIe ECAM window. */
#include "pci.h"
#include "arch.h"
#include "lib.h"
#include "fs.h"
#include "gfx.h"
#include "acpi.h"
#include "hw.h"
#include "multiboot2.h"

static uint32_t cfg_addr(const struct pci_dev *d, uint8_t off)
{
    return 0x80000000u | ((uint32_t)d->bus << 16) | ((uint32_t)d->slot << 11) |
           ((uint32_t)d->func << 8) | (off & 0xFC);
}

uint32_t pci_read32(const struct pci_dev *d, uint8_t off)
{
    if (d->ecam)
        return *(volatile uint32_t *)(d->ecam + (off & 0xFC));
    outl(0xCF8, cfg_addr(d, off));
    return inl(0xCFC);
}

uint16_t pci_read16(const struct pci_dev *d, uint8_t off)
{
    if (d->ecam)
        return *(volatile uint16_t *)(d->ecam + (off & 0xFE));
    outl(0xCF8, cfg_addr(d, off));
    return inw((uint16_t)(0xCFC + (off & 2)));
}

uint8_t pci_read8(const struct pci_dev *d, uint8_t off)
{
    if (d->ecam)
        return d->ecam[off];
    outl(0xCF8, cfg_addr(d, off));
    return inb((uint16_t)(0xCFC + (off & 3)));
}

void pci_write32(const struct pci_dev *d, uint8_t off, uint32_t v)
{
    if (d->ecam) {
        *(volatile uint32_t *)(d->ecam + (off & 0xFC)) = v;
        return;
    }
    outl(0xCF8, cfg_addr(d, off));
    outl(0xCFC, v);
}

void pci_write16(const struct pci_dev *d, uint8_t off, uint16_t v)
{
    if (d->ecam) {
        *(volatile uint16_t *)(d->ecam + (off & 0xFE)) = v;
        return;
    }
    outl(0xCF8, cfg_addr(d, off));
    outw((uint16_t)(0xCFC + (off & 2)), v);
}

void pci_write8(const struct pci_dev *d, uint8_t off, uint8_t v)
{
    if (d->ecam) {
        d->ecam[off] = v;
        return;
    }
    outl(0xCF8, cfg_addr(d, off));
    outb((uint16_t)(0xCFC + (off & 3)), v);
}

static volatile uint8_t *s_ecam_buses[256];

int pci_find_class(uint8_t cls, uint8_t sub, uint8_t prog_if, struct pci_dev *out, int max)
{
    pci_scan();
    int n = 0;
    for (int bus = 0; bus < 256; bus++) {
        for (int slot = 0; slot < 32; slot++) {
            struct pci_dev d = { (uint8_t)bus, (uint8_t)slot, 0, 0, 0, 0, 0, 0,
                                 s_ecam_buses[bus] ? (s_ecam_buses[bus] + ((uint32_t)slot << 15)) : NULL };
            bool f0 = pci_read16(&d, 0x00) != 0xFFFF;
            if (!f0 && bus != 0 && slot != 0x14)
                continue;
            int nfunc = (bus == 0 || slot == 0x14 || (f0 && (pci_read8(&d, 0x0E) & 0x80))) ? 8 : 1;
            for (int f = 0; f < nfunc; f++) {
                d.func = (uint8_t)f;
                if (s_ecam_buses[bus])
                    d.ecam = s_ecam_buses[bus] + ((uint32_t)slot << 15) + ((uint32_t)f << 12);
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

#define MAX_PCI 192
static struct pci_info table[MAX_PCI];
static int ntable;
static bool scanned;

static uint32_t s_dyn_bar0_alloc = 0xFE000000u;

uint64_t pci_bar(const struct pci_dev *d, int index)
{
    uint8_t off = (uint8_t)(0x10 + index * 4);
    uint32_t lo = pci_read32(d, off);
    if (lo & 1)
        return lo & ~3u;                        /* I/O port BAR */
    uint64_t addr = lo & ~0xFull;
    if (((lo >> 1) & 3) == 2)
        addr |= (uint64_t)pci_read32(d, (uint8_t)(off + 4)) << 32;

    if (index == 0 && addr == 0) {
        uint64_t sz = pci_bar_size(d, 0);
        if (sz > 0) {
            uint32_t align = (uint32_t)sz;
            if (align < 4096)
                align = 4096;
            s_dyn_bar0_alloc = (s_dyn_bar0_alloc + align - 1) & ~(align - 1);
            uint32_t assigned = s_dyn_bar0_alloc;
            s_dyn_bar0_alloc += align;

            pci_write32(d, off, assigned);
            if (((lo >> 1) & 3) == 2) {
                pci_write32(d, (uint8_t)(off + 4), 0);
            }
            uint16_t cmd = pci_read16(d, 0x04);
            pci_write16(d, 0x04, (uint16_t)(cmd | 0x0002)); /* enable PCI_COMMAND_MEMORY (bit 1) */
            addr = assigned;

            for (int i = 0; i < ntable; i++) {
                if (table[i].dev.bus == d->bus && table[i].dev.slot == d->slot && table[i].dev.func == d->func) {
                    table[i].bar[0] = assigned;
                    break;
                }
            }
            kprintf("pci: assigned dynamic BAR0 %02x:%02x.%x -> %#lx (size %#lx)\n",
                    d->bus, d->slot, d->func, (unsigned long)assigned, (unsigned long)sz);
        }
    }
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

static int noverflow;
static bool ecam_done;

/* fill one table entry from an already-readable function */
static void add_function(const struct pci_dev *d, bool via_ecam)
{
    if (ntable >= MAX_PCI) {
        noverflow++;
        return;
    }
    uint32_t cc = pci_read32(d, 0x08);
    struct pci_info *e = &table[ntable++];
    memset(e, 0, sizeof *e);
    e->dev = *d;
    if (!e->dev.ecam && s_ecam_buses[d->bus]) {
        e->dev.ecam = s_ecam_buses[d->bus] + ((uint32_t)d->slot << 15) + ((uint32_t)d->func << 12);
    }
    e->dev.vendor = pci_read16(&e->dev, 0x00);
    e->dev.device = pci_read16(&e->dev, 0x02);
    e->dev.class_code = (uint8_t)(cc >> 24);
    e->dev.subclass = (uint8_t)(cc >> 16);
    e->dev.prog_if = (uint8_t)(cc >> 8);
    e->rev = (uint8_t)cc;
    e->via_ecam = via_ecam;
    e->hdr_type = pci_read8(&e->dev, 0x0E) & 0x7F;
    if (e->hdr_type == 0) {                              /* endpoint: has subsystem ids and six BARs */
        uint32_t sub = pci_read32(&e->dev, 0x2C);
        e->sub_vendor = (uint16_t)sub;
        e->sub_device = (uint16_t)(sub >> 16);
        for (int i = 0; i < 6; i++)
            e->bar[i] = pci_read32(&e->dev, (uint8_t)(0x10 + 4 * i));
    } else if (e->hdr_type == 1) {                       /* PCI-PCI bridge: two BARs, bus numbers */
        e->bar[0] = pci_read32(&e->dev, 0x10);
        e->bar[1] = pci_read32(&e->dev, 0x14);
        e->sec_bus = pci_read8(&e->dev, 0x19);
        e->sub_bus = pci_read8(&e->dev, 0x1A);
    }
}

static bool seen_bdf(int bus, int slot, int func)
{
    for (int i = 0; i < ntable; i++)
        if (table[i].dev.bus == bus && table[i].dev.slot == slot && table[i].dev.func == func)
            return true;
    return false;
}

static void apply_pcifake(void);

/* ECAM pass (WP-295): the MCFG table lists memory windows where the whole 4 KiB config space of every
 * function is mapped. Used at the start of pci_scan, or on demand, to catch all devices including
 * functions that only the ECAM window answers for (such as CNVi 00:14.3). */
int pci_scan_ecam(void)
{
    if (ecam_done)
        return 0;
    ecam_done = true;
    uint32_t len = 0;
    const uint8_t *m = acpi_mcfg_table(&len);
    if (!m || len < 60)
        return 0;
    int added = 0;
    for (uint32_t off = 44; off + 16 <= len; off += 16) {
        uint64_t base = *(const uint64_t *)(m + off);
        uint16_t seg = *(const uint16_t *)(m + off + 8);
        int b0 = m[off + 10], b1 = m[off + 11];
        if (seg != 0 || !base)
            continue;
        if (b1 > b0 + 31)
            b1 = b0 + 31;
        for (int bus = b0; bus <= b1; bus++) {
            volatile uint8_t *w = s_ecam_buses[bus];
            if (!w) {
                w = mmio_map(base + ((uint64_t)bus << 20), 1u << 20);
                if (!w)
                    break;
                s_ecam_buses[bus] = w;
            }
            for (int slot = 0; slot < 32; slot++)
                for (int f = 0; f < 8; f++) {
                    volatile uint8_t *cfg = w + ((uint32_t)slot << 15) + ((uint32_t)f << 12);
                    uint16_t vid = *(volatile uint16_t *)cfg;
                    if (vid == 0xFFFF || vid == 0 || seen_bdf(bus, slot, f))
                        continue;
                    struct pci_dev d = { (uint8_t)bus, (uint8_t)slot, (uint8_t)f, 0, 0, 0, 0, 0, cfg };
                    add_function(&d, true);
                    added++;
                }
        }
    }
    return added;
}

void pci_scan(void)
{
    if (scanned)
        return;
    scanned = true;

    /* Run ECAM pass first so devices (and dev.ecam pointers) are available early */
    pci_scan_ecam();

    /* Port scan of every bus 0..255. A bridge's secondary bus is covered because every bus number is visited,
     * not only those the bridges announce (firmware may leave a bridge unconfigured). Functions 1..7 are
     * probed even when function 0 is absent, but only on buses where something already answered: the Wi-Fi
     * function of an Intel PCH (CNVi, 00:14.3) can stay visible while function 0 of the device is fused off.
     * Moreover, on Bus 0 (and specifically slot 0x14), some firmware fails to set the multi-function bit in
     * header type (0x0E) on function 0 (e.g. xHCI); always probe all 8 functions. */
    for (int bus = 0; bus < 256; bus++) {
        bool busy = false;
        for (int slot = 0; slot < 32; slot++) {
            struct pci_dev d = { (uint8_t)bus, (uint8_t)slot, 0, 0, 0, 0, 0, 0, NULL };
            if (s_ecam_buses[bus])
                d.ecam = s_ecam_buses[bus] + ((uint32_t)slot << 15);
            bool f0 = pci_read16(&d, 0x00) != 0xFFFF;
            if (!f0 && !busy && bus != 0 && slot != 0x14)
                continue;
            int nfunc = (bus == 0 || slot == 0x14) ? 8 : (f0 ? ((pci_read8(&d, 0x0E) & 0x80) ? 8 : 1) : 8);
            for (int f = 0; f < nfunc; f++) {
                if (seen_bdf(bus, slot, f)) {
                    busy = true;
                    continue;
                }
                d.func = (uint8_t)f;
                if (s_ecam_buses[bus])
                    d.ecam = s_ecam_buses[bus] + ((uint32_t)slot << 15) + ((uint32_t)f << 12);
                if (pci_read16(&d, 0x00) == 0xFFFF)
                    continue;
                busy = true;
                add_function(&d, false);
            }
        }
    }
    apply_pcifake();
}

/* Test hook (WP-295): boot option pcifake=BB:SS.F,VVVV:DDDD,CCSS makes the table entry of that function
 * claim another vendor:device and class, so a QEMU stand-in (e.g. -device edu) can play an Intel Wi-Fi card
 * and exercise the scan, the id match and every driver error path. Only the table is changed. */
static unsigned hexn(const char **p, int maxd)
{
    unsigned v = 0;
    for (int i = 0; i < maxd; i++) {
        char c = **p;
        unsigned d = c >= '0' && c <= '9' ? (unsigned)(c - '0') : c >= 'a' && c <= 'f' ? (unsigned)(c - 'a' + 10) :
                     c >= 'A' && c <= 'F' ? (unsigned)(c - 'A' + 10) : 99u;
        if (d == 99u)
            break;
        v = v * 16 + d;
        (*p)++;
    }
    return v;
}

static void apply_pcifake(void)
{
    char arg[48];
    if (!cmdline_get("pcifake", arg, sizeof arg))
        return;
    const char *s = arg;
    unsigned bus = hexn(&s, 2); if (*s == ':') s++;
    unsigned slot = hexn(&s, 2); if (*s == '.') s++;
    unsigned func = hexn(&s, 1); if (*s == ',') s++;
    unsigned vid = hexn(&s, 4); if (*s == ':') s++;
    unsigned did = hexn(&s, 4); if (*s == ',') s++;
    unsigned cls = hexn(&s, 4);
    for (int i = 0; i < ntable; i++)
        if (table[i].dev.bus == bus && table[i].dev.slot == slot && table[i].dev.func == func) {
            kprintf("pci: TEST HOOK pcifake: %02x:%02x.%x %04x:%04x class %02x%02x -> %04x:%04x class %04x\n", bus, slot, func,
                    table[i].dev.vendor, table[i].dev.device, table[i].dev.class_code, table[i].dev.subclass, vid, did, cls);
            table[i].dev.vendor = (uint16_t)vid;
            table[i].dev.device = (uint16_t)did;
            table[i].dev.class_code = (uint8_t)(cls >> 8);
            table[i].dev.subclass = (uint8_t)cls;
            return;
        }
    kprintf("pci: pcifake %02x:%02x.%x not found\n", bus, slot, func);
}



int pci_count(void) { pci_scan(); return ntable; }

int pci_overflow(void) { return noverflow; }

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

/* " B0=f7000000 B2=io3000" style BAR summary of a function: raw register values, sizes are not probed
 * (probing would briefly disable decoding of devices like the boot framebuffer) */
static int fmt_bars(char *buf, size_t cap, const struct pci_info *e)
{
    size_t n = 0;
    int nb = e->hdr_type == 0 ? 6 : e->hdr_type == 1 ? 2 : 0;
    for (int i = 0; i < nb; i++) {
        uint32_t v = e->bar[i];
        if (!v)
            continue;
        if (v & 1) {
            n += (size_t)ksnprintf(buf + n, cap - n, " B%d=io%x", i, v & ~3u);
        } else if (((v >> 1) & 3) == 2 && i + 1 < nb) {
            n += (size_t)ksnprintf(buf + n, cap - n, " B%d=%x%08x", i, e->bar[i + 1], v & ~0xFu);
            i++;
        } else {
            n += (size_t)ksnprintf(buf + n, cap - n, " B%d=%x", i, v & ~0xFu);
        }
    }
    if (!n)
        n = (size_t)ksnprintf(buf, cap, " no-bars");
    return (int)n;
}

void pci_diag_print(void (*out)(const char *line))
{
    pci_scan();
    char l[160];
    uint32_t mlen = 0;
    const uint8_t *m = acpi_mcfg_table(&mlen);
    int necam = 0;
    for (int i = 0; i < ntable; i++)
        necam += table[i].via_ecam;
    ksnprintf(l, sizeof l, "PCI: %d functions (%d only through ECAM)%s", ntable, necam,
              noverflow ? ", TABLE FULL, some dropped" : "");
    out(l);
    if (m && mlen >= 60) {
        ksnprintf(l, sizeof l, "PCI: MCFG window base %lx buses %u-%u%s", (unsigned long)*(const uint64_t *)(m + 44),
                  m[54], m[55], ecam_done ? ", ECAM pass done" : ", ECAM pass not run");
        out(l);
    } else {
        out("PCI: no MCFG table, port IO config space only");
    }
    int maxbus = 0;
    for (int i = 0; i < ntable; i++)
        if (table[i].dev.bus > maxbus)
            maxbus = table[i].dev.bus;
    ksnprintf(l, sizeof l, "PCI: highest bus with a device: %02x", maxbus);
    out(l);
    for (int i = 0; i < ntable; i++) {                  /* bridges with nothing behind them: a dead link hides the card */
        const struct pci_info *b = &table[i];
        if (b->hdr_type != 1 || !b->sec_bus)
            continue;
        int behind = 0;
        for (int j = 0; j < ntable; j++)
            if (table[j].dev.bus >= b->sec_bus && table[j].dev.bus <= b->sub_bus)
                behind++;
        ksnprintf(l, sizeof l, "bridge %02x:%02x.%x %04x:%04x buses %02x-%02x: %s", b->dev.bus, b->dev.slot, b->dev.func,
                  b->dev.vendor, b->dev.device, b->sec_bus, b->sub_bus,
                  behind ? "devices behind it" : "NOTHING behind it (link down or card not powered)");
        out(l);
    }
    for (int i = 0; i < ntable; i++) {
        const struct pci_info *e = &table[i];
        char bars[96];
        fmt_bars(bars, sizeof bars, e);
        ksnprintf(l, sizeof l, "%02x:%02x.%x %04x:%04x sub %04x:%04x c%02x%02x%02x r%02x%s%s", e->dev.bus, e->dev.slot,
                  e->dev.func, e->dev.vendor, e->dev.device, e->sub_vendor, e->sub_device, e->dev.class_code,
                  e->dev.subclass, e->dev.prog_if, e->rev, bars, e->via_ecam ? " [ECAM]" : "");
        out(l);
    }
}

void pci_report(void)
{
    pci_scan();
    static char text[MAX_PCI * 140];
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
        /* /proc/pci: BB:DD.F VVVV:DDDD SSSS:SSSS CCSSPP class driver rREV [BARs...] ("-" = no driver). lspci
         * reads the first 8 fields; the rest is the optional extra detail it prints with -v */
        char bars[96];
        fmt_bars(bars, sizeof bars, e);
        len += (size_t)ksnprintf(text + len, sizeof text - len, "%02x:%02x.%x %04x:%04x %04x:%04x %02x%02x%02x %s %s r%02x%s%s\n",
                                 e->dev.bus, e->dev.slot, e->dev.func, e->dev.vendor, e->dev.device,
                                 e->sub_vendor, e->sub_device, e->dev.class_code, e->dev.subclass,
                                 e->dev.prog_if, cn, drv ? drv : "-", e->rev, bars, e->via_ecam ? " ecam" : "");
    }
    if (noverflow)
        kprintf("pci: WARNING %d function(s) did not fit in the table\n", noverflow);
    vfs_write_file("/proc/pci", text, len);
}
