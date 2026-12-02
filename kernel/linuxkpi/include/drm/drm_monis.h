#ifndef _MONIS_DRM_H
#define _MONIS_DRM_H

#include <stdint.h>
#include <stdbool.h>
#include <stddef.h>

/* Standard Linux DRM UAPI ioctl numbers (type 'd' = 0x64) */
#define DRM_IOCTL_NR(req)           ((uint32_t)((req) & 0xFFU))
#define DRM_IOCTL_TYPE(req)         ((uint32_t)(((req) >> 8) & 0xFFU))

#define DRM_NR_VERSION              0x00
#define DRM_NR_GET_CAP              0x0C
#define DRM_NR_SET_CLIENT_CAP       0x0D
#define DRM_NR_SET_MASTER           0x1E
#define DRM_NR_DROP_MASTER          0x1F
#define DRM_NR_PRIME_HANDLE_TO_FD   0x2D
#define DRM_NR_PRIME_FD_TO_HANDLE   0x2E
#define DRM_NR_MODE_GETRESOURCES    0xA0
#define DRM_NR_MODE_GETCRTC         0xA1
#define DRM_NR_MODE_SETCRTC         0xA2
#define DRM_NR_MODE_CURSOR          0xA3
#define DRM_NR_MODE_GETENCODER      0xA6
#define DRM_NR_MODE_GETCONNECTOR    0xA7
#define DRM_NR_MODE_ADDFB           0xAE
#define DRM_NR_MODE_RMFB            0xAF
#define DRM_NR_MODE_PAGE_FLIP       0xB0
#define DRM_NR_MODE_DIRTYFB         0xB1
#define DRM_NR_MODE_CREATE_DUMB     0xB2
#define DRM_NR_MODE_MAP_DUMB        0xB3
#define DRM_NR_MODE_DESTROY_DUMB    0xB4
#define DRM_NR_MODE_GETPLANERESOURCES 0xB5
#define DRM_NR_MODE_GETPLANE        0xB6
#define DRM_NR_MODE_ADDFB2          0xB8
#define DRM_NR_MODE_CURSOR2         0xBB

#define DRM_CAP_DUMB_BUFFER         0x01
#define DRM_CAP_VBLANK_HIGH_CRTC    0x02
#define DRM_CAP_DUMB_PREFERRED_DEPTH 0x03
#define DRM_CAP_DUMB_PREFER_SHADOW  0x04
#define DRM_CAP_PRIME               0x05
#define DRM_CAP_TIMESTAMP_MONOTONIC 0x06
#define DRM_CAP_CURSOR_WIDTH        0x08
#define DRM_CAP_CURSOR_HEIGHT       0x09

#define DRM_DRIVER_MODESET          (1U << 0)
#define DRM_DRIVER_GEM              (1U << 1)
#define DRM_DRIVER_RENDER           (1U << 2)
#define DRM_DRIVER_VIRGL            (1U << 3)

struct drm_version_uapi {
    int version_major;
    int version_minor;
    int version_patchlevel;
    uint64_t name_len;
    char *name;
    uint64_t date_len;
    char *date;
    uint64_t desc_len;
    char *desc;
};

struct drm_get_cap_uapi {
    uint64_t capability;
    uint64_t value;
};

struct drm_mode_card_res_uapi {
    uint64_t fb_id_ptr;
    uint64_t crtc_id_ptr;
    uint64_t connector_id_ptr;
    uint64_t encoder_id_ptr;
    uint32_t count_fbs;
    uint32_t count_crtcs;
    uint32_t count_connectors;
    uint32_t count_encoders;
    uint32_t min_width, max_width;
    uint32_t min_height, max_height;
};

struct drm_mode_modeinfo_uapi {
    uint32_t clock;
    uint16_t hdisplay, hsync_start, hsync_end, htotal, hskew;
    uint16_t vdisplay, vsync_start, vsync_end, vtotal, vscan;
    uint32_t vrefresh;
    uint32_t flags;
    uint32_t type;
    char name[32];
};

struct drm_mode_crtc_uapi {
    uint64_t set_connectors_ptr;
    uint32_t count_connectors;
    uint32_t crtc_id;
    uint32_t fb_id;
    uint32_t x, y;
    uint32_t gamma_size;
    uint32_t mode_valid;
    struct drm_mode_modeinfo_uapi mode;
};

struct drm_mode_get_encoder_uapi {
    uint32_t encoder_id;
    uint32_t encoder_type;
    uint32_t crtc_id;
    uint32_t possible_crtcs;
    uint32_t possible_clones;
};

struct drm_mode_get_connector_uapi {
    uint64_t encoders_ptr;
    uint64_t modes_ptr;
    uint64_t props_ptr;
    uint64_t prop_values_ptr;
    uint32_t count_modes;
    uint32_t count_props;
    uint32_t count_encoders;
    uint32_t encoder_id;
    uint32_t connector_id;
    uint32_t connector_type;
    uint32_t connector_type_id;
    uint32_t connection;
    uint32_t mm_width, mm_height;
    uint32_t subpixel;
    uint32_t pad;
};

struct drm_mode_fb_cmd_uapi {
    uint32_t fb_id;
    uint32_t width, height;
    uint32_t pitch;
    uint32_t bpp;
    uint32_t depth;
    uint32_t handle;
};

struct drm_mode_crtc_page_flip_uapi {
    uint32_t crtc_id;
    uint32_t fb_id;
    uint32_t flags;
    uint32_t reserved;
    uint64_t user_data;
};

struct drm_mode_create_dumb_uapi {
    uint32_t height;
    uint32_t width;
    uint32_t bpp;
    uint32_t flags;
    uint32_t handle;
    uint32_t pitch;
    uint64_t size;
};

struct drm_mode_map_dumb_uapi {
    uint32_t handle;
    uint32_t pad;
    uint64_t offset;
};

struct drm_mode_destroy_dumb_uapi {
    uint32_t handle;
};

struct shm;

struct monis_drm_driver {
    const char *name;
    const char *date;
    const char *desc;
    uint32_t features;
    uint16_t pci_vendor;
    uint16_t pci_device;
    uint8_t  pci_bus;
    uint8_t  pci_slot;
    uint8_t  pci_func;
    uint32_t width;
    uint32_t height;
    uint32_t refresh_hz;
    int (*flush_fb)(uint32_t width, uint32_t height, uint32_t pitch, struct shm *shm);
    int (*virgl_submit)(uint32_t ctx_id, const void *cmdbuf, uint32_t len);
    int64_t (*drv_ioctl)(uint32_t nr, uint64_t arg);
};

void drm_register_driver(const struct monis_drm_driver *drv);
int  drm_alloc_gem(uint64_t size, uint32_t *out_handle);
int  drm_gem_copy_out(uint32_t handle, void *dst, size_t max_len);
int  drm_gem_copy_in(uint32_t handle, const void *src, size_t max_len);
int  drm_gem_copy_out_off(uint32_t handle, uint64_t off, void *dst, size_t len);
int  drm_gem_copy_in_off(uint32_t handle, uint64_t off, const void *src, size_t len);
int  drm_gem_write32(uint32_t handle, uint64_t off, uint32_t val);
uint64_t drm_gem_page_pa(uint32_t handle, uint64_t page_idx);
void drm_init(void);
int  virtio_gpu_init(void);
int  nvidia_turing_init(void);
int  intel_i915_init(void);

struct file;
struct file *monis_drm_open(const char *path, int flags, int *err);
bool         monis_drm_is(const struct file *f);
uint64_t     monis_drm_rdev(const struct file *f);
int64_t      monis_drm_ioctl(struct file *f, uint64_t req, uint64_t arg);
struct shm  *monis_drm_get_shm(struct file *f);
struct shm  *monis_drm_get_shm_for_offset(struct file *f, uint64_t off);

#endif
