/* VirtIO-GPU PCI DRM driver (1AF4:1050) for Monis (QEMU 2D + Virgl 3D foundation). */
#include "../linuxkpi/include/drm/drm_monis.h"
#include "pci.h"
#include "mm.h"
#include "arch.h"
#include "lib.h"
#include "hw.h"
#include "gfx.h"

#define VIRTIO_PCI_CAP_COMMON_CFG   1
#define VIRTIO_PCI_CAP_NOTIFY_CFG   2
#define VIRTIO_PCI_CAP_ISR_CFG      3
#define VIRTIO_PCI_CAP_DEVICE_CFG   4

#define VIRTIO_STATUS_ACK           1
#define VIRTIO_STATUS_DRIVER        2
#define VIRTIO_STATUS_DRIVER_OK     4
#define VIRTIO_STATUS_FEATURES_OK   8

#define VIRTIO_GPU_F_VIRGL          0
#define VIRTIO_GPU_F_EDID           1

#define VIRTIO_GPU_CMD_GET_DISPLAY_INFO 0x0100
#define VIRTIO_GPU_CMD_RESOURCE_CREATE_2D 0x0101
#define VIRTIO_GPU_CMD_RESOURCE_UNREF   0x0102
#define VIRTIO_GPU_CMD_SET_SCANOUT      0x0103
#define VIRTIO_GPU_CMD_RESOURCE_FLUSH   0x0104
#define VIRTIO_GPU_CMD_TRANSFER_TO_HOST_2D 0x0105
#define VIRTIO_GPU_CMD_RESOURCE_ATTACH_BACKING 0x0106
#define VIRTIO_GPU_CMD_CTX_CREATE       0x0200
#define VIRTIO_GPU_CMD_CTX_DESTROY      0x0201
#define VIRTIO_GPU_CMD_RESOURCE_CREATE_3D 0x0202
#define VIRTIO_GPU_CMD_CTX_ATTACH_RESOURCE 0x0203
#define VIRTIO_GPU_CMD_CTX_DETACH_RESOURCE 0x0204
#define VIRTIO_GPU_CMD_SUBMIT_3D        0x0207
#define VIRTIO_GPU_RESP_OK_NODATA       0x1100
#define VIRTIO_GPU_RESP_OK_DISPLAY_INFO 0x1101

#define VIRTIO_GPU_FORMAT_B8G8R8X8_UNORM 2

#define VQ_SIZE 32

struct virtio_pci_common_cfg {
    uint32_t device_feature_select;
    uint32_t device_feature;
    uint32_t driver_feature_select;
    uint32_t driver_feature;
    uint16_t msix_config;
    uint16_t num_queues;
    uint8_t  device_status;
    uint8_t  config_generation;
    uint16_t queue_select;
    uint16_t queue_size;
    uint16_t queue_msix_vector;
    uint16_t queue_enable;
    uint16_t queue_notify_off;
    uint64_t queue_desc;
    uint64_t queue_driver;
    uint64_t queue_device;
} __attribute__((packed));

struct vring_desc {
    uint64_t addr;
    uint32_t len;
    uint16_t flags;
    uint16_t next;
} __attribute__((packed));

struct vring_avail {
    uint16_t flags;
    uint16_t idx;
    uint16_t ring[VQ_SIZE];
} __attribute__((packed));

struct vring_used_elem {
    uint32_t id;
    uint32_t len;
} __attribute__((packed));

struct vring_used {
    uint16_t flags;
    uint16_t idx;
    struct vring_used_elem ring[VQ_SIZE];
} __attribute__((packed));

struct virtio_gpu_ctrl_hdr {
    uint32_t type;
    uint32_t flags;
    uint64_t fence_id;
    uint32_t ctx_id;
    uint32_t padding;
} __attribute__((packed));

struct virtio_gpu_rect {
    uint32_t x, y, width, height;
} __attribute__((packed));

struct virtio_gpu_resp_display_info {
    struct virtio_gpu_ctrl_hdr hdr;
    struct {
        struct virtio_gpu_rect r;
        uint32_t enabled;
        uint32_t flags;
    } pmodes[16];
} __attribute__((packed));

struct virtio_gpu_resource_create_2d {
    struct virtio_gpu_ctrl_hdr hdr;
    uint32_t resource_id;
    uint32_t format;
    uint32_t width;
    uint32_t height;
} __attribute__((packed));

struct virtio_gpu_resource_unref {
    struct virtio_gpu_ctrl_hdr hdr;
    uint32_t resource_id;
    uint32_t padding;
} __attribute__((packed));

struct virtio_gpu_resource_attach_backing {
    struct virtio_gpu_ctrl_hdr hdr;
    uint32_t resource_id;
    uint32_t nr_entries;
} __attribute__((packed));

struct virtio_gpu_mem_entry {
    uint64_t addr;
    uint32_t length;
    uint32_t padding;
} __attribute__((packed));

struct virtio_gpu_set_scanout {
    struct virtio_gpu_ctrl_hdr hdr;
    struct virtio_gpu_rect r;
    uint32_t scanout_id;
    uint32_t resource_id;
} __attribute__((packed));

struct virtio_gpu_transfer_to_host_2d {
    struct virtio_gpu_ctrl_hdr hdr;
    struct virtio_gpu_rect r;
    uint64_t offset;
    uint32_t resource_id;
    uint32_t padding;
} __attribute__((packed));

struct virtio_gpu_resource_flush {
    struct virtio_gpu_ctrl_hdr hdr;
    struct virtio_gpu_rect r;
    uint32_t resource_id;
    uint32_t padding;
} __attribute__((packed));

struct virtio_gpu_ctx_create {
    struct virtio_gpu_ctrl_hdr hdr;
    uint32_t nlen;
    uint32_t context_init;
    char debug_name[64];
} __attribute__((packed));

struct virtio_gpu_ctx_resource {
    struct virtio_gpu_ctrl_hdr hdr;
    uint32_t resource_id;
    uint32_t padding;
} __attribute__((packed));

struct virtio_gpu_resource_create_3d {
    struct virtio_gpu_ctrl_hdr hdr;
    uint32_t resource_id;
    uint32_t target;
    uint32_t format;
    uint32_t bind;
    uint32_t width;
    uint32_t height;
    uint32_t depth;
    uint32_t array_size;
    uint32_t last_level;
    uint32_t nr_samples;
    uint32_t flags;
    uint32_t padding;
} __attribute__((packed));

static volatile struct virtio_pci_common_cfg *vg_common;
static volatile uint8_t *vg_notify_base;
static uint32_t vg_notify_mul;
static uint16_t vg_notify_off;
static struct vring_desc  *vg_desc;
static struct vring_avail *vg_avail;
static struct vring_used  *vg_used;
static uint64_t vg_dma_pa;
static uint8_t *vg_dma_va;
static uint16_t vg_last_used;
static bool vg_virgl;
static struct shm *vg_fb_shm;
static uint32_t vg_fb_w;
static uint32_t vg_fb_h;
static uint32_t vg_fb_res_id;
static uint32_t vg_virgl_ctx_id;

static void *map_cap_bar(const struct pci_dev *d, uint8_t bar, uint32_t off, uint32_t len)
{
    uint64_t pa = pci_bar(d, bar);
    if (!pa)
        return NULL;
    uint8_t *base = (uint8_t *)mmio_map(pa + off, len ? len : 4096);
    return base;
}

static int vg_send_cmd(const void *cmd, uint32_t cmd_len, void *resp, uint32_t resp_len)
{
    if (!vg_common || !vg_desc || !vg_avail || !vg_used)
        return -1;
    memcpy(vg_dma_va, cmd, cmd_len);
    memset(vg_dma_va + 512, 0, resp_len);

    vg_desc[0].addr = vg_dma_pa;
    vg_desc[0].len = cmd_len;
    vg_desc[0].flags = 1; /* NEXT */
    vg_desc[0].next = 1;

    vg_desc[1].addr = vg_dma_pa + 512;
    vg_desc[1].len = resp_len;
    vg_desc[1].flags = 2; /* WRITE */
    vg_desc[1].next = 0;

    uint16_t aidx = vg_avail->idx;
    vg_avail->ring[aidx % VQ_SIZE] = 0;
    __sync_synchronize();
    vg_avail->idx = (uint16_t)(aidx + 1);
    __sync_synchronize();

    if (vg_notify_base) {
        volatile uint16_t *doorbell = (volatile uint16_t *)(vg_notify_base + (size_t)vg_notify_off * vg_notify_mul);
        *doorbell = 0;
    }

    for (int i = 0; i < 500; i++) {
        __sync_synchronize();
        if (vg_used->idx != vg_last_used) {
            vg_last_used = vg_used->idx;
            memcpy(resp, vg_dma_va + 512, resp_len);
            return 0;
        }
        udelay(200);
    }
    return -1;
}

static int vg_attach_backing(uint32_t res_id, struct shm *shm, uint64_t size)
{
    if (!vg_common || !vg_desc || !vg_avail || !vg_used || !shm)
        return -1;
    uint32_t npages = (uint32_t)((size + 4095ULL) >> 12);
    if (!npages)
        return -1;

    uint32_t per_page = 4096U / (uint32_t)sizeof(struct virtio_gpu_mem_entry); /* 256 */
    uint32_t nentry_pages = (npages + per_page - 1U) / per_page;
    if (nentry_pages + 2U > VQ_SIZE)
        return -1;

    uint64_t epages[VQ_SIZE];
    memset(epages, 0, sizeof(epages));
    for (uint32_t p = 0; p < nentry_pages; p++) {
        epages[p] = pmm_alloc_zero();
        if (!epages[p]) {
            for (uint32_t k = 0; k < p; k++)
                pmm_free(epages[k]);
            return -1;
        }
    }

    for (uint32_t i = 0; i < npages; i++) {
        uint64_t pa = shm_frame(shm, i);
        if (!pa) {
            for (uint32_t k = 0; k < nentry_pages; k++)
                pmm_free(epages[k]);
            return -1;
        }
        struct virtio_gpu_mem_entry *ents = (struct virtio_gpu_mem_entry *)P2V(epages[i / per_page]);
        uint32_t idx = i % per_page;
        ents[idx].addr = pa;
        ents[idx].length = 4096U;
        ents[idx].padding = 0;
    }

    struct virtio_gpu_resource_attach_backing cmd;
    memset(&cmd, 0, sizeof(cmd));
    cmd.hdr.type = VIRTIO_GPU_CMD_RESOURCE_ATTACH_BACKING;
    cmd.resource_id = res_id;
    cmd.nr_entries = npages;
    memcpy(vg_dma_va, &cmd, sizeof(cmd));
    memset(vg_dma_va + 512, 0, sizeof(struct virtio_gpu_ctrl_hdr));

    vg_desc[0].addr = vg_dma_pa;
    vg_desc[0].len = sizeof(cmd);
    vg_desc[0].flags = 1; /* NEXT */
    vg_desc[0].next = 1;

    uint32_t rem = npages;
    for (uint32_t p = 0; p < nentry_pages; p++) {
        uint32_t cnt = rem > per_page ? per_page : rem;
        rem -= cnt;
        vg_desc[1U + p].addr = epages[p];
        vg_desc[1U + p].len = cnt * (uint32_t)sizeof(struct virtio_gpu_mem_entry);
        vg_desc[1U + p].flags = 1; /* NEXT */
        vg_desc[1U + p].next = (uint16_t)(2U + p);
    }

    uint32_t ridx = 1U + nentry_pages;
    vg_desc[ridx].addr = vg_dma_pa + 512;
    vg_desc[ridx].len = sizeof(struct virtio_gpu_ctrl_hdr);
    vg_desc[ridx].flags = 2; /* WRITE */
    vg_desc[ridx].next = 0;

    uint16_t aidx = vg_avail->idx;
    vg_avail->ring[aidx % VQ_SIZE] = 0;
    __sync_synchronize();
    vg_avail->idx = (uint16_t)(aidx + 1);
    __sync_synchronize();

    if (vg_notify_base) {
        volatile uint16_t *doorbell = (volatile uint16_t *)(vg_notify_base + (size_t)vg_notify_off * vg_notify_mul);
        *doorbell = 0;
    }

    int rc = -1;
    for (int i = 0; i < 500; i++) {
        __sync_synchronize();
        if (vg_used->idx != vg_last_used) {
            vg_last_used = vg_used->idx;
            struct virtio_gpu_ctrl_hdr rsp;
            memcpy(&rsp, vg_dma_va + 512, sizeof(rsp));
            rc = (rsp.type == VIRTIO_GPU_RESP_OK_NODATA) ? 0 : -1;
            break;
        }
        udelay(200);
    }

    for (uint32_t k = 0; k < nentry_pages; k++)
        pmm_free(epages[k]);
    return rc;
}

static int vg_flush_fb(uint32_t width, uint32_t height, uint32_t pitch, struct shm *shm)
{
    if (!vg_common || !shm || !width || !height)
        return -1;

    uint64_t size = (uint64_t)(pitch ? pitch : width * 4U) * height;
    if (shm->size < size)
        return -1;

    if (vg_fb_shm != shm || vg_fb_w != width || vg_fb_h != height || !vg_fb_res_id) {
        struct virtio_gpu_ctrl_hdr rsp;
        if (vg_fb_res_id) {
            struct virtio_gpu_resource_unref ucmd;
            memset(&ucmd, 0, sizeof(ucmd));
            ucmd.hdr.type = VIRTIO_GPU_CMD_RESOURCE_UNREF;
            ucmd.resource_id = vg_fb_res_id;
            vg_send_cmd(&ucmd, sizeof(ucmd), &rsp, sizeof(rsp));
            vg_fb_res_id = 0;
        }
        if (vg_fb_shm) {
            shm_unref(vg_fb_shm);
            vg_fb_shm = NULL;
        }

        struct virtio_gpu_resource_create_2d c2d;
        memset(&c2d, 0, sizeof(c2d));
        c2d.hdr.type = VIRTIO_GPU_CMD_RESOURCE_CREATE_2D;
        c2d.resource_id = 1;
        c2d.format = VIRTIO_GPU_FORMAT_B8G8R8X8_UNORM;
        c2d.width = width;
        c2d.height = height;
        if (vg_send_cmd(&c2d, sizeof(c2d), &rsp, sizeof(rsp)) != 0 ||
            rsp.type != VIRTIO_GPU_RESP_OK_NODATA)
            return -1;

        if (vg_attach_backing(1, shm, size) != 0)
            return -1;

        struct virtio_gpu_set_scanout ss;
        memset(&ss, 0, sizeof(ss));
        ss.hdr.type = VIRTIO_GPU_CMD_SET_SCANOUT;
        ss.r.width = width;
        ss.r.height = height;
        ss.scanout_id = 0;
        ss.resource_id = 1;
        if (vg_send_cmd(&ss, sizeof(ss), &rsp, sizeof(rsp)) != 0 ||
            rsp.type != VIRTIO_GPU_RESP_OK_NODATA)
            return -1;

        vg_fb_shm = shm;
        shm_ref(shm);
        vg_fb_w = width;
        vg_fb_h = height;
        vg_fb_res_id = 1;
    }

    struct virtio_gpu_ctrl_hdr rsp;
    struct virtio_gpu_transfer_to_host_2d xfer;
    memset(&xfer, 0, sizeof(xfer));
    xfer.hdr.type = VIRTIO_GPU_CMD_TRANSFER_TO_HOST_2D;
    xfer.r.width = width;
    xfer.r.height = height;
    xfer.resource_id = vg_fb_res_id;
    if (vg_send_cmd(&xfer, sizeof(xfer), &rsp, sizeof(rsp)) != 0 ||
        rsp.type != VIRTIO_GPU_RESP_OK_NODATA)
        return -1;

    struct virtio_gpu_resource_flush fl;
    memset(&fl, 0, sizeof(fl));
    fl.hdr.type = VIRTIO_GPU_CMD_RESOURCE_FLUSH;
    fl.r.width = width;
    fl.r.height = height;
    fl.resource_id = vg_fb_res_id;
    if (vg_send_cmd(&fl, sizeof(fl), &rsp, sizeof(rsp)) != 0 ||
        rsp.type != VIRTIO_GPU_RESP_OK_NODATA)
        return -1;

    return 0;
}

static int vg_ensure_virgl_ctx(uint32_t ctx_id)
{
    if (!vg_virgl || !vg_common)
        return -1;
    uint32_t cid = ctx_id ? ctx_id : 1;
    if (vg_virgl_ctx_id == cid)
        return 0;
    struct virtio_gpu_ctx_create cc;
    memset(&cc, 0, sizeof(cc));
    cc.hdr.type = VIRTIO_GPU_CMD_CTX_CREATE;
    cc.hdr.ctx_id = cid;
    cc.nlen = 5;
    memcpy(cc.debug_name, "monis", 5);
    struct virtio_gpu_ctrl_hdr rsp;
    if (vg_send_cmd(&cc, sizeof(cc), &rsp, sizeof(rsp)) != 0 ||
        rsp.type != VIRTIO_GPU_RESP_OK_NODATA)
        return -1;
    vg_virgl_ctx_id = cid;
    return 0;
}

static int vg_virgl_submit(uint32_t ctx_id, const void *cmdbuf, uint32_t len)
{
    if (!vg_virgl || !vg_common || !cmdbuf || !len || len > 3072)
        return -1;
    uint32_t cid = ctx_id ? ctx_id : 1;
    if (vg_ensure_virgl_ctx(cid) != 0)
        return -1;
    uint8_t pkt[24 + 3072];
    struct virtio_gpu_ctrl_hdr *h = (struct virtio_gpu_ctrl_hdr *)pkt;
    memset(h, 0, sizeof(*h));
    h->type = VIRTIO_GPU_CMD_SUBMIT_3D;
    h->ctx_id = cid;
    memcpy(pkt + sizeof(*h), cmdbuf, len);
    struct virtio_gpu_ctrl_hdr rsp;
    return vg_send_cmd(pkt, (uint32_t)(sizeof(*h) + len), &rsp, sizeof(rsp));
}

int virtio_gpu_init(void)
{
    const struct pci_info *pi = NULL;
    for (int i = 0; i < pci_count(); i++) {
        const struct pci_info *p = pci_info_at(i);
        if (p && p->dev.vendor == 0x1AF4 && p->dev.device == 0x1050) {
            pi = p;
            break;
        }
    }
    if (!pi)
        return -1;

    const struct pci_dev *d = &pi->dev;
    pci_claim(d, "virtio-gpu");
    pci_enable_dma(d);

    uint8_t cap = pci_read8(d, 0x34);
    while (cap && cap >= 0x40) {
        uint8_t cid = pci_read8(d, cap);
        uint8_t next = pci_read8(d, (uint8_t)(cap + 1));
        if (cid == 0x09) {
            uint8_t cfg_type = pci_read8(d, (uint8_t)(cap + 3));
            uint8_t bar = pci_read8(d, (uint8_t)(cap + 4));
            uint32_t off = pci_read32(d, (uint8_t)(cap + 8));
            uint32_t len = pci_read32(d, (uint8_t)(cap + 12));
            if (cfg_type == VIRTIO_PCI_CAP_COMMON_CFG)
                vg_common = map_cap_bar(d, bar, off, len);
            else if (cfg_type == VIRTIO_PCI_CAP_NOTIFY_CFG) {
                vg_notify_base = map_cap_bar(d, bar, off, len);
                vg_notify_mul = pci_read32(d, (uint8_t)(cap + 16));
            }
        }
        cap = next;
    }
    if (!vg_common)
        return -1;

    vg_common->device_status = 0;
    vg_common->device_status = VIRTIO_STATUS_ACK;
    vg_common->device_status |= VIRTIO_STATUS_DRIVER;

    vg_common->device_feature_select = 0;
    uint32_t f0 = vg_common->device_feature;
    vg_virgl = !!(f0 & (1U << VIRTIO_GPU_F_VIRGL));
    vg_common->driver_feature_select = 0;
    vg_common->driver_feature = f0 & ((1U << VIRTIO_GPU_F_VIRGL) | (1U << VIRTIO_GPU_F_EDID));
    vg_common->device_feature_select = 1;
    uint32_t f1 = vg_common->device_feature;
    vg_common->driver_feature_select = 1;
    vg_common->driver_feature = f1 & 1U; /* VIRTIO_F_VERSION_1 */

    vg_common->device_status |= VIRTIO_STATUS_FEATURES_OK;

    /* Setup controlq (queue 0) */
    vg_common->queue_select = 0;
    uint16_t qsz = vg_common->queue_size;
    if (!qsz)
        return -1;
    if (qsz > VQ_SIZE)
        vg_common->queue_size = VQ_SIZE;
    vg_notify_off = vg_common->queue_notify_off;

    uint64_t qpage = pmm_alloc_zero();
    uint64_t dpage = pmm_alloc_zero();
    if (!qpage || !dpage)
        return -1;

    uint8_t *qva = (uint8_t *)P2V(qpage);
    vg_desc = (struct vring_desc *)qva;
    vg_avail = (struct vring_avail *)(qva + 512);
    vg_used = (struct vring_used *)(qva + 2048);
    vg_dma_pa = dpage;
    vg_dma_va = (uint8_t *)P2V(dpage);

    vg_common->queue_desc = qpage;
    vg_common->queue_driver = qpage + 512;
    vg_common->queue_device = qpage + 2048;
    vg_common->queue_enable = 1;
    vg_common->device_status |= VIRTIO_STATUS_DRIVER_OK;

    uint32_t w = (uint32_t)(fb_width() ? fb_width() : 1280);
    uint32_t h = (uint32_t)(fb_height() ? fb_height() : 800);
    struct virtio_gpu_ctrl_hdr req;
    struct virtio_gpu_resp_display_info rsp;
    memset(&req, 0, sizeof(req));
    req.type = VIRTIO_GPU_CMD_GET_DISPLAY_INFO;
    if (vg_send_cmd(&req, sizeof(req), &rsp, sizeof(rsp)) == 0 &&
        rsp.hdr.type == VIRTIO_GPU_RESP_OK_DISPLAY_INFO &&
        rsp.pmodes[0].enabled && rsp.pmodes[0].r.width) {
        w = rsp.pmodes[0].r.width;
        h = rsp.pmodes[0].r.height;
    }

    struct monis_drm_driver drv = {
        .name = "virtio_gpu",
        .date = "20261117",
        .desc = "VirtIO GPU (QEMU DRM/KMS)",
        .features = DRM_DRIVER_MODESET | DRM_DRIVER_GEM | DRM_DRIVER_RENDER | (vg_virgl ? DRM_DRIVER_VIRGL : 0),
        .pci_vendor = 0x1AF4,
        .pci_device = 0x1050,
        .width = w,
        .height = h,
        .refresh_hz = 60,
        .flush_fb = vg_flush_fb,
        .virgl_submit = vg_virgl ? vg_virgl_submit : NULL,
    };
    drm_register_driver(&drv);
    boot_ok("DRM: virtio_gpu 1AF4:1050 ready (%ux%u, virgl=%d)", w, h, vg_virgl ? 1 : 0);
    return 0;
}
