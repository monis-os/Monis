/*
 * Monis LinuxKPI PCI & IRQ Runtime.
 */
#include <linux/pci.h>
#include <linux/interrupt.h>
#include <linux/slab.h>
#include <linux/kernel.h>
#include <linux/string.h>

/* ---- Monis kernel PCI/MMIO/IRQ ABI ---- */
struct monis_pci_dev {
    uint8_t bus, slot, func;
    uint16_t vendor, device;
    uint8_t class_code, subclass, prog_if;
    volatile uint8_t *ecam;
};

struct monis_pci_info {
    struct monis_pci_dev dev;
    uint16_t sub_vendor, sub_device;
    const char *driver;
    uint32_t bar[6];
    uint8_t hdr_type, sec_bus, sub_bus, rev;
    bool via_ecam;
};

extern uint32_t pci_read32(const struct monis_pci_dev *d, uint8_t off);
extern uint16_t pci_read16(const struct monis_pci_dev *d, uint8_t off);
extern uint8_t  pci_read8(const struct monis_pci_dev *d, uint8_t off);
extern void     pci_write32(const struct monis_pci_dev *d, uint8_t off, uint32_t v);
extern void     pci_write16(const struct monis_pci_dev *d, uint8_t off, uint16_t v);
extern void     pci_write8(const struct monis_pci_dev *d, uint8_t off, uint8_t v);
extern uint64_t pci_bar(const struct monis_pci_dev *d, int index);
extern uint64_t pci_bar_size(const struct monis_pci_dev *d, int index);
extern void     pci_enable_dma(const struct monis_pci_dev *d);
extern void     pci_claim(const struct monis_pci_dev *d, const char *driver);

extern void *mmio_map(uint64_t phys, uint64_t size);
extern void  irq_register(int irq, void (*handler)(void *));
extern void  pic_unmask(int irq);
extern void  pic_eoi(int irq);

static struct pci_driver *g_pci_drv = NULL;
static struct pci_bus g_root_bus = { .parent = NULL, .self = NULL };
static struct pci_dev *g_active_pdev = NULL;

/* ---- IRQ table ---- */
#define LKPI_MAX_IRQS 8
struct lkpi_irq_entry {
    bool used;
    unsigned int irq;
    irq_handler_t handler;
    irq_handler_t thread_fn;
    void *dev_id;
};
static struct lkpi_irq_entry g_irqs[LKPI_MAX_IRQS];

static void lkpi_dispatch_irq_entry(struct lkpi_irq_entry *e) {
    if (!e->used || !e->handler) return;
    irqreturn_t ret = e->handler((int)e->irq, e->dev_id);
    if (ret == IRQ_WAKE_THREAD && e->thread_fn) {
        e->thread_fn((int)e->irq, e->dev_id);
    }
}

static void lkpi_monis_irq_stub(void *regs) {
    (void)regs;
    for (int i = 0; i < LKPI_MAX_IRQS; i++) {
        if (g_irqs[i].used) {
            lkpi_dispatch_irq_entry(&g_irqs[i]);
            if (g_irqs[i].irq < 16)
                pic_eoi((int)g_irqs[i].irq);
        }
    }
}

void lkpi_irq_poll_all(void) {
    for (int i = 0; i < LKPI_MAX_IRQS; i++) {
        if (g_irqs[i].used)
            lkpi_dispatch_irq_entry(&g_irqs[i]);
    }
}

int lkpi_request_threaded_irq(unsigned int irq, irq_handler_t handler, irq_handler_t thread_fn,
                              unsigned long flags, const char *name, void *dev) {
    (void)flags; (void)name;
    for (int i = 0; i < LKPI_MAX_IRQS; i++) {
        if (!g_irqs[i].used) {
            g_irqs[i].used = true;
            g_irqs[i].irq = irq;
            g_irqs[i].handler = handler;
            g_irqs[i].thread_fn = thread_fn;
            g_irqs[i].dev_id = dev;
            if (irq < 16) {
                irq_register((int)irq, lkpi_monis_irq_stub);
                pic_unmask((int)irq);
            }
            return 0;
        }
    }
    return -ENOMEM;
}

void lkpi_free_irq(unsigned int irq, void *dev_id) {
    for (int i = 0; i < LKPI_MAX_IRQS; i++) {
        if (g_irqs[i].used && g_irqs[i].irq == irq && g_irqs[i].dev_id == dev_id) {
            g_irqs[i].used = false;
            g_irqs[i].handler = NULL;
            g_irqs[i].thread_fn = NULL;
            g_irqs[i].dev_id = NULL;
        }
    }
}

/* ---- PCI Driver registration & matching ---- */
int lkpi_pci_register_driver(struct pci_driver *drv) {
    g_pci_drv = drv;
    return 0;
}

void lkpi_pci_unregister_driver(struct pci_driver *drv) {
    if (g_pci_drv == drv)
        g_pci_drv = NULL;
}

static const struct pci_device_id *lkpi_match_id_table(
        const struct pci_device_id *tbl,
        u16 vendor, u16 device, u16 subvendor, u16 subdevice) {
    if (!tbl) return NULL;
    for (; tbl->vendor || tbl->device; tbl++) {
        if (tbl->vendor != (u32)PCI_ANY_ID && tbl->vendor != vendor) continue;
        if (tbl->device != (u32)PCI_ANY_ID && tbl->device != device) continue;
        if (tbl->subvendor != (u32)PCI_ANY_ID && tbl->subvendor != subvendor) continue;
        if (tbl->subdevice != (u32)PCI_ANY_ID && tbl->subdevice != subdevice) continue;
        return tbl;
    }
    return NULL;
}

bool lkpi_pci_has_match(u16 vendor, u16 device, u16 subvendor, u16 subdevice) {
    if (!g_pci_drv || !g_pci_drv->id_table)
        return (vendor == PCI_VENDOR_ID_INTEL);
    return lkpi_match_id_table(g_pci_drv->id_table, vendor, device, subvendor, subdevice) != NULL;
}

int lkpi_pci_probe_monis(const void *monis_info_ptr) {
    const struct monis_pci_info *info = (const struct monis_pci_info *)monis_info_ptr;
    if (!info || !g_pci_drv || !g_pci_drv->probe)
        return -ENODEV;

    const struct pci_device_id *id = lkpi_match_id_table(
        g_pci_drv->id_table,
        info->dev.vendor, info->dev.device,
        info->sub_vendor, info->sub_device);
    if (!id) {
        /* Fallback wildcard match for Intel Wi-Fi class 0x0280 */
        if (info->dev.vendor == PCI_VENDOR_ID_INTEL &&
            info->dev.class_code == 0x02 && info->dev.subclass == 0x80 &&
            g_pci_drv->id_table) {
            id = g_pci_drv->id_table;
        } else {
            return -ENODEV;
        }
    }

    struct pci_dev *pdev = lkpi_kzalloc(sizeof(*pdev), GFP_KERNEL);
    if (!pdev) return -ENOMEM;

    pdev->bus = &g_root_bus;
    pdev->vendor = info->dev.vendor;
    pdev->device = info->dev.device;
    pdev->subsystem_vendor = info->sub_vendor;
    pdev->subsystem_device = info->sub_device;
    pdev->revision = info->rev;
    pdev->bus_num = info->dev.bus;
    pdev->slot = info->dev.slot;
    pdev->func = info->dev.func;
    pdev->class = ((u32)info->dev.class_code << 16) | ((u32)info->dev.subclass << 8) | info->dev.prog_if;
    pdev->irq = pci_read8(&info->dev, 0x3c);
    pdev->monis_pci = (void *)&info->dev;
    pdev->dev.name = lkpi_kasprintf(GFP_KERNEL,
                  "0000:%02x:%02x.%u", info->dev.bus, info->dev.slot, info->dev.func);

    for (int i = 0; i < 6; i++) {
        pdev->bar_phys[i] = pci_bar(&info->dev, i);
        pdev->bar_len[i] = pci_bar_size(&info->dev, i);
    }

    pci_claim(&info->dev, "iwlwifi");
    g_active_pdev = pdev;

    int rc = g_pci_drv->probe(pdev, id);
    if (rc != 0) {
        lkpi_printk("iwl: pci probe failed (%d)\n", rc);
        g_active_pdev = NULL;
        lkpi_kfree(pdev);
        return rc;
    }
    return 0;
}

struct pci_dev *lkpi_pci_active_dev(void) {
    return g_active_pdev;
}

/* ---- PCI Device Operations ---- */
int lkpi_pci_enable_device(struct pci_dev *dev) {
    if (!dev || !dev->monis_pci) return -EINVAL;
    const struct monis_pci_dev *m = (const struct monis_pci_dev *)dev->monis_pci;
    u16 cmd = pci_read16(m, PCI_COMMAND);
    cmd |= PCI_COMMAND_MEMORY | PCI_COMMAND_MASTER;
    cmd &= (u16)~PCI_COMMAND_INTX_DISABLE;
    pci_write16(m, PCI_COMMAND, cmd);
    return 0;
}

void lkpi_pci_disable_device(struct pci_dev *dev) {
    (void)dev;
}

int lkpi_pci_request_regions(struct pci_dev *dev, const char *res_name) {
    (void)dev; (void)res_name;
    return 0;
}

void lkpi_pci_release_regions(struct pci_dev *dev) {
    (void)dev;
}

void lkpi_pci_set_master(struct pci_dev *dev) {
    if (!dev || !dev->monis_pci) return;
    pci_enable_dma((const struct monis_pci_dev *)dev->monis_pci);
}

int lkpi_pcim_iomap_regions(struct pci_dev *pdev, int mask, const char *name) {
    (void)name;
    if (!pdev) return -EINVAL;
    for (int i = 0; i < 6; i++) {
        if (!(mask & (1 << i))) continue;
        if (pdev->bar_phys[i] && !pdev->iomap[i]) {
            u64 len = pdev->bar_len[i] ? pdev->bar_len[i] : 0x4000ULL;
            pdev->iomap[i] = (void __iomem *)mmio_map(pdev->bar_phys[i], len);
        }
    }
    return 0;
}

void __iomem * const *lkpi_pcim_iomap_table(struct pci_dev *pdev) {
    return pdev ? pdev->iomap : NULL;
}

int lkpi_pci_read_config_byte(const struct pci_dev *dev, int where, u8 *val) {
    if (!dev || !dev->monis_pci || !val) return -EINVAL;
    *val = pci_read8((const struct monis_pci_dev *)dev->monis_pci, (uint8_t)where);
    return 0;
}

int lkpi_pci_read_config_word(const struct pci_dev *dev, int where, u16 *val) {
    if (!dev || !dev->monis_pci || !val) return -EINVAL;
    *val = pci_read16((const struct monis_pci_dev *)dev->monis_pci, (uint8_t)where);
    return 0;
}

int lkpi_pci_read_config_dword(const struct pci_dev *dev, int where, u32 *val) {
    if (!dev || !dev->monis_pci || !val) return -EINVAL;
    *val = pci_read32((const struct monis_pci_dev *)dev->monis_pci, (uint8_t)where);
    return 0;
}

int lkpi_pci_write_config_byte(const struct pci_dev *dev, int where, u8 val) {
    if (!dev || !dev->monis_pci) return -EINVAL;
    pci_write8((const struct monis_pci_dev *)dev->monis_pci, (uint8_t)where, val);
    return 0;
}

int lkpi_pci_write_config_word(const struct pci_dev *dev, int where, u16 val) {
    if (!dev || !dev->monis_pci) return -EINVAL;
    pci_write16((const struct monis_pci_dev *)dev->monis_pci, (uint8_t)where, val);
    return 0;
}

int lkpi_pci_write_config_dword(const struct pci_dev *dev, int where, u32 val) {
    if (!dev || !dev->monis_pci) return -EINVAL;
    pci_write32((const struct monis_pci_dev *)dev->monis_pci, (uint8_t)where, val);
    return 0;
}

int lkpi_pci_alloc_irq_vectors(struct pci_dev *dev, unsigned int min_vecs, unsigned int max_vecs, unsigned int flags) {
    (void)min_vecs; (void)max_vecs;
    if (!dev) return -EINVAL;
    if (!(flags & PCI_IRQ_LEGACY)) return -EINVAL;
    return 1;
}

int lkpi_pci_irq_vector(struct pci_dev *dev, unsigned int nr) {
    (void)nr;
    return dev ? dev->irq : 0;
}

void lkpi_pci_free_irq_vectors(struct pci_dev *dev) {
    (void)dev;
}
