/* Intel UHD / Iris (Gen9-Gen12, including Comet Lake 8086:9BC4) PCI + DRM/KMS probe. */
#include "../linuxkpi/include/drm/drm_monis.h"
#include "pci.h"
#include "mm.h"
#include "arch.h"
#include "lib.h"
#include "hw.h"
#include "gfx.h"
#include "fs.h"

#define I915_PIPEACONF      0x070008U
#define I915_FORCEWAKE_MT   0x0A188U

static volatile uint32_t *i915_mmio;
extern bool lx_ok(uint64_t p, uint64_t n, bool write);

static int i915_flush_fb(uint32_t width, uint32_t height, uint32_t pitch, struct shm *shm)
{
    struct surface *bb = fb_backbuffer();
    if (!bb || !bb->px || !shm)
        return -1;
    uint32_t copy_w = MIN(width, (uint32_t)bb->w);
    uint32_t copy_h = MIN(height, (uint32_t)bb->h);
    size_t row_bytes = MIN((size_t)copy_w * 4, (size_t)bb->stride * 4);
    for (uint32_t y = 0; y < copy_h; y++)
        shm_read(shm, (uint64_t)y * pitch, (uint8_t *)bb->px + (size_t)y * (size_t)bb->stride * 4, row_bytes);
    fb_blit((struct rect){ 0, 0, (int)copy_w, (int)copy_h });
    return 0;
}

static int64_t i915_drm_ioctl(uint32_t nr, uint64_t arg)
{
    if (nr == 0x06 && arg && lx_ok(arg, 16, false)) { /* DRM_I915_GETPARAM */
        struct { int32_t param; int32_t pad; uint64_t value_ptr; } gp;
        memcpy(&gp, (const void *)arg, sizeof(gp));
        int val = (gp.param == 0 /* CHIPSET_ID */) ? 0x9BC4 : 1;
        if (gp.value_ptr && lx_ok(gp.value_ptr, sizeof(int), true))
            memcpy((void *)gp.value_ptr, &val, sizeof(int));
        return 0;
    }
    return -25;
}

int intel_i915_init(void)
{
    const struct pci_info *pi = NULL;
    for (int i = 0; i < pci_count(); i++) {
        const struct pci_info *p = pci_info_at(i);
        if (p && p->dev.vendor == 0x8086 && p->dev.class_code == 0x03) {
            pi = p;
            break;
        }
    }
    if (!pi)
        return -1;

    const struct pci_dev *d = &pi->dev;
    uint64_t bar0_pa = pci_bar(d, 0);
    uint64_t bar0_sz = pci_bar_size(d, 0);
    if (!bar0_pa)
        return -1;

    pci_claim(d, "i915");
    pci_enable_dma(d);
    i915_mmio = (volatile uint32_t *)mmio_map(bar0_pa, bar0_sz ? MIN(bar0_sz, 0x200000ULL) : 0x200000ULL);
    if (!i915_mmio)
        return -1;

    uint32_t pipea = i915_mmio[I915_PIPEACONF >> 2];
    uint32_t pipeb = i915_mmio[0x071008U >> 2];
    uint32_t pipec = i915_mmio[0x072008U >> 2];
    uint32_t w = (uint32_t)(fb_width() ? fb_width() : 1920);
    uint32_t h = (uint32_t)(fb_height() ? fb_height() : 1080);

    static char ibuf[512];
    int ilen = ksnprintf(ibuf, sizeof(ibuf),
        "Monis Intel i915 Display / Optimus Panel Telemetry\n"
        "PCI ID   : %04x:%04x  BAR0=0x%lx\n"
        "Pipes    : A=0x%08x  B=0x%08x  C=0x%08x\n"
        "Panel    : %ux%u@144Hz\n",
        d->vendor, d->device, (unsigned long)bar0_pa, pipea, pipeb, pipec, w, h);
    vfs_write_file("/proc/i915", ibuf, (size_t)ilen);

    struct monis_drm_driver drv = {
        .name = "i915",
        .date = "20261117",
        .desc = "Intel UHD / Iris Graphics DRM/KMS",
        .features = DRM_DRIVER_MODESET | DRM_DRIVER_GEM | DRM_DRIVER_RENDER,
        .pci_vendor = d->vendor,
        .pci_device = d->device,
        .pci_bus = d->bus,
        .pci_slot = d->slot,
        .pci_func = d->func,
        .width = w,
        .height = h,
        .refresh_hz = 144,
        .flush_fb = i915_flush_fb,
        .drv_ioctl = i915_drm_ioctl,
    };
    drm_register_driver(&drv);
    boot_ok("DRM: i915 %04x:%04x (pipea=0x%08x) %ux%u", d->vendor, d->device, pipea, w, h);
    return 0;
}

void intel_i915_publish_telemetry(void)
{
    const struct pci_info *pi = NULL;
    for (int i = 0; i < pci_count(); i++) {
        const struct pci_info *p = pci_info_at(i);
        if (p && p->dev.vendor == 0x8086 && p->dev.class_code == 0x03) {
            pi = p;
            break;
        }
    }
    if (!pi)
        return;
    const struct pci_dev *d = &pi->dev;
    uint64_t bar0_pa = pci_bar(d, 0);
    uint32_t pipea = 0, pipeb = 0, pipec = 0;
    if (bar0_pa) {
        volatile uint32_t *mmio = (volatile uint32_t *)mmio_map(bar0_pa, 0x100000ULL);
        if (mmio) {
            pipea = mmio[0x70008 >> 2];
            pipeb = mmio[0x71008 >> 2];
            pipec = mmio[0x72008 >> 2];
        }
    }
    uint32_t w = (uint32_t)(fb_width() ? fb_width() : 1920);
    uint32_t h = (uint32_t)(fb_height() ? fb_height() : 1080);
    static char ibuf[512];
    int ilen = ksnprintf(ibuf, sizeof(ibuf),
        "Monis Intel i915 Display / Optimus Panel Telemetry (Secondary to NVIDIA dGPU)\n"
        "PCI      : %02x:%02x.%u  ID=%04x:%04x  BAR0=0x%lx\n"
        "Pipes    : A=0x%08x  B=0x%08x  C=0x%08x\n"
        "Panel    : %ux%u@144Hz\n",
        d->bus, d->slot, d->func, d->vendor, d->device, (unsigned long)bar0_pa, pipea, pipeb, pipec, w, h);
    vfs_write_file("/proc/i915", ibuf, (size_t)ilen);
}
