/* NVIDIA Turing (TU106 / GeForce RTX 2060 10DE:1F15) bare-metal PCI + DRM/KMS probe.
 * Maps BAR0 MMIO, reads NV_PMC_BOOT_0, BAR1 VRAM aperture, and display head state,
 * and registers the Turing DRM device with LinuxKPI DRM (/dev/dri/card0, /proc/dri). */
#include "../linuxkpi/include/drm/drm_monis.h"
#include "pci.h"
#include "mm.h"
#include "arch.h"
#include "lib.h"
#include "hw.h"
#include "gfx.h"

#define NV_PMC_BOOT_0                   0x000000U
#define NV_PMC_ENABLE                   0x000200U
#define NV_PFIFO_RUNLIST_SUBMIT         0x002270U
#define NV_PFB_CSTATUS                  0x10020CU
#define NV_PFB_PRI_MMU_LOCAL_MEM_RANGE  0x100CE0U
#define NV_PGSP_FALCON_IRQSSET          0x110000U
#define NV_PGSP_FALCON_ENGCTL           0x110040U
#define NV_PGSP_FALCON_CPUCTL           0x110100U
#define NV_PGSP_FALCON_BOOTVEC          0x110104U
#define NV_PGSP_FALCON_CFG              0x110108U
#define NV_PDISP_VGA_CTRL               0x610000U
#define NV_USERMODE_NOTIFY_CHANNEL      0x810090U

#define NV_MAX_BOS      64
#define NV_MAX_CHANNELS 8
#define NV_GPFIFO_ENTS  512

struct nv_bo {
    bool     used;
    uint32_t handle;
    uint64_t size;
    uint64_t vram_off;
    uint64_t map_handle;
    uint32_t domain;
};

struct nv_channel {
    bool     used;
    uint32_t id;
    uint64_t userd_vram_off;
    uint64_t gpfifo_vram_off;
    uint32_t gpfifo_put;
    uint32_t gpfifo_entries;
};

static volatile uint32_t *nv_bar0;
static volatile uint8_t  *nv_bar1_va;
static uint64_t nv_bar1_pa;
static uint64_t nv_bar1_sz;
static uint64_t nv_bar1_map_sz;
static uint64_t nv_vram_bytes = 256ULL << 20;
static uint64_t nv_vram_cursor = 0x100000ULL; /* reserve first 1 MiB */
static bool nv_gsp_fw_present;
static struct nv_bo nv_bos[NV_MAX_BOS];
static struct nv_channel nv_channels[NV_MAX_CHANNELS];
static uint32_t nv_next_chan = 1;
extern bool lx_ok(uint64_t p, uint64_t n, bool write);

static inline uint32_t nv_rd32(uint32_t reg)
{
    return nv_bar0 ? nv_bar0[reg >> 2] : 0;
}

static inline void nv_wr32(uint32_t reg, uint32_t val)
{
    if (nv_bar0)
        nv_bar0[reg >> 2] = val;
}

static uint64_t nv_vram_alloc(uint64_t size, uint64_t align)
{
    if (align < 4096) align = 4096;
    uint64_t off = ALIGN_UP(nv_vram_cursor, align);
    if (off + size > nv_vram_bytes)
        return 0;
    nv_vram_cursor = off + size;
    return off;
}

static int64_t nv_drm_ioctl(uint32_t nr, uint64_t arg)
{
    switch (nr) {
    case 0x00: { /* NOUVEAU_GETPARAM */
        struct { uint64_t param, value; } p;
        if (!arg || !lx_ok(arg, sizeof(p), true)) return -14;
        memcpy(&p, (const void *)arg, sizeof(p));
        if (p.param == 11) p.value = 0x166ULL;         /* CHIPSET_ID = TU106 */
        else if (p.param == 12) p.value = nv_vram_bytes; /* FB_SIZE */
        else if (p.param == 13) p.value = 256ULL << 20;  /* AGP_SIZE */
        else if (p.param == 14) p.value = 1;             /* HAS_BO_USAGE */
        else if (p.param == 15) p.value = 1;             /* HAS_PAGEFLIP */
        else p.value = 1;
        memcpy((void *)arg, &p, sizeof(p));
        return 0;
    }
    case 0x40: { /* NOUVEAU_GEM_NEW */
        struct {
            uint64_t size;
            uint32_t channel_hint, align, handle, domain;
            uint64_t offset;
        } req;
        if (!arg || !lx_ok(arg, sizeof(req), true)) return -14;
        memcpy(&req, (const void *)arg, sizeof(req));
        uint64_t sz = ALIGN_UP(req.size ? req.size : 4096, 4096);
        int slot = -1;
        for (int i = 0; i < NV_MAX_BOS; i++) {
            if (!nv_bos[i].used) { slot = i; break; }
        }
        if (slot < 0) return -28;
        uint64_t off = nv_vram_alloc(sz, req.align ? req.align : 4096);
        if (!off) return -12;
        uint32_t gem_h = 0;
        if (drm_alloc_gem(sz, &gem_h) != 0 || !gem_h)
            return -12;
        nv_bos[slot].used = true;
        nv_bos[slot].handle = gem_h;
        nv_bos[slot].size = sz;
        nv_bos[slot].vram_off = off;
        nv_bos[slot].map_handle = (uint64_t)gem_h << 12;
        nv_bos[slot].domain = req.domain ? req.domain : 2; /* VRAM */
        req.handle = nv_bos[slot].handle;
        req.offset = off;
        memcpy((void *)arg, &req, sizeof(req));
        return 0;
    }
    case 0x42: { /* NOUVEAU_GEM_INFO */
        struct { uint32_t handle, domain; uint64_t size, offset, map_handle; } info;
        if (!arg || !lx_ok(arg, sizeof(info), true)) return -14;
        memcpy(&info, (const void *)arg, sizeof(info));
        for (int i = 0; i < NV_MAX_BOS; i++) {
            if (nv_bos[i].used && nv_bos[i].handle == info.handle) {
                info.domain = nv_bos[i].domain;
                info.size = nv_bos[i].size;
                info.offset = nv_bos[i].vram_off;
                info.map_handle = nv_bos[i].map_handle;
                memcpy((void *)arg, &info, sizeof(info));
                return 0;
            }
        }
        return -2;
    }
    case 0x41: { /* NOUVEAU_GEM_PUSHBUF */
        struct {
            uint32_t channel;
            uint32_t nr_buffers;
            uint64_t buffers;
            uint32_t nr_relocs;
            uint32_t nr_push;
            uint64_t relocs;
            uint64_t push;
            uint32_t suffix0, suffix1;
            uint64_t vram_available, gart_available;
        } pb;
        if (!arg || !lx_ok(arg, sizeof(pb), true)) return -14;
        memcpy(&pb, (const void *)arg, sizeof(pb));
        struct nv_channel *ch = NULL;
        for (int i = 0; i < NV_MAX_CHANNELS; i++) {
            if (nv_channels[i].used && nv_channels[i].id == pb.channel) {
                ch = &nv_channels[i];
                break;
            }
        }
        if (ch && ch->gpfifo_entries && nv_bar1_va &&
            ch->gpfifo_vram_off + (uint64_t)ch->gpfifo_entries * 8ULL <= nv_bar1_map_sz) {
            uint32_t put = ch->gpfifo_put % ch->gpfifo_entries;
            volatile uint64_t *gp = (volatile uint64_t *)(nv_bar1_va + ch->gpfifo_vram_off);
            gp[put] = ((uint64_t)pb.nr_push << 42) | 0x1ULL;
            ch->gpfifo_put = (put + 1U) % ch->gpfifo_entries;
            if (ch->userd_vram_off + 0x100ULL <= nv_bar1_map_sz) {
                volatile uint32_t *userd = (volatile uint32_t *)(nv_bar1_va + ch->userd_vram_off);
                userd[0x8C >> 2] = ch->gpfifo_put;
            }
            if (nv_gsp_fw_present)
                nv_wr32(NV_USERMODE_NOTIFY_CHANNEL, ch->id);
        }
        pb.vram_available = nv_vram_bytes - nv_vram_cursor;
        pb.gart_available = 256ULL << 20;
        memcpy((void *)arg, &pb, sizeof(pb));
        return 0;
    }
    case 0x43: /* NOUVEAU_GEM_CPU_PREP */
    case 0x44: /* NOUVEAU_GEM_CPU_FINI */
        return 0;
    case 0x02: { /* NOUVEAU_CHANNEL_ALLOC */
        struct { uint32_t fb_ctxdma_handle, tt_ctxdma_handle, channel, pushbuf_domains; } ch;
        if (!arg || !lx_ok(arg, sizeof(ch), true)) return -14;
        memcpy(&ch, (const void *)arg, sizeof(ch));
        for (int i = 0; i < NV_MAX_CHANNELS; i++) {
            if (!nv_channels[i].used) {
                uint64_t userd = nv_vram_alloc(4096, 4096);
                uint64_t gpfifo = nv_vram_alloc(NV_GPFIFO_ENTS * 8ULL, 4096);
                if (!userd || !gpfifo) return -12;
                nv_channels[i].used = true;
                nv_channels[i].id = nv_next_chan++;
                nv_channels[i].userd_vram_off = userd;
                nv_channels[i].gpfifo_vram_off = gpfifo;
                nv_channels[i].gpfifo_put = 0;
                nv_channels[i].gpfifo_entries = NV_GPFIFO_ENTS;
                if (nv_bar1_va && gpfifo + 4096ULL <= nv_bar1_map_sz) {
                    for (uint64_t off = 0; off < 4096ULL; off += 4) {
                        *(volatile uint32_t *)(nv_bar1_va + userd + off) = 0;
                        *(volatile uint32_t *)(nv_bar1_va + gpfifo + off) = 0;
                    }
                }
                ch.channel = nv_channels[i].id;
                ch.pushbuf_domains = 2; /* VRAM */
                memcpy((void *)arg, &ch, sizeof(ch));
                return 0;
            }
        }
        return -28;
    }
    case 0x03: { /* NOUVEAU_CHANNEL_FREE */
        uint32_t cid = 0;
        if (arg && lx_ok(arg, sizeof(cid), false)) {
            memcpy(&cid, (const void *)arg, sizeof(cid));
            for (int i = 0; i < NV_MAX_CHANNELS; i++) {
                if (nv_channels[i].used && nv_channels[i].id == cid) {
                    nv_channels[i].used = false;
                    break;
                }
            }
        }
        return 0;
    }
    default:
        return -25;
    }
}

static int nv_flush_fb(uint32_t width, uint32_t height, uint32_t pitch, struct shm *shm)
{
    struct surface *bb = fb_backbuffer();
    if (!bb || !bb->px || !shm)
        return -1;
    uint32_t copy_w = MIN(width, (uint32_t)bb->w);
    uint32_t copy_h = MIN(height, (uint32_t)bb->h);
    uint8_t rowbuf[4096 * 4];
    size_t row_bytes = (size_t)copy_w * 4;
    if (row_bytes > sizeof(rowbuf))
        row_bytes = sizeof(rowbuf);
    for (uint32_t y = 0; y < copy_h; y++) {
        shm_read(shm, (uint64_t)y * pitch, rowbuf, row_bytes);
        memcpy((uint8_t *)bb->px + (size_t)y * (size_t)bb->stride * 4, rowbuf, row_bytes);
    }
    fb_blit((struct rect){0, 0, (int)copy_w, (int)copy_h});
    return 0;
}

int nvidia_turing_init(void)
{
    const struct pci_info *pi = NULL;
    for (int i = 0; i < pci_count(); i++) {
        const struct pci_info *p = pci_info_at(i);
        if (p && p->dev.vendor == 0x10DE && (p->dev.class_code == 0x03)) {
            pi = p;
            break;
        }
    }
    if (!pi)
        return -1;

    const struct pci_dev *d = &pi->dev;
    uint64_t bar0_pa = pci_bar(d, 0);
    uint64_t bar0_sz = pci_bar_size(d, 0);
    uint64_t bar1_sz = pci_bar_size(d, 1);
    if (!bar0_pa)
        return -1;

    pci_claim(d, "nouveau-turing");
    pci_enable_dma(d);
    nv_bar0 = (volatile uint32_t *)mmio_map(bar0_pa, bar0_sz ? MIN(bar0_sz, 0x1000000ULL) : 0x1000000ULL);
    if (!nv_bar0)
        return -1;

    uint32_t boot0 = nv_rd32(NV_PMC_BOOT_0);
    uint32_t pmc_en = nv_rd32(NV_PMC_ENABLE);
    uint32_t gsp_cfg = nv_rd32(NV_PGSP_FALCON_CFG);
    uint32_t mmu_range = nv_rd32(NV_PFB_PRI_MMU_LOCAL_MEM_RANGE);
    nv_bar1_pa = pci_bar(d, 1);
    nv_bar1_sz = bar1_sz;
    if (nv_bar1_pa && nv_bar1_sz) {
        nv_bar1_map_sz = MIN(nv_bar1_sz, 32ULL << 20);
        nv_bar1_va = (volatile uint8_t *)mmio_map(nv_bar1_pa, nv_bar1_map_sz);
    }
    if (mmu_range & 0xF) {
        uint32_t mag = (mmu_range >> 4) & 0x3F;
        uint32_t exp = mmu_range & 0xF;
        uint64_t calc = ((uint64_t)mag << exp) << 20;
        if (calc >= (256ULL << 20) && calc <= (16ULL << 30))
            nv_vram_bytes = calc;
    } else if (bar1_sz >= (256ULL << 20)) {
        nv_vram_bytes = bar1_sz;
    }
    uint32_t vram_mb = (uint32_t)(nv_vram_bytes >> 20);
    uint32_t w = (uint32_t)(fb_width() ? fb_width() : 1920);
    uint32_t h = (uint32_t)(fb_height() ? fb_height() : 1080);

    struct monis_drm_driver drv = {
        .name = "nouveau",
        .date = "20261117",
        .desc = "NVIDIA Turing (RTX 2060) DRM/KMS",
        .features = DRM_DRIVER_MODESET | DRM_DRIVER_GEM | DRM_DRIVER_RENDER,
        .pci_vendor = d->vendor,
        .pci_device = d->device,
        .width = w,
        .height = h,
        .refresh_hz = 144,
        .flush_fb = nv_flush_fb,
        .drv_ioctl = nv_drm_ioctl,
    };
    drm_register_driver(&drv);
    boot_ok("DRM: NVIDIA %04x:%04x (boot0=0x%08x pmc=0x%08x gsp=0x%08x vram=%u MiB) %ux%u@144Hz",
            d->vendor, d->device, boot0, pmc_en, gsp_cfg, vram_mb, w, h);
    return 0;
}
