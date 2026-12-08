/* LinuxKPI DRM / GEM / KMS subsystem for Monis (/dev/dri/card0, /dev/dri/renderD128).
 * Provides real GEM dumb buffers (shm-backed for mmap), KMS mode/CRTC/connector/FB
 * queries, page-flipping, and driver registration for VirtIO-GPU, Intel i915, and NVIDIA. */
#include "drm/drm_monis.h"
#include "../include/fs.h"
#include "../include/mm.h"
#include "../include/lib.h"
#include "../include/gfx.h"
#include "../include/pci.h"
#include "../include/hw.h"
extern bool lx_ok(uint64_t p, uint64_t n, bool write);

#define MAX_GEM_OBJS   16384
#define MAX_DRM_FBS    64
#define MAX_SYNCOBJS   2048

struct drm_syncobj {
    bool     used;
    uint32_t handle;
    bool     signaled;
    uint64_t point;
};

struct drm_gem_obj {
    bool     used;
    uint32_t handle;
    uint32_t width, height, pitch, bpp;
    uint64_t size;
    struct shm *shm;
};

struct drm_fb_obj {
    bool     used;
    uint32_t fb_id;
    uint32_t width, height, pitch, bpp, depth;
    uint32_t handle;
};

struct drm_file_priv {
    bool     render_node;
    uint32_t last_map_handle;
};

static struct monis_drm_driver active_drv;
static bool drm_ready = false;
static struct drm_gem_obj gem_objs[MAX_GEM_OBJS];
static uint16_t gem_idx[16384]; /* O(1) direct cache: (slot + 1) keyed by handle & 16383 */
static struct drm_fb_obj  drm_fbs[MAX_DRM_FBS];
static struct drm_syncobj drm_syncobjs[MAX_SYNCOBJS];
static uint32_t next_handle = 1;
static uint32_t next_syncobj_handle = 1;
static uint32_t next_fb_id = 100;
static uint32_t active_fb_id = 100;
static uint64_t drm_flips = 0;

static struct drm_mode_modeinfo_uapi default_mode(void)
{
    struct drm_mode_modeinfo_uapi m;
    memset(&m, 0, sizeof(m));
    uint32_t w = active_drv.width ? active_drv.width : (uint32_t)(fb_width() ? fb_width() : 1920);
    uint32_t h = active_drv.height ? active_drv.height : (uint32_t)(fb_height() ? fb_height() : 1080);
    uint32_t hz = active_drv.refresh_hz ? active_drv.refresh_hz : 60;
    m.hdisplay = (uint16_t)w;
    m.hsync_start = (uint16_t)(w + 48);
    m.hsync_end = (uint16_t)(w + 96);
    m.htotal = (uint16_t)(w + 160);
    m.vdisplay = (uint16_t)h;
    m.vsync_start = (uint16_t)(h + 3);
    m.vsync_end = (uint16_t)(h + 8);
    m.vtotal = (uint16_t)(h + 30);
    m.vrefresh = hz;
    m.clock = (uint32_t)(((uint64_t)m.htotal * m.vtotal * hz) / 1000ULL);
    m.type = 0x48; /* DRM_MODE_TYPE_DRIVER | DRM_MODE_TYPE_PREFERRED */
    ksnprintf(m.name, sizeof(m.name), "%ux%u", w, h);
    return m;
}

static void drm_publish(void);
void drm_proc_refresh(void)
{
    if (drm_ready)
        drm_publish();
}

static void drm_publish(void)
{
    static char buf[1024];
    int n_gem = 0;
    for (int i = 0; i < MAX_GEM_OBJS; i++)
        if (gem_objs[i].used)
            n_gem++;
    int len = ksnprintf(buf, sizeof(buf),
                        "Monis DRM/KMS Subsystem (/dev/dri/card0, /dev/dri/renderD128)\n"
                        "Driver   : %s (%s)\n"
                        "PCI ID   : %04x:%04x\n"
                        "Mode     : %ux%u@%uHz\n"
                        "Features : MODESET=%d GEM=%d RENDER=%d VIRGL=%d\n"
                        "GEM Objs : %d/%d   PageFlips: %lu\n",
                        active_drv.name ? active_drv.name : "monis-drm",
                        active_drv.desc ? active_drv.desc : "Monis DRM",
                        active_drv.pci_vendor, active_drv.pci_device,
                        active_drv.width, active_drv.height, active_drv.refresh_hz,
                        !!(active_drv.features & DRM_DRIVER_MODESET),
                        !!(active_drv.features & DRM_DRIVER_GEM),
                        !!(active_drv.features & DRM_DRIVER_RENDER),
                        !!(active_drv.features & DRM_DRIVER_VIRGL),
                        n_gem, MAX_GEM_OBJS, (unsigned long)drm_flips);
    vfs_write_file("/proc/dri", buf, (size_t)len);
}

static void drm_publish_sysfs(void)
{
    char bdf[24], pci_dev[64], p[128], buf[256];
    uint16_t vid = active_drv.pci_vendor ? active_drv.pci_vendor : 0x10DE;
    uint16_t did = active_drv.pci_device ? active_drv.pci_device : 0x1F15;
    uint8_t bus = active_drv.pci_bus, slot = active_drv.pci_slot, func = active_drv.pci_func;
    if (!bus && !slot && !func && vid == 0x10DE)
        bus = 1;
    ksnprintf(bdf, sizeof bdf, "0000:%02x:%02x.%u", bus, slot, func);
    ksnprintf(pci_dev, sizeof pci_dev, "/sys/bus/pci/devices/%s", bdf);

    vfs_mkdir("/sys");
    vfs_mkdir("/sys/bus");
    vfs_mkdir("/sys/bus/pci");
    vfs_mkdir("/sys/bus/pci/devices");
    vfs_mkdir(pci_dev);
    vfs_mkdir("/sys/dev");
    vfs_mkdir("/sys/dev/char");
    vfs_mkdir("/sys/class");
    vfs_mkdir("/sys/class/drm");

    ksnprintf(buf, sizeof buf, "0x%04x\n", vid);
    ksnprintf(p, sizeof p, "%s/vendor", pci_dev);
    vfs_write_file(p, buf, strlen(buf));

    ksnprintf(buf, sizeof buf, "0x%04x\n", did);
    ksnprintf(p, sizeof p, "%s/device", pci_dev);
    vfs_write_file(p, buf, strlen(buf));

    ksnprintf(buf, sizeof buf, "0x%04x\n", vid);
    ksnprintf(p, sizeof p, "%s/subsystem_vendor", pci_dev);
    vfs_write_file(p, buf, strlen(buf));

    ksnprintf(buf, sizeof buf, "0x%04x\n", did);
    ksnprintf(p, sizeof p, "%s/subsystem_device", pci_dev);
    vfs_write_file(p, buf, strlen(buf));

    ksnprintf(p, sizeof p, "%s/revision", pci_dev);
    vfs_write_file(p, "0xa1\n", 5);

    ksnprintf(buf, sizeof buf,
              "DRIVER=%s\nPCI_CLASS=30000\nPCI_ID=%04X:%04X\nPCI_SUBSYS_ID=%04X:%04X\nPCI_SLOT_NAME=%s\n",
              active_drv.name ? active_drv.name : "nouveau", vid, did, vid, did, bdf);
    ksnprintf(p, sizeof p, "%s/uevent", pci_dev);
    vfs_write_file(p, buf, strlen(buf));

    uint8_t cfg[64];
    memset(cfg, 0, sizeof cfg);
    cfg[0] = (uint8_t)(vid & 0xFF); cfg[1] = (uint8_t)(vid >> 8);
    cfg[2] = (uint8_t)(did & 0xFF); cfg[3] = (uint8_t)(did >> 8);
    cfg[8] = 0xA1;
    cfg[11] = 0x03;
    cfg[0x2C] = cfg[0]; cfg[0x2D] = cfg[1];
    cfg[0x2E] = cfg[2]; cfg[0x2F] = cfg[3];
    ksnprintf(p, sizeof p, "%s/config", pci_dev);
    vfs_write_file(p, cfg, sizeof cfg);

    ksnprintf(p, sizeof p, "%s/subsystem", pci_dev);
    vfs_symlink("/sys/bus/pci", p);

    ksnprintf(p, sizeof p, "%s/drm", pci_dev);
    vfs_mkdir(p);
    ksnprintf(p, sizeof p, "%s/drm/card0", pci_dev);
    vfs_mkdir(p);
    ksnprintf(p, sizeof p, "%s/drm/renderD128", pci_dev);
    vfs_mkdir(p);

    /* Symlink .../device -> /sys/bus/pci/devices/0000:01:00.0 so libdrm realpath() parses 0000:01:00.0 */
    static const char *const nodes[4] = {
        "/sys/dev/char/226:0",
        "/sys/dev/char/226:128",
        "/sys/class/drm/card0",
        "/sys/class/drm/renderD128",
    };
    for (int i = 0; i < 4; i++) {
        vfs_mkdir(nodes[i]);
        ksnprintf(p, sizeof p, "%s/device", nodes[i]);
        vfs_symlink(pci_dev, p);
    }
    vfs_write_file("/sys/dev/char/226:0/uevent",
                   "MAJOR=226\nMINOR=0\nDEVNAME=dri/card0\nDEVTYPE=drm_minor\n", 56);
    vfs_write_file("/sys/dev/char/226:128/uevent",
                   "MAJOR=226\nMINOR=128\nDEVNAME=dri/renderD128\nDEVTYPE=drm_minor\n", 63);
}

void drm_register_driver(const struct monis_drm_driver *drv)
{
    if (!drv)
        return;
    active_drv = *drv;
    if (!active_drv.width)
        active_drv.width = (uint32_t)(fb_width() ? fb_width() : 1920);
    if (!active_drv.height)
        active_drv.height = (uint32_t)(fb_height() ? fb_height() : 1080);
    if (!active_drv.refresh_hz)
        active_drv.refresh_hz = 60;
    drm_ready = true;
    drm_publish();
    drm_publish_sysfs();
}

void drm_init(void)
{
    if (virtio_gpu_init() == 0)
        return;
    if (nvidia_turing_init() == 0) {
        extern void intel_i915_publish_telemetry(void);
        intel_i915_publish_telemetry();
        return;
    }
    if (intel_i915_init() == 0)
        return;

    const struct pci_info *gpu = NULL;
    for (int i = 0; i < pci_count(); i++) {
        const struct pci_info *p = pci_info_at(i);
        if (p && p->dev.class_code == 0x03) {
            gpu = p;
            if (p->dev.vendor == 0x10DE || p->dev.vendor == 0x8086)
                break;
        }
    }

    uint32_t hz = 60;
    if (gpu && gpu->dev.vendor == 0x10DE && gpu->dev.device == 0x1F15)
        hz = 144;

    struct monis_drm_driver fallback = {
        .name = (gpu && gpu->dev.vendor == 0x10DE) ? "monis-nvidia" :
                (gpu && gpu->dev.vendor == 0x8086) ? "monis-i915" : "monis-fb",
        .date = "20261117",
        .desc = (gpu && gpu->dev.vendor == 0x10DE) ? "NVIDIA GeForce RTX 2060 (KMS/FB)" :
                (gpu && gpu->dev.vendor == 0x8086) ? "Intel UHD Graphics (KMS/FB)" :
                "Monis Linear Framebuffer DRM",
        .features = DRM_DRIVER_MODESET | DRM_DRIVER_GEM | DRM_DRIVER_RENDER,
        .pci_vendor = gpu ? gpu->dev.vendor : 0,
        .pci_device = gpu ? gpu->dev.device : 0,
        .width = (uint32_t)(fb_width() ? fb_width() : 1920),
        .height = (uint32_t)(fb_height() ? fb_height() : 1080),
        .refresh_hz = hz,
        .flush_fb = NULL,
    };
    drm_register_driver(&fallback);
    boot_ok("DRM: /dev/dri/card0 ready (%s %04x:%04x, %ux%u@%uHz)",
            active_drv.name, active_drv.pci_vendor, active_drv.pci_device,
            active_drv.width, active_drv.height, active_drv.refresh_hz);
}

static struct drm_gem_obj *gem_find(uint32_t handle)
{
    if (!handle)
        return NULL;
    uint16_t cached = gem_idx[handle & 16383U];
    if (cached && cached <= MAX_GEM_OBJS) {
        struct drm_gem_obj *g = &gem_objs[cached - 1U];
        if (g->used && g->handle == handle)
            return g;
    }
    for (int i = 0; i < MAX_GEM_OBJS; i++) {
        if (gem_objs[i].used && gem_objs[i].handle == handle) {
            gem_idx[handle & 16383U] = (uint16_t)(i + 1);
            return &gem_objs[i];
        }
    }
    return NULL;
}

int drm_alloc_gem(uint64_t size, uint32_t *out_handle)
{
    int slot = -1;
    for (int i = 0; i < MAX_GEM_OBJS; i++) {
        if (!gem_objs[i].used) { slot = i; break; }
    }
    if (slot < 0)
        return -ENOSPC;
    uint64_t sz = ALIGN_UP(size ? size : PAGE_SIZE, PAGE_SIZE);
    struct shm *shm = shm_new(0);
    if (!shm)
        return -ENOMEM;
    if (shm_resize(shm, sz) < 0) {
        shm_unref(shm);
        return -ENOMEM;
    }
    gem_objs[slot].used = true;
    gem_objs[slot].handle = next_handle++;
    gem_objs[slot].size = sz;
    gem_objs[slot].shm = shm;
    gem_idx[gem_objs[slot].handle & 16383U] = (uint16_t)(slot + 1);
    if (out_handle)
        *out_handle = gem_objs[slot].handle;
    return 0;
}

int drm_gem_copy_out(uint32_t handle, void *dst, size_t max_len)
{
    struct drm_gem_obj *g = gem_find(handle);
    if (!g || !g->shm || !dst || !max_len)
        return -ENOENT;
    size_t n = g->size < max_len ? (size_t)g->size : max_len;
    return (shm_read(g->shm, 0, dst, n) >= 0) ? 0 : -EIO;
}

int drm_gem_copy_in(uint32_t handle, const void *src, size_t max_len)
{
    struct drm_gem_obj *g = gem_find(handle);
    if (!g || !g->shm || !src || !max_len)
        return -ENOENT;
    size_t n = g->size < max_len ? (size_t)g->size : max_len;
    return (shm_write(g->shm, 0, src, n) >= 0) ? 0 : -EIO;
}

int drm_gem_copy_out_off(uint32_t handle, uint64_t off, void *dst, size_t len)
{
    struct drm_gem_obj *g = gem_find(handle);
    if (!g || !g->shm || !dst || !len || off >= g->size)
        return -ENOENT;
    size_t n = (g->size - off) < len ? (size_t)(g->size - off) : len;
    return (shm_read(g->shm, off, dst, n) >= 0) ? 0 : -EIO;
}

int drm_gem_copy_in_off(uint32_t handle, uint64_t off, const void *src, size_t len)
{
    struct drm_gem_obj *g = gem_find(handle);
    if (!g || !g->shm || !src || !len || off >= g->size)
        return -ENOENT;
    size_t n = (g->size - off) < len ? (size_t)(g->size - off) : len;
    return (shm_write(g->shm, off, src, n) >= 0) ? 0 : -EIO;
}

int drm_gem_write32(uint32_t handle, uint64_t off, uint32_t val)
{
    struct drm_gem_obj *g = gem_find(handle);
    if (!g || !g->shm || off + 4 > g->size)
        return -ENOENT;
    return (shm_write(g->shm, off, &val, 4) == 4) ? 0 : -EIO;
}

uint64_t drm_gem_page_pa(uint32_t handle, uint64_t page_idx)
{
    struct drm_gem_obj *g = gem_find(handle);
    return (g && g->shm) ? shm_frame(g->shm, page_idx) : 0;
}

static void drm_release(struct file *f)
{
    if (f && f->priv) {
        kfree(f->priv);
        f->priv = NULL;
    }
}

static struct shm *drm_get_shm_op(struct file *f)
{
    if (!f || !f->priv)
        return NULL;
    struct drm_file_priv *fp = f->priv;
    struct drm_gem_obj *g = gem_find(fp->last_map_handle);
    return g ? g->shm : NULL;
}

static const struct fops drm_fops = {
    .mode = S_IFCHR,
    .read = NULL,
    .write = NULL,
    .release = drm_release,
    .get_shm = drm_get_shm_op,
};

struct file *monis_drm_open(const char *path, int flags, int *err)
{
    (void)flags;
    bool is_card = (strcmp(path, "/dev/dri/card0") == 0);
    bool is_render = (strcmp(path, "/dev/dri/renderD128") == 0);
    if (!is_card && !is_render) {
        *err = 0;
        return NULL;
    }
    if (!drm_ready)
        drm_init();
    struct drm_file_priv *fp = kmalloc(sizeof(*fp));
    struct file *f = kmalloc(sizeof(*f));
    if (!fp || !f) {
        kfree(fp);
        kfree(f);
        *err = -ENOMEM;
        return NULL;
    }
    memset(fp, 0, sizeof(*fp));
    memset(f, 0, sizeof(*f));
    fp->render_node = is_render;
    f->fops = &drm_fops;
    f->priv = fp;
    f->refs = 1;
    f->flags = O_RDWR;
#ifdef NV_SIM_DEFAULT
    kprintf("[nv-sim] drm_open %s\n", path);
#endif
    return f;
}

bool monis_drm_is(const struct file *f)
{
    return f && f->fops == &drm_fops;
}

uint64_t monis_drm_rdev(const struct file *f)
{
    if (!f || f->fops != &drm_fops || !f->priv)
        return 0;
    const struct drm_file_priv *fp = (const struct drm_file_priv *)f->priv;
    return (226ULL << 8) | (fp->render_node ? 128ULL : 0ULL);
}

struct shm *monis_drm_get_shm(struct file *f)
{
    return drm_get_shm_op(f);
}

struct shm *monis_drm_get_shm_for_offset(struct file *f, uint64_t off)
{
    if (!f || !f->priv)
        return NULL;
    uint32_t h = (uint32_t)(off >> 12);
    if (h) {
        struct drm_gem_obj *g = gem_find(h);
        if (g && g->shm) {
            extern void nvidia_gem_mark_mapped(uint32_t handle);
            nvidia_gem_mark_mapped(h);
            return g->shm;
        }
    }
    return drm_get_shm_op(f);
}

static int copy_str_field(char *user_dst, uint64_t *user_len, const char *src)
{
    if (!src) src = "";
    size_t slen = strlen(src);
    uint64_t cap = *user_len;
    *user_len = slen;
    if (user_dst && cap > 0) {
        size_t cp = MIN(slen, (size_t)cap);
        if (!lx_ok((uint64_t)user_dst, cp + (cp < cap ? 1 : 0), true))
            return -EFAULT;
        memcpy(user_dst, src, cp);
        if (cp < cap)
            user_dst[cp] = '\0';
    }
    return 0;
}

int64_t monis_drm_ioctl(struct file *f, uint64_t req, uint64_t arg)
{
    if (!f || !f->priv)
        return -EBADF;
    if (DRM_IOCTL_TYPE(req) != 'd')
        return -ENOTTY;
    struct drm_file_priv *fp = f->priv;
    uint32_t nr = DRM_IOCTL_NR(req);
#ifdef NV_SIM_DEFAULT
    kprintf("[nv-sim] monis_drm_ioctl nr=0x%02x sz=%u\n", nr, (unsigned)((req >> 16) & 0x3FFFU));
#endif

    switch (nr) {
    case DRM_NR_VERSION: {
        struct drm_version_uapi v;
        if (!arg || !lx_ok(arg, sizeof(v), true))
            return -EFAULT;
        memcpy(&v, (const void *)arg, sizeof(v));
        v.version_major = 1;
        v.version_minor = 6;
        v.version_patchlevel = 0;
        if (copy_str_field(v.name, &v.name_len, active_drv.name ? active_drv.name : "monis-drm") < 0 ||
            copy_str_field(v.date, &v.date_len, active_drv.date ? active_drv.date : "20261117") < 0 ||
            copy_str_field(v.desc, &v.desc_len, active_drv.desc ? active_drv.desc : "Monis DRM") < 0)
            return -EFAULT;
        memcpy((void *)arg, &v, sizeof(v));
        return 0;
    }
    case DRM_NR_GET_CAP: {
        struct drm_get_cap_uapi c;
        if (!arg || !lx_ok(arg, sizeof(c), true))
            return -EFAULT;
        memcpy(&c, (const void *)arg, sizeof(c));
        switch (c.capability) {
        case DRM_CAP_DUMB_BUFFER:          c.value = 1; break;
        case DRM_CAP_PRIME:                c.value = 3; break; /* IMPORT | EXPORT */
        case DRM_CAP_TIMESTAMP_MONOTONIC:  c.value = 1; break;
        case DRM_CAP_DUMB_PREFERRED_DEPTH: c.value = 24; break;
        case DRM_CAP_CURSOR_WIDTH:         c.value = 64; break;
        case DRM_CAP_CURSOR_HEIGHT:        c.value = 64; break;
        case 0x13: /* DRM_CAP_SYNCOBJ */   c.value = 1; break;
        case 0x14: /* DRM_CAP_SYNCOBJ_TIMELINE */ c.value = 1; break;
        default:                           c.value = 0; break;
        }
        memcpy((void *)arg, &c, sizeof(c));
        return 0;
    }
    case 0x09: { /* DRM_IOCTL_GEM_CLOSE */
        struct { uint32_t handle, pad; } gc;
        if (!arg || !lx_ok(arg, sizeof(gc), false))
            return -EFAULT;
        memcpy(&gc, (const void *)arg, sizeof(gc));
        struct drm_gem_obj *g = gem_find(gc.handle);
        if (!g)
            return -ENOENT;
        extern void nvidia_gem_close_notify(uint32_t handle);
        nvidia_gem_close_notify(gc.handle);
        if (gem_idx[gc.handle & 16383U] == (uint16_t)((g - gem_objs) + 1))
            gem_idx[gc.handle & 16383U] = 0;
        if (g->shm)
            shm_unref(g->shm);
        memset(g, 0, sizeof(*g));
        return 0;
    }
    case DRM_NR_SET_CLIENT_CAP:
    case DRM_NR_SET_MASTER:
    case DRM_NR_DROP_MASTER:
        return 0;

    case DRM_NR_MODE_GETRESOURCES: {
        struct drm_mode_card_res_uapi r;
        if (!arg || !lx_ok(arg, sizeof(r), true))
            return -EFAULT;
        memcpy(&r, (const void *)arg, sizeof(r));
        uint32_t crtc_id = 10, conn_id = 20, enc_id = 30, fb_id = active_fb_id;
        if (r.fb_id_ptr && r.count_fbs >= 1 && lx_ok(r.fb_id_ptr, 4, true))
            memcpy((void *)r.fb_id_ptr, &fb_id, 4);
        if (r.crtc_id_ptr && r.count_crtcs >= 1 && lx_ok(r.crtc_id_ptr, 4, true))
            memcpy((void *)r.crtc_id_ptr, &crtc_id, 4);
        if (r.connector_id_ptr && r.count_connectors >= 1 && lx_ok(r.connector_id_ptr, 4, true))
            memcpy((void *)r.connector_id_ptr, &conn_id, 4);
        if (r.encoder_id_ptr && r.count_encoders >= 1 && lx_ok(r.encoder_id_ptr, 4, true))
            memcpy((void *)r.encoder_id_ptr, &enc_id, 4);
        r.count_fbs = 1;
        r.count_crtcs = 1;
        r.count_connectors = 1;
        r.count_encoders = 1;
        r.min_width = 640;  r.max_width = 4096;
        r.min_height = 480; r.max_height = 4096;
        memcpy((void *)arg, &r, sizeof(r));
        return 0;
    }
    case DRM_NR_MODE_GETCRTC: {
        struct drm_mode_crtc_uapi c;
        if (!arg || !lx_ok(arg, sizeof(c), true))
            return -EFAULT;
        memcpy(&c, (const void *)arg, sizeof(c));
        c.crtc_id = 10;
        c.fb_id = active_fb_id;
        c.x = 0; c.y = 0;
        c.gamma_size = 256;
        c.mode_valid = 1;
        c.mode = default_mode();
        memcpy((void *)arg, &c, sizeof(c));
        return 0;
    }
    case DRM_NR_MODE_GETENCODER: {
        struct drm_mode_get_encoder_uapi e;
        if (!arg || !lx_ok(arg, sizeof(e), true))
            return -EFAULT;
        memset(&e, 0, sizeof(e));
        e.encoder_id = 30;
        e.encoder_type = 2; /* TMDS */
        e.crtc_id = 10;
        e.possible_crtcs = 1;
        e.possible_clones = 1;
        memcpy((void *)arg, &e, sizeof(e));
        return 0;
    }
    case DRM_NR_MODE_GETCONNECTOR: {
        struct drm_mode_get_connector_uapi cn;
        if (!arg || !lx_ok(arg, sizeof(cn), true))
            return -EFAULT;
        memcpy(&cn, (const void *)arg, sizeof(cn));
        struct drm_mode_modeinfo_uapi mode = default_mode();
        uint32_t enc = 30;
        if (cn.encoders_ptr && cn.count_encoders >= 1 && lx_ok(cn.encoders_ptr, 4, true))
            memcpy((void *)cn.encoders_ptr, &enc, 4);
        if (cn.modes_ptr && cn.count_modes >= 1 && lx_ok(cn.modes_ptr, sizeof(mode), true))
            memcpy((void *)cn.modes_ptr, &mode, sizeof(mode));
        cn.count_modes = 1;
        cn.count_props = 0;
        cn.count_encoders = 1;
        cn.encoder_id = 30;
        cn.connector_id = 20;
        cn.connector_type = 14; /* eDP */
        cn.connector_type_id = 1;
        cn.connection = 1; /* connected */
        cn.mm_width = 344;
        cn.mm_height = 194;
        cn.subpixel = 1;
        memcpy((void *)arg, &cn, sizeof(cn));
        return 0;
    }
    case DRM_NR_MODE_CREATE_DUMB: {
        struct drm_mode_create_dumb_uapi d;
        if (!arg || !lx_ok(arg, sizeof(d), true))
            return -EFAULT;
        memcpy(&d, (const void *)arg, sizeof(d));
        if (!d.width || !d.height || d.width > 4096 || d.height > 4096)
            return -EINVAL;
        uint32_t bpp = d.bpp ? d.bpp : 32;
        uint32_t pitch = ALIGN_UP(d.width * ((bpp + 7) / 8), 64);
        uint64_t size = ALIGN_UP((uint64_t)pitch * d.height, PAGE_SIZE);
        int slot = -1;
        for (int i = 0; i < MAX_GEM_OBJS; i++) {
            if (!gem_objs[i].used) {
                slot = i;
                break;
            }
        }
        if (slot < 0)
            return -ENOSPC;
        struct shm *shm = shm_new(0);
        if (!shm)
            return -ENOMEM;
        if (shm_resize(shm, size) < 0) {
            shm_unref(shm);
            return -ENOMEM;
        }
        gem_objs[slot].used = true;
        gem_objs[slot].handle = next_handle++;
        gem_objs[slot].width = d.width;
        gem_objs[slot].height = d.height;
        gem_objs[slot].pitch = pitch;
        gem_objs[slot].bpp = bpp;
        gem_objs[slot].size = size;
        gem_objs[slot].shm = shm;
        d.handle = gem_objs[slot].handle;
        d.pitch = pitch;
        d.size = size;
        memcpy((void *)arg, &d, sizeof(d));
        drm_publish();
        return 0;
    }
    case DRM_NR_MODE_MAP_DUMB: {
        struct drm_mode_map_dumb_uapi m;
        if (!arg || !lx_ok(arg, sizeof(m), true))
            return -EFAULT;
        memcpy(&m, (const void *)arg, sizeof(m));
        struct drm_gem_obj *g = gem_find(m.handle);
        if (!g)
            return -ENOENT;
        fp->last_map_handle = g->handle;
        m.offset = (uint64_t)g->handle << 12;
        memcpy((void *)arg, &m, sizeof(m));
        return 0;
    }
    case DRM_NR_MODE_DESTROY_DUMB: {
        struct drm_mode_destroy_dumb_uapi d;
        if (!arg || !lx_ok(arg, sizeof(d), false))
            return -EFAULT;
        memcpy(&d, (const void *)arg, sizeof(d));
        struct drm_gem_obj *g = gem_find(d.handle);
        if (!g)
            return -ENOENT;
        if (g->shm)
            shm_unref(g->shm);
        memset(g, 0, sizeof(*g));
        drm_publish();
        return 0;
    }
    case DRM_NR_MODE_ADDFB: {
        struct drm_mode_fb_cmd_uapi fb;
        if (!arg || !lx_ok(arg, sizeof(fb), true))
            return -EFAULT;
        memcpy(&fb, (const void *)arg, sizeof(fb));
        if (!gem_find(fb.handle))
            return -ENOENT;
        int slot = -1;
        for (int i = 0; i < MAX_DRM_FBS; i++) {
            if (!drm_fbs[i].used) {
                slot = i;
                break;
            }
        }
        if (slot < 0)
            return -ENOSPC;
        drm_fbs[slot].used = true;
        drm_fbs[slot].fb_id = next_fb_id++;
        drm_fbs[slot].width = fb.width;
        drm_fbs[slot].height = fb.height;
        drm_fbs[slot].pitch = fb.pitch;
        drm_fbs[slot].bpp = fb.bpp;
        drm_fbs[slot].depth = fb.depth;
        drm_fbs[slot].handle = fb.handle;
        fb.fb_id = drm_fbs[slot].fb_id;
        memcpy((void *)arg, &fb, sizeof(fb));
        return 0;
    }
    case DRM_NR_MODE_ADDFB2: {
        struct {
            uint32_t fb_id, width, height, pixel_format, flags;
            uint32_t handles[4], pitches[4], offsets[4];
            uint64_t modifier[4];
        } fb2;
        if (!arg || !lx_ok(arg, sizeof(fb2), true))
            return -EFAULT;
        memcpy(&fb2, (const void *)arg, sizeof(fb2));
        if (!gem_find(fb2.handles[0]))
            return -ENOENT;
        int slot = -1;
        for (int i = 0; i < MAX_DRM_FBS; i++) {
            if (!drm_fbs[i].used) { slot = i; break; }
        }
        if (slot < 0)
            return -ENOSPC;
        drm_fbs[slot].used = true;
        drm_fbs[slot].fb_id = next_fb_id++;
        drm_fbs[slot].width = fb2.width;
        drm_fbs[slot].height = fb2.height;
        drm_fbs[slot].pitch = fb2.pitches[0] ? fb2.pitches[0] : fb2.width * 4U;
        drm_fbs[slot].bpp = 32;
        drm_fbs[slot].depth = 24;
        drm_fbs[slot].handle = fb2.handles[0];
        fb2.fb_id = drm_fbs[slot].fb_id;
        memcpy((void *)arg, &fb2, sizeof(fb2));
        return 0;
    }
    case DRM_NR_MODE_RMFB: {
        uint32_t fbid = 0;
        if (!arg || !lx_ok(arg, 4, false))
            return -EFAULT;
        memcpy(&fbid, (const void *)arg, 4);
        for (int i = 0; i < MAX_DRM_FBS; i++) {
            if (drm_fbs[i].used && drm_fbs[i].fb_id == fbid) {
                memset(&drm_fbs[i], 0, sizeof(drm_fbs[i]));
                return 0;
            }
        }
        return -ENOENT;
    }
    case DRM_NR_MODE_SETCRTC:
    case DRM_NR_MODE_PAGE_FLIP: {
        uint32_t fbid = active_fb_id;
        if (nr == DRM_NR_MODE_PAGE_FLIP && arg && lx_ok(arg, sizeof(struct drm_mode_crtc_page_flip_uapi), false)) {
            struct drm_mode_crtc_page_flip_uapi pf;
            memcpy(&pf, (const void *)arg, sizeof(pf));
            fbid = pf.fb_id;
        } else if (nr == DRM_NR_MODE_SETCRTC && arg && lx_ok(arg, sizeof(struct drm_mode_crtc_uapi), false)) {
            struct drm_mode_crtc_uapi cr;
            memcpy(&cr, (const void *)arg, sizeof(cr));
            fbid = cr.fb_id;
        }
        active_fb_id = fbid;
        drm_flips++;
        drm_publish();
        for (int i = 0; i < MAX_DRM_FBS; i++) {
            if (drm_fbs[i].used && drm_fbs[i].fb_id == fbid) {
                struct drm_gem_obj *g = gem_find(drm_fbs[i].handle);
                if (g && g->shm && active_drv.flush_fb)
                    active_drv.flush_fb(drm_fbs[i].width, drm_fbs[i].height, drm_fbs[i].pitch, g->shm);
                break;
            }
        }
        return 0;
    }
    case DRM_NR_MODE_DIRTYFB:
    case DRM_NR_MODE_CURSOR:
    case DRM_NR_MODE_CURSOR2:
        return 0;
    case DRM_NR_MODE_GETPLANERESOURCES: {
        struct { uint64_t plane_id_ptr; uint32_t count_planes; uint32_t pad; } pr;
        if (!arg || !lx_ok(arg, sizeof(pr), true))
            return -EFAULT;
        memcpy(&pr, (const void *)arg, sizeof(pr));
        uint32_t pid = 40;
        if (pr.plane_id_ptr && pr.count_planes >= 1 && lx_ok(pr.plane_id_ptr, 4, true))
            memcpy((void *)pr.plane_id_ptr, &pid, 4);
        pr.count_planes = 1;
        memcpy((void *)arg, &pr, sizeof(pr));
        return 0;
    }
    case DRM_NR_MODE_GETPLANE: {
        struct {
            uint32_t plane_id, crtc_id, fb_id, possible_crtcs, gamma_size, count_format_types;
            uint64_t format_type_ptr;
        } pl;
        if (!arg || !lx_ok(arg, sizeof(pl), true))
            return -EFAULT;
        memcpy(&pl, (const void *)arg, sizeof(pl));
        static const uint32_t fmts[2] = { 0x34325258U /* XRGB8888 */, 0x34325241U /* ARGB8888 */ };
        if (pl.format_type_ptr && pl.count_format_types >= 2 && lx_ok(pl.format_type_ptr, sizeof(fmts), true))
            memcpy((void *)pl.format_type_ptr, fmts, sizeof(fmts));
        pl.plane_id = 40;
        pl.crtc_id = 10;
        pl.fb_id = active_fb_id;
        pl.possible_crtcs = 1;
        pl.gamma_size = 0;
        pl.count_format_types = 2;
        memcpy((void *)arg, &pl, sizeof(pl));
        return 0;
    }
    case DRM_NR_PRIME_HANDLE_TO_FD: {
        struct { uint32_t handle, flags; int32_t fd; } ph;
        if (!arg || !lx_ok(arg, sizeof(ph), true))
            return -EFAULT;
        memcpy(&ph, (const void *)arg, sizeof(ph));
        struct drm_gem_obj *g = gem_find(ph.handle);
        if (!g || !g->shm)
            return -ENOENT;
        extern void nvidia_gem_mark_exported(uint32_t handle);
        nvidia_gem_mark_exported(ph.handle);
        extern int monis_prime_export_shm(struct shm *shm, int cloexec);
        int fd = monis_prime_export_shm(g->shm, !!(ph.flags & 02000000));
        if (fd < 0)
            return fd;
        ph.fd = fd;
        memcpy((void *)arg, &ph, sizeof(ph));
        return 0;
    }
    case DRM_NR_PRIME_FD_TO_HANDLE: {
        struct { uint32_t handle, flags; int32_t fd; } ph;
        if (!arg || !lx_ok(arg, sizeof(ph), true))
            return -EFAULT;
        memcpy(&ph, (const void *)arg, sizeof(ph));
        extern struct shm *monis_prime_import_fd(int fd);
        struct shm *shm = monis_prime_import_fd(ph.fd);
        if (!shm)
            return -EBADF;
        int slot = -1;
        for (int i = 0; i < MAX_GEM_OBJS; i++) {
            if (!gem_objs[i].used) { slot = i; break; }
        }
        if (slot < 0) {
            shm_unref(shm);
            return -ENOSPC;
        }
        gem_objs[slot].used = true;
        gem_objs[slot].handle = next_handle++;
        gem_objs[slot].size = shm->size;
        gem_objs[slot].shm = shm;
        gem_idx[gem_objs[slot].handle & 16383U] = (uint16_t)(slot + 1);
        extern void nvidia_gem_import_notify(uint32_t handle, uint64_t size);
        nvidia_gem_import_notify(gem_objs[slot].handle, shm->size);
        ph.handle = gem_objs[slot].handle;
        memcpy((void *)arg, &ph, sizeof(ph));
        drm_publish();
        return 0;
    }
    case 0xBF: { /* DRM_IOCTL_SYNCOBJ_CREATE */
        struct { uint32_t handle, flags; } sc;
        if (!arg || !lx_ok(arg, sizeof(sc), true))
            return -EFAULT;
        memcpy(&sc, (const void *)arg, sizeof(sc));
        for (int i = 0; i < MAX_SYNCOBJS; i++) {
            if (!drm_syncobjs[i].used) {
                drm_syncobjs[i].used = true;
                drm_syncobjs[i].handle = next_syncobj_handle++;
                drm_syncobjs[i].signaled = !!(sc.flags & 1U);
                drm_syncobjs[i].point = (sc.flags & 1U) ? 1ULL : 0ULL;
                sc.handle = drm_syncobjs[i].handle;
                memcpy((void *)arg, &sc, sizeof(sc));
                return 0;
            }
        }
        return -ENOSPC;
    }
    case 0xC0: { /* DRM_IOCTL_SYNCOBJ_DESTROY */
        struct { uint32_t handle, pad; } sd;
        if (!arg || !lx_ok(arg, sizeof(sd), false))
            return -EFAULT;
        memcpy(&sd, (const void *)arg, sizeof(sd));
        for (int i = 0; i < MAX_SYNCOBJS; i++) {
            if (drm_syncobjs[i].used && drm_syncobjs[i].handle == sd.handle) {
                drm_syncobjs[i].used = false;
                return 0;
            }
        }
        return -ENOENT;
    }
    case 0xC3: { /* DRM_IOCTL_SYNCOBJ_WAIT */
        struct { uint64_t handles; int64_t timeout_nsec; uint32_t count_handles, flags, first_signaled, pad; } sw;
        if (!arg || !lx_ok(arg, sizeof(sw), true))
            return -EFAULT;
        memcpy(&sw, (const void *)arg, sizeof(sw));
        sw.first_signaled = 0;
        memcpy((void *)arg, &sw, sizeof(sw));
        return 0;
    }
    case 0xC4: { /* DRM_IOCTL_SYNCOBJ_RESET */
        struct { uint64_t handles; uint32_t count_handles, pad; } sr;
        if (!arg || !lx_ok(arg, sizeof(sr), false))
            return -EFAULT;
        memcpy(&sr, (const void *)arg, sizeof(sr));
        for (uint32_t k = 0; k < sr.count_handles && k < 32; k++) {
            uint32_t h = 0;
            if (lx_ok(sr.handles + (uint64_t)k * 4, 4, false))
                memcpy(&h, (const void *)(sr.handles + (uint64_t)k * 4), 4);
            for (int i = 0; i < MAX_SYNCOBJS; i++)
                if (drm_syncobjs[i].used && drm_syncobjs[i].handle == h) {
                    drm_syncobjs[i].signaled = false;
                    drm_syncobjs[i].point = 0;
                    break;
                }
        }
        return 0;
    }
    case 0xC5: { /* DRM_IOCTL_SYNCOBJ_SIGNAL */
        struct { uint64_t handles; uint32_t count_handles, pad; } ss;
        if (!arg || !lx_ok(arg, sizeof(ss), false))
            return -EFAULT;
        memcpy(&ss, (const void *)arg, sizeof(ss));
        for (uint32_t k = 0; k < ss.count_handles && k < 32; k++) {
            uint32_t h = 0;
            if (lx_ok(ss.handles + (uint64_t)k * 4, 4, false))
                memcpy(&h, (const void *)(ss.handles + (uint64_t)k * 4), 4);
            for (int i = 0; i < MAX_SYNCOBJS; i++)
                if (drm_syncobjs[i].used && drm_syncobjs[i].handle == h) {
                    drm_syncobjs[i].signaled = true;
                    drm_syncobjs[i].point++;
                    break;
                }
        }
        return 0;
    }
    case 0xCA:   /* DRM_IOCTL_SYNCOBJ_TIMELINE_WAIT */
    case 0xCD:   /* DRM_IOCTL_SYNCOBJ_TIMELINE_SIGNAL */
        return 0;
    case 0xCB: { /* DRM_IOCTL_SYNCOBJ_QUERY */
        struct { uint64_t handles, points; uint32_t count_handles, flags; } sq;
        if (!arg || !lx_ok(arg, sizeof(sq), false))
            return -EFAULT;
        memcpy(&sq, (const void *)arg, sizeof(sq));
        for (uint32_t k = 0; k < sq.count_handles && k < 32; k++) {
            uint32_t h = 0;
            uint64_t pt = 1;
            if (lx_ok(sq.handles + (uint64_t)k * 4, 4, false))
                memcpy(&h, (const void *)(sq.handles + (uint64_t)k * 4), 4);
            for (int i = 0; i < MAX_SYNCOBJS; i++)
                if (drm_syncobjs[i].used && drm_syncobjs[i].handle == h) {
                    pt = drm_syncobjs[i].point;
                    break;
                }
            if (lx_ok(sq.points + (uint64_t)k * 8, 8, true))
                memcpy((void *)(sq.points + (uint64_t)k * 8), &pt, 8);
        }
        return 0;
    }
    default:
        /* Driver-specific 3D / GEM ioctls (DRM_COMMAND_BASE = 0x40 .. 0x9F) */
        if (nr >= 0x40 && nr < 0xA0) {
            uint32_t drv_nr = nr - 0x40;
            if (active_drv.drv_ioctl) {
                int64_t rc = active_drv.drv_ioctl(drv_nr, arg);
                if (rc == 0 && (drv_nr == 0x40 || drv_nr == 0x44) && arg && lx_ok(arg, 4, false)) {
                    uint32_t h = 0;
                    memcpy(&h, (const void *)arg, 4);
                    if (gem_find(h))
                        fp->last_map_handle = h;
                }
                return rc;
            }
            if (active_drv.name && strcmp(active_drv.name, "virtio_gpu") == 0) {
                if (drv_nr == 0x00 && arg && lx_ok(arg, 16, true)) {
                    /* VIRTGPU_MAP */
                    struct { uint64_t offset; uint32_t handle, pad; } vm;
                    memcpy(&vm, (const void *)arg, sizeof(vm));
                    struct drm_gem_obj *g = gem_find(vm.handle);
                    if (!g) return -ENOENT;
                    fp->last_map_handle = g->handle;
                    vm.offset = (uint64_t)g->handle << 12;
                    memcpy((void *)arg, &vm, sizeof(vm));
                    return 0;
                }
                if (drv_nr == 0x03 && arg && lx_ok(arg, 16, true)) {
                    /* VIRTGPU_GETPARAM */
                    struct { uint64_t param, value; } gp;
                    memcpy(&gp, (const void *)arg, sizeof(gp));
                    uint64_t val = (gp.param == 1) ? !!(active_drv.features & DRM_DRIVER_VIRGL) : 1;
                    if (gp.value && lx_ok(gp.value, 8, true))
                        memcpy((void *)gp.value, &val, 8);
                    return 0;
                }
                if (drv_nr == 0x04 && arg && lx_ok(arg, 56, true)) {
                    /* VIRTGPU_RESOURCE_CREATE */
                    struct {
                        uint32_t target, format, bind, width, height, depth;
                        uint32_t array_size, last_level, nr_samples, flags;
                        uint32_t bo_handle, res_handle, size, stride;
                    } rc;
                    memcpy(&rc, (const void *)arg, sizeof(rc));
                    int slot = -1;
                    for (int i = 0; i < MAX_GEM_OBJS; i++) {
                        if (!gem_objs[i].used) { slot = i; break; }
                    }
                    if (slot < 0) return -ENOSPC;
                    uint64_t req_sz = rc.size ? rc.size : (uint64_t)(rc.width ? rc.width : 64) * (rc.height ? rc.height : 64) * 4ULL;
                    uint64_t sz = ALIGN_UP(req_sz, PAGE_SIZE);
                    struct shm *shm = shm_new(0);
                    if (!shm) return -ENOMEM;
                    if (shm_resize(shm, sz) < 0) { shm_unref(shm); return -ENOMEM; }
                    gem_objs[slot].used = true;
                    gem_objs[slot].handle = next_handle++;
                    gem_objs[slot].width = rc.width;
                    gem_objs[slot].height = rc.height;
                    gem_objs[slot].pitch = rc.stride ? rc.stride : rc.width * 4U;
                    gem_objs[slot].bpp = 32;
                    gem_objs[slot].size = sz;
                    gem_objs[slot].shm = shm;
                    rc.bo_handle = gem_objs[slot].handle;
                    rc.res_handle = gem_objs[slot].handle;
                    rc.size = (uint32_t)sz;
                    rc.stride = gem_objs[slot].pitch;
                    memcpy((void *)arg, &rc, sizeof(rc));
                    drm_publish();
                    return 0;
                }
                if (drv_nr == 0x05 && arg && lx_ok(arg, 16, true)) {
                    /* VIRTGPU_RESOURCE_INFO */
                    struct { uint32_t bo_handle, res_handle, size, blob_mem; } ri;
                    memcpy(&ri, (const void *)arg, sizeof(ri));
                    struct drm_gem_obj *g = gem_find(ri.bo_handle);
                    if (!g) return -ENOENT;
                    ri.res_handle = g->handle;
                    ri.size = (uint32_t)g->size;
                    ri.blob_mem = 0;
                    memcpy((void *)arg, &ri, sizeof(ri));
                    return 0;
                }
                if (drv_nr == 0x02 && active_drv.virgl_submit && arg && lx_ok(arg, 32, false)) {
                    /* VIRTGPU_EXECBUFFER */
                    struct { uint32_t flags, size, handle, bo_handles, num_bo_handles; uint64_t command; } eb;
                    memcpy(&eb, (const void *)arg, sizeof(eb));
                    if (eb.command && eb.size && eb.size <= 3072 && lx_ok(eb.command, eb.size, false))
                        return active_drv.virgl_submit(1, (const void *)eb.command, eb.size);
                    return 0;
                }
                if (drv_nr == 0x01 || drv_nr == 0x06 || drv_nr == 0x07 ||
                    drv_nr == 0x08 || drv_nr == 0x09 || drv_nr == 0x0A || drv_nr == 0x0B)
                    return 0; /* RESOURCE_MAP / TRANSFER / WAIT / GET_CAPS / CONTEXT_INIT */
            }
            if (active_drv.name && strcmp(active_drv.name, "nouveau") == 0) {
                uint32_t drv_nr = nr - 0x40;
                if (drv_nr == 0x00 && arg && lx_ok(arg, 16, true)) {
                    /* NOUVEAU_GETPARAM: CHIPSET_ID=11 (TU106=0x166), FB_SIZE=12 */
                    struct { uint64_t param, value; } np;
                    memcpy(&np, (const void *)arg, sizeof(np));
                    if (np.param == 11) np.value = 0x166ULL;      /* NV_CHIPSET_TU106 */
                    else if (np.param == 12) np.value = 256ULL << 20;
                    else np.value = 1;
                    memcpy((void *)arg, &np, sizeof(np));
                    return 0;
                }
            }
        }
        return -ENOTTY;
    }
}
