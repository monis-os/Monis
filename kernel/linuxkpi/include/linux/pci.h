#ifndef _LINUXKPI_PCI_H
#define _LINUXKPI_PCI_H

#include <linux/types.h>
#include <linux/device.h>
#include <linux/io.h>
#include <linux/dma-mapping.h>

#define PCI_ANY_ID (~0)
#define PCI_VENDOR_ID_INTEL 0x8086
#define PCI_COMMAND 0x04
#define PCI_COMMAND_MEMORY 0x2
#define PCI_COMMAND_MASTER 0x4
#define PCI_COMMAND_INTX_DISABLE 0x400

#define PCI_IRQ_LEGACY (1 << 0)
#define PCI_IRQ_MSI    (1 << 1)
#define PCI_IRQ_MSIX   (1 << 2)

#define PCI_EXP_LNKCTL  16
#define PCI_EXP_LNKSTA  18
#define PCI_EXP_LNKSTA_CLS 0x000f
#define PCI_EXP_LNKSTA_CLS_2_5GB 0x0001
#define PCI_EXP_LNKSTA_CLS_5_0GB 0x0002
#define PCI_EXP_LNKSTA_CLS_8_0GB 0x0003
#define PCI_EXP_LNKSTA_NLW 0x03f0
#define PCI_EXP_LNKCTL2 48
#define PCI_EXP_LNKCTL_ASPMC 0x0003
#define PCI_EXP_LNKCTL_ASPM_L0S 0x0001
#define PCI_EXP_LNKCTL_ASPM_L1  0x0002
#define PCI_EXP_LNKCTL_CLKREQ_EN 0x0100
#define PCI_EXP_DEVCTL2 40
#define PCI_EXP_DEVCTL2_LTR_EN 0x0400
#define PCI_ERR_ROOT_COMMAND 0x2c
#define PCI_ERR_ROOT_ERR_SRC 0x34

typedef int pci_power_t;
#define PCI_D0 0
#define PCI_D3hot 3
#define PCI_D3cold 4

struct msix_entry {
    u32 vector;
    u16 entry;
};

struct pci_device_id {
    u32 vendor, device;
    u32 subvendor, subdevice;
    u32 class, class_mask;
    unsigned long driver_data;
};

#define PCI_VDEVICE(vend, dev) \
    .vendor = PCI_VENDOR_ID_##vend, .device = (dev), \
    .subvendor = PCI_ANY_ID, .subdevice = PCI_ANY_ID

#define PCI_DEVICE(vend, dev) \
    .vendor = (vend), .device = (dev), \
    .subvendor = PCI_ANY_ID, .subdevice = PCI_ANY_ID

struct pci_dev;
struct pci_bus {
    struct pci_bus *parent;
    struct pci_dev *self;
};

struct pci_dev {
    struct device dev;
    struct pci_bus *bus;
    u16 vendor, device;
    u16 subsystem_vendor, subsystem_device;
    u8  revision;
    u8  bus_num, slot, func;
    u32 class;
    int irq;
    void __iomem *iomap[6];
    u64 bar_phys[6];
    u64 bar_len[6];
    void *monis_pci; /* pointer to Monis struct pci_dev */
};

struct device_driver {
    const char *name;
    const void *pm;
};

struct pci_driver {
    const char *name;
    const struct pci_device_id *id_table;
    int (*probe)(struct pci_dev *dev, const struct pci_device_id *id);
    void (*remove)(struct pci_dev *dev);
    struct device_driver driver;
};

int lkpi_pci_register_driver(struct pci_driver *drv);
void lkpi_pci_unregister_driver(struct pci_driver *drv);
#define pci_register_driver(d)   lkpi_pci_register_driver(d)
#define pci_unregister_driver(d) lkpi_pci_unregister_driver(d)

int lkpi_pci_enable_device(struct pci_dev *dev);
void lkpi_pci_disable_device(struct pci_dev *dev);
int lkpi_pci_request_regions(struct pci_dev *dev, const char *res_name);
void lkpi_pci_release_regions(struct pci_dev *dev);
void lkpi_pci_set_master(struct pci_dev *dev);
void __iomem * const *lkpi_pcim_iomap_table(struct pci_dev *pdev);
int lkpi_pcim_iomap_regions(struct pci_dev *pdev, int mask, const char *name);
int lkpi_pci_read_config_byte(const struct pci_dev *dev, int where, u8 *val);
int lkpi_pci_read_config_word(const struct pci_dev *dev, int where, u16 *val);
int lkpi_pci_read_config_dword(const struct pci_dev *dev, int where, u32 *val);
int lkpi_pci_write_config_byte(const struct pci_dev *dev, int where, u8 val);
int lkpi_pci_write_config_word(const struct pci_dev *dev, int where, u16 val);
int lkpi_pci_write_config_dword(const struct pci_dev *dev, int where, u32 val);
int lkpi_pci_alloc_irq_vectors(struct pci_dev *dev, unsigned int min_vecs, unsigned int max_vecs, unsigned int flags);
int lkpi_pci_irq_vector(struct pci_dev *dev, unsigned int nr);
void lkpi_pci_free_irq_vectors(struct pci_dev *dev);

#define pci_enable_device(d)            lkpi_pci_enable_device(d)
#define pcim_enable_device(d)           lkpi_pci_enable_device(d)
#define pci_disable_device(d)           lkpi_pci_disable_device(d)
#define pci_request_regions(d, n)       lkpi_pci_request_regions(d, n)
#define pci_release_regions(d)          lkpi_pci_release_regions(d)
#define pci_set_master(d)               lkpi_pci_set_master(d)
#define pcim_iomap_table(d)             lkpi_pcim_iomap_table(d)
#define pcim_iomap_regions(d, m, n)     lkpi_pcim_iomap_regions(d, m, n)
#define pcim_iomap_regions_request_all(d, m, n) lkpi_pcim_iomap_regions(d, m, n)
#define pci_read_config_byte(d, w, v)   lkpi_pci_read_config_byte(d, w, v)
#define pci_read_config_word(d, w, v)   lkpi_pci_read_config_word(d, w, v)
#define pci_read_config_dword(d, w, v)  lkpi_pci_read_config_dword(d, w, v)
#define pci_write_config_byte(d, w, v)  lkpi_pci_write_config_byte(d, w, v)
#define pci_write_config_word(d, w, v)  lkpi_pci_write_config_word(d, w, v)
#define pci_write_config_dword(d, w, v) lkpi_pci_write_config_dword(d, w, v)
#define pci_alloc_irq_vectors(d, a, b, f) lkpi_pci_alloc_irq_vectors(d, a, b, f)
#define pci_irq_vector(d, nr)           lkpi_pci_irq_vector(d, nr)
#define pci_free_irq_vectors(d)         lkpi_pci_free_irq_vectors(d)

static inline void *pci_get_drvdata(struct pci_dev *pdev) { return dev_get_drvdata(&pdev->dev); }
static inline void pci_set_drvdata(struct pci_dev *pdev, void *data) { dev_set_drvdata(&pdev->dev, data); }
static inline resource_size_t pci_resource_len(struct pci_dev *dev, int bar) { return dev->bar_len[bar]; }
static inline resource_size_t pci_resource_start(struct pci_dev *dev, int bar) { return dev->bar_phys[bar]; }
static inline int pci_is_pcie(struct pci_dev *dev) { (void)dev; return 1; }
static inline int pcie_capability_read_word(struct pci_dev *dev, int pos, u16 *val) { (void)dev; (void)pos; *val = 0; return 0; }
static inline int pcie_capability_clear_and_set_word(struct pci_dev *dev, int pos, u16 clear, u16 set) { (void)dev; (void)pos; (void)clear; (void)set; return 0; }
static inline int pcie_capability_set_word(struct pci_dev *dev, int pos, u16 set) { (void)dev; (void)pos; (void)set; return 0; }
static inline void pci_disable_link_state(struct pci_dev *pdev, int state) { (void)pdev; (void)state; }
static inline int pci_save_state(struct pci_dev *dev) { (void)dev; return 0; }
static inline void pci_restore_state(struct pci_dev *dev) { (void)dev; }
static inline int pci_set_power_state(struct pci_dev *dev, pci_power_t state) { (void)dev; (void)state; return 0; }
static inline int pci_enable_msi(struct pci_dev *dev) { return lkpi_pci_alloc_irq_vectors(dev, 1, 1, PCI_IRQ_MSI) > 0 ? 0 : -19; }
static inline void pci_disable_msi(struct pci_dev *dev) { lkpi_pci_free_irq_vectors(dev); }
static inline int pci_enable_msix_range(struct pci_dev *dev, struct msix_entry *entries, int minvec, int maxvec) {
    (void)dev; (void)entries; (void)minvec; (void)maxvec; return -38;
}
static inline const char *pci_name(const struct pci_dev *pdev) { return dev_name(&pdev->dev); }
#define PCI_EXT_CAP_ID_ERR 0x01
static inline int pci_find_ext_capability(struct pci_dev *dev, int cap) { (void)dev; (void)cap; return 0; }
static inline int pci_find_capability(struct pci_dev *dev, int cap) { (void)dev; (void)cap; return 0; }
static inline struct pci_dev *pcie_find_root_port(struct pci_dev *dev) { (void)dev; return NULL; }
#define to_pci_dev(n) container_of(n, struct pci_dev, dev)
static inline bool pci_pme_capable(struct pci_dev *dev, pci_power_t state) { (void)dev; (void)state; return false; }
static inline u8 pci_domain_nr(void *bus) { (void)bus; return 0; }
static inline void pci_lock_rescan_remove(void) { }
static inline void pci_unlock_rescan_remove(void) { }
static inline struct pci_dev *pci_dev_get(struct pci_dev *dev) { return dev; }
static inline void pci_dev_put(struct pci_dev *dev) { (void)dev; }
static inline void pci_stop_and_remove_bus_device(struct pci_dev *dev) { (void)dev; }
static inline unsigned int pci_rescan_bus(struct pci_bus *bus) { (void)bus; return 0; }

#define PCIE_LINK_STATE_L0S 1
#define PCIE_LINK_STATE_L1  2
#define PCIE_LINK_STATE_CLKPM 4

#endif /* _LINUXKPI_PCI_H */
