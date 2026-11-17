#include <errno.h>
#include <fcntl.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/ioctl.h>
#include <sys/mman.h>
#include <unistd.h>

struct drm_version {
    int version_major;
    int version_minor;
    int version_patchlevel;
    size_t name_len;
    char *name;
    size_t date_len;
    char *date;
    size_t desc_len;
    char *desc;
};

struct drm_get_cap {
    uint64_t capability;
    uint64_t value;
};

struct drm_mode_card_res {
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

struct drm_mode_create_dumb {
    uint32_t height;
    uint32_t width;
    uint32_t bpp;
    uint32_t flags;
    uint32_t handle;
    uint32_t pitch;
    uint64_t size;
};

struct drm_mode_map_dumb {
    uint32_t handle;
    uint32_t pad;
    uint64_t offset;
};

struct drm_mode_destroy_dumb {
    uint32_t handle;
};

struct drm_mode_fb_cmd {
    uint32_t fb_id;
    uint32_t width, height;
    uint32_t pitch;
    uint32_t bpp;
    uint32_t depth;
    uint32_t handle;
};

struct drm_mode_crtc_page_flip {
    uint32_t crtc_id;
    uint32_t fb_id;
    uint32_t flags;
    uint32_t reserved;
    uint64_t user_data;
};

struct drm_nouveau_getparam {
    uint64_t param;
    uint64_t value;
};

struct drm_virtgpu_getparam {
    uint64_t param;
    uint64_t value;
};

#define DRM_IOCTL_VERSION          _IOWR('d', 0x00, struct drm_version)
#define DRM_IOCTL_GET_CAP          _IOWR('d', 0x0C, struct drm_get_cap)
#define DRM_IOCTL_MODE_GETRESOURCES _IOWR('d', 0xA0, struct drm_mode_card_res)
#define DRM_IOCTL_MODE_ADDFB       _IOWR('d', 0xAE, struct drm_mode_fb_cmd)
#define DRM_IOCTL_MODE_RMFB        _IOWR('d', 0xAF, unsigned int)
#define DRM_IOCTL_MODE_PAGE_FLIP   _IOWR('d', 0xB0, struct drm_mode_crtc_page_flip)
#define DRM_IOCTL_MODE_CREATE_DUMB _IOWR('d', 0xB2, struct drm_mode_create_dumb)
#define DRM_IOCTL_MODE_MAP_DUMB    _IOWR('d', 0xB3, struct drm_mode_map_dumb)
#define DRM_IOCTL_MODE_DESTROY_DUMB _IOWR('d', 0xB4, struct drm_mode_destroy_dumb)
#define DRM_IOCTL_MODE_GETPLANERESOURCES _IOWR('d', 0xB5, struct drm_mode_get_plane_res)
#define DRM_IOCTL_MODE_GETPLANE    _IOWR('d', 0xB6, struct drm_mode_get_plane)
#define DRM_IOCTL_MODE_ADDFB2      _IOWR('d', 0xB8, struct drm_mode_fb_cmd2)
#define DRM_IOCTL_PRIME_HANDLE_TO_FD _IOWR('d', 0x2D, struct drm_prime_handle)
#define DRM_IOCTL_PRIME_FD_TO_HANDLE _IOWR('d', 0x2E, struct drm_prime_handle)
#define DRM_IOCTL_NOUVEAU_GETPARAM _IOWR('d', 0x40, struct drm_nouveau_getparam)
#define DRM_IOCTL_VIRTGPU_GETPARAM _IOWR('d', 0x49, struct drm_virtgpu_getparam)

struct drm_mode_get_plane_res {
    uint64_t plane_id_ptr;
    uint32_t count_planes;
    uint32_t pad;
};

struct drm_mode_get_plane {
    uint32_t plane_id, crtc_id, fb_id, possible_crtcs, gamma_size, count_format_types;
    uint64_t format_type_ptr;
};

struct drm_mode_fb_cmd2 {
    uint32_t fb_id, width, height, pixel_format, flags;
    uint32_t handles[4], pitches[4], offsets[4];
    uint64_t modifier[4];
};

struct drm_prime_handle {
    uint32_t handle;
    uint32_t flags;
    int32_t  fd;
};

int main(void)
{
    int fd = open("/dev/dri/card0", O_RDWR);
    if (fd < 0) {
        fprintf(stderr, "drmtest: open /dev/dri/card0 failed: %s\n", strerror(errno));
        return 1;
    }

    char name[64] = {0}, date[32] = {0}, desc[128] = {0};
    struct drm_version ver = {
        .name_len = sizeof(name) - 1, .name = name,
        .date_len = sizeof(date) - 1, .date = date,
        .desc_len = sizeof(desc) - 1, .desc = desc,
    };
    if (ioctl(fd, DRM_IOCTL_VERSION, &ver) != 0) {
        fprintf(stderr, "drmtest: DRM_IOCTL_VERSION failed: %s\n", strerror(errno));
        return 2;
    }
    printf("drmtest: driver=%s (%s) v%d.%d.%d\n", name, desc,
           ver.version_major, ver.version_minor, ver.version_patchlevel);

    struct drm_get_cap cap = { .capability = 1, .value = 0 }; /* DUMB_BUFFER */
    if (ioctl(fd, DRM_IOCTL_GET_CAP, &cap) != 0 || cap.value != 1) {
        fprintf(stderr, "drmtest: DUMB_BUFFER cap failed (rc=%d val=%llu)\n",
                errno, (unsigned long long)cap.value);
        return 3;
    }

    uint32_t crtcs[4] = {0}, conns[4] = {0}, encs[4] = {0};
    struct drm_mode_card_res res = {
        .crtc_id_ptr = (uint64_t)(uintptr_t)crtcs,
        .connector_id_ptr = (uint64_t)(uintptr_t)conns,
        .encoder_id_ptr = (uint64_t)(uintptr_t)encs,
        .count_crtcs = 4,
        .count_connectors = 4,
        .count_encoders = 4,
    };
    if (ioctl(fd, DRM_IOCTL_MODE_GETRESOURCES, &res) != 0 || res.count_crtcs < 1) {
        fprintf(stderr, "drmtest: GETRESOURCES failed\n");
        return 4;
    }

    uint32_t planes[4] = {0};
    struct drm_mode_get_plane_res pres = { .plane_id_ptr = (uint64_t)(uintptr_t)planes, .count_planes = 4 };
    if (ioctl(fd, DRM_IOCTL_MODE_GETPLANERESOURCES, &pres) != 0 || pres.count_planes < 1) {
        fprintf(stderr, "drmtest: GETPLANERESOURCES failed\n");
        return 16;
    }
    uint32_t fmts[4] = {0};
    struct drm_mode_get_plane pl = { .plane_id = planes[0], .count_format_types = 4, .format_type_ptr = (uint64_t)(uintptr_t)fmts };
    if (ioctl(fd, DRM_IOCTL_MODE_GETPLANE, &pl) != 0 || pl.count_format_types < 1) {
        fprintf(stderr, "drmtest: GETPLANE failed\n");
        return 17;
    }

    struct drm_mode_create_dumb cd = { .width = 128, .height = 128, .bpp = 32 };
    if (ioctl(fd, DRM_IOCTL_MODE_CREATE_DUMB, &cd) != 0 || !cd.handle || !cd.size) {
        fprintf(stderr, "drmtest: CREATE_DUMB failed\n");
        return 5;
    }

    struct drm_mode_map_dumb md = { .handle = cd.handle };
    if (ioctl(fd, DRM_IOCTL_MODE_MAP_DUMB, &md) != 0) {
        fprintf(stderr, "drmtest: MAP_DUMB failed\n");
        return 6;
    }

    uint32_t *pix = mmap(NULL, cd.size, PROT_READ | PROT_WRITE, MAP_SHARED, fd, (off_t)md.offset);
    if (pix == MAP_FAILED) {
        fprintf(stderr, "drmtest: mmap failed: %s\n", strerror(errno));
        return 7;
    }
    pix[0] = 0x11223344U;
    pix[128 * 64 + 64] = 0x55667788U;
    if (pix[0] != 0x11223344U || pix[128 * 64 + 64] != 0x55667788U) {
        fprintf(stderr, "drmtest: mmap readback mismatch\n");
        return 8;
    }

    struct drm_mode_fb_cmd fb = {
        .width = cd.width, .height = cd.height,
        .pitch = cd.pitch, .bpp = cd.bpp, .depth = 24,
        .handle = cd.handle,
    };
    if (ioctl(fd, DRM_IOCTL_MODE_ADDFB, &fb) != 0 || !fb.fb_id) {
        fprintf(stderr, "drmtest: ADDFB failed\n");
        return 9;
    }

    struct drm_mode_fb_cmd2 fb2 = {
        .width = cd.width, .height = cd.height,
        .pixel_format = 0x34325258U, /* XRGB8888 */
        .handles = { cd.handle, 0, 0, 0 },
        .pitches = { cd.pitch, 0, 0, 0 },
    };
    if (ioctl(fd, DRM_IOCTL_MODE_ADDFB2, &fb2) != 0 || !fb2.fb_id) {
        fprintf(stderr, "drmtest: ADDFB2 failed\n");
        return 18;
    }
    unsigned int rmf2 = fb2.fb_id;
    ioctl(fd, DRM_IOCTL_MODE_RMFB, &rmf2);

    struct drm_mode_crtc_page_flip pf = {
        .crtc_id = crtcs[0],
        .fb_id = fb.fb_id,
    };
    if (ioctl(fd, DRM_IOCTL_MODE_PAGE_FLIP, &pf) != 0) {
        fprintf(stderr, "drmtest: PAGE_FLIP failed\n");
        return 10;
    }

    struct drm_prime_handle ph = { .handle = cd.handle, .flags = 0, .fd = -1 };
    if (ioctl(fd, DRM_IOCTL_PRIME_HANDLE_TO_FD, &ph) != 0 || ph.fd < 0) {
        fprintf(stderr, "drmtest: PRIME_HANDLE_TO_FD failed\n");
        return 13;
    }
    uint32_t *dmabuf = mmap(NULL, cd.size, PROT_READ | PROT_WRITE, MAP_SHARED, ph.fd, 0);
    if (dmabuf == MAP_FAILED || dmabuf[0] != 0x11223344U) {
        fprintf(stderr, "drmtest: PRIME dmabuf mmap mismatch\n");
        return 14;
    }
    munmap(dmabuf, cd.size);
    struct drm_prime_handle ph_in = { .handle = 0, .flags = 0, .fd = ph.fd };
    if (ioctl(fd, DRM_IOCTL_PRIME_FD_TO_HANDLE, &ph_in) != 0 || !ph_in.handle) {
        fprintf(stderr, "drmtest: PRIME_FD_TO_HANDLE failed\n");
        return 15;
    }
    struct drm_mode_destroy_dumb dd_in = { .handle = ph_in.handle };
    ioctl(fd, DRM_IOCTL_MODE_DESTROY_DUMB, &dd_in);
    close(ph.fd);

    if (strcmp(name, "nouveau") == 0) {
        struct drm_nouveau_getparam np = { .param = 11, .value = 0 };
        if (ioctl(fd, DRM_IOCTL_NOUVEAU_GETPARAM, &np) != 0 || np.value != 0x166ULL) {
            fprintf(stderr, "drmtest: NOUVEAU_GETPARAM failed\n");
            return 11;
        }
        printf("drmtest: nouveau chipset=0x%llx OK\n", (unsigned long long)np.value);
    } else if (strcmp(name, "virtio_gpu") == 0) {
        struct drm_virtgpu_getparam vp = { .param = 1, .value = 0 };
        if (ioctl(fd, DRM_IOCTL_VIRTGPU_GETPARAM, &vp) != 0) {
            fprintf(stderr, "drmtest: VIRTGPU_GETPARAM failed\n");
            return 12;
        }
        printf("drmtest: virtio_gpu 3D=%llu OK\n", (unsigned long long)vp.value);
    }

    unsigned int rmf = fb.fb_id;
    ioctl(fd, DRM_IOCTL_MODE_RMFB, &rmf);
    munmap(pix, cd.size);
    struct drm_mode_destroy_dumb dd = { .handle = cd.handle };
    ioctl(fd, DRM_IOCTL_MODE_DESTROY_DUMB, &dd);
    close(fd);
    printf("drmtest: ALL PASSED\n");
    return 0;
}
