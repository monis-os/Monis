/* user/bin/nvinfo.c - Monis NVIDIA GPU & DRM Diagnostic + Self-Test Utility (/bin/nvinfo)
 * Usage:
 *   nvinfo          Print /proc/nv, /proc/nvlog, /proc/dri, and /proc/gpu
 *   nvinfo --test   Run live DRM/Nouveau/Syncobj ioctl self-test on /dev/dri/renderD128
 *   nvinfo --save   Save full GPU diagnostic report to /home/nvdiag.txt
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdint.h>
#include <fcntl.h>
#include <unistd.h>
#include <monis.h>

#define DRM_IOWR(nr, sz) ((3UL << 30) | ((unsigned long)(sz) << 16) | ('d' << 8) | (nr))
#define NV_IOCTL(fd, req, ptr) ioctl((fd), (req), (unsigned long)(uintptr_t)(ptr))

static void dump_file(const char *path, FILE *out)
{
    FILE *f = fopen(path, "r");
    if (!f) {
        fprintf(out, "%s: (not present)\n", path);
        return;
    }
    char buf[512];
    size_t n;
    while ((n = fread(buf, 1, sizeof buf, f)) > 0)
        fwrite(buf, 1, n, out);
    fclose(f);
}

static int run_drm_selftest(FILE *out)
{
    int fd = open("/dev/dri/renderD128", O_RDWR);
    if (fd < 0) fd = open("/dev/dri/card0", O_RDWR);
    if (fd < 0) {
        fprintf(out, "[FAIL] cannot open /dev/dri/renderD128 or card0\n");
        return 1;
    }
    int fails = 0;

    /* 1. DRM_IOCTL_GET_CAP (SYNCOBJ = 0x13, PRIME = 0x05) */
    struct { uint64_t cap, val; } cap = { 0x13, 0 };
    if (NV_IOCTL(fd, DRM_IOWR(0x0C, sizeof cap), &cap) == 0 && cap.val == 1)
        fprintf(out, "[PASS] DRM_CAP_SYNCOBJ = %llu\n", (unsigned long long)cap.val);
    else { fprintf(out, "[FAIL] DRM_CAP_SYNCOBJ\n"); fails++; }

    /* 2. NOUVEAU_GETPARAM (CHIPSET_ID = 11) */
    struct { uint64_t param, val; } gp = { 11, 0 };
    if (NV_IOCTL(fd, DRM_IOWR(0x40 + 0x00, sizeof gp), &gp) == 0 && gp.val > 0)
        fprintf(out, "[PASS] NOUVEAU_GETPARAM(CHIPSET_ID) = 0x%llx\n", (unsigned long long)gp.val);
    else { fprintf(out, "[FAIL] NOUVEAU_GETPARAM\n"); fails++; }

    /* 3. DRM_NOUVEAU_VM_INIT (0x10) */
    if (NV_IOCTL(fd, DRM_IOWR(0x40 + 0x10, 8), &gp) == 0)
        fprintf(out, "[PASS] DRM_NOUVEAU_VM_INIT\n");
    else { fprintf(out, "[FAIL] DRM_NOUVEAU_VM_INIT\n"); fails++; }

    /* 4. NOUVEAU_CHANNEL_ALLOC (0x02) */
    struct { uint32_t fb, tt, channel, domains; } ch = { 0, 0, 0, 0 };
    if (NV_IOCTL(fd, DRM_IOWR(0x40 + 0x02, sizeof ch), &ch) == 0 && ch.channel > 0)
        fprintf(out, "[PASS] NOUVEAU_CHANNEL_ALLOC id=%u\n", ch.channel);
    else { fprintf(out, "[FAIL] NOUVEAU_CHANNEL_ALLOC\n"); fails++; }

    /* 5. NOUVEAU_GEM_NEW (0x40) + NOUVEAU_GEM_INFO (0x44) + PRIME_HANDLE_TO_FD (0x2D) + DRM_GEM_CLOSE (0x09) */
    struct {
        uint32_t handle, domain;
        uint64_t size, offset, map_handle;
        uint32_t tile_mode, tile_flags;
        uint32_t hint, align;
    } bo = { 0, 2, 65536, 0, 0, 0, 0, ch.channel, 4096 };
    if (NV_IOCTL(fd, DRM_IOWR(0x40 + 0x40, sizeof bo), &bo) == 0 && bo.handle > 0) {
        struct { uint32_t handle, domain; uint64_t size, offset, map_handle; uint32_t tm, tf; } gi = { bo.handle, 0, 0, 0, 0, 0, 0 };
        int rc_info = NV_IOCTL(fd, DRM_IOWR(0x40 + 0x44, sizeof gi), &gi);
        struct { uint32_t handle, flags; int32_t prime_fd; } pf = { bo.handle, 0, -1 };
        int rc_prime = NV_IOCTL(fd, DRM_IOWR(0x2D, sizeof pf), &pf);
        if (rc_prime == 0 && pf.prime_fd >= 0) {
            fprintf(out, "[PASS] DRM_PRIME_HANDLE_TO_FD dmabuf_fd=%d\n", pf.prime_fd);
            struct { uint32_t handle, flags; int32_t prime_fd; } imp = { 0, 0, pf.prime_fd };
            int rc_imp = NV_IOCTL(fd, DRM_IOWR(0x2E, sizeof imp), &imp);
            if (rc_imp == 0 && imp.handle > 0) {
                struct { uint32_t handle, domain; uint64_t size, offset, map_handle; uint32_t tm, tf; } igi = { imp.handle, 0, 0, 0, 0, 0, 0 };
                int rc_igi = NV_IOCTL(fd, DRM_IOWR(0x40 + 0x44, sizeof igi), &igi);
                struct { uint32_t handle, pad; } igc = { imp.handle, 0 };
                NV_IOCTL(fd, DRM_IOWR(0x09, sizeof igc), &igc);
                if (rc_igi == 0 && igi.size >= 65536)
                    fprintf(out, "[PASS] DRM_PRIME_FD_TO_HANDLE + GEM_INFO imp_handle=%u gpu_va=0x%llx\n", imp.handle, (unsigned long long)igi.offset);
                else { fprintf(out, "[FAIL] PRIME_FD_TO_HANDLE GEM_INFO rc=%d\n", rc_igi); fails++; }
            } else { fprintf(out, "[FAIL] DRM_PRIME_FD_TO_HANDLE rc=%d\n", rc_imp); fails++; }
            close(pf.prime_fd);
        } else { fprintf(out, "[FAIL] DRM_PRIME_HANDLE_TO_FD rc=%d\n", rc_prime); fails++; }
        struct { uint32_t handle, pad; } gc = { bo.handle, 0 };
        int rc_close = NV_IOCTL(fd, DRM_IOWR(0x09, sizeof gc), &gc);
        if (rc_info == 0 && gi.map_handle == bo.map_handle && rc_close == 0)
            fprintf(out, "[PASS] NOUVEAU_GEM_NEW + INFO + CLOSE handle=%u gpu_va=0x%llx\n", bo.handle, (unsigned long long)bo.offset);
        else { fprintf(out, "[FAIL] GEM_INFO=%d GEM_CLOSE=%d\n", rc_info, rc_close); fails++; }
    } else { fprintf(out, "[FAIL] NOUVEAU_GEM_NEW\n"); fails++; }

    /* 7. DRM_NOUVEAU_NVIF (0x07) NV_DEVICE_V0_INFO */
    struct {
        uint8_t ver, type, pad[4], owner, route;
        uint64_t token, object;
        uint8_t mver, mthd, mpad[6];
        uint8_t iver, plat;
        uint16_t chipset;
        uint8_t rev, family, ipad[2];
        uint64_t ram_sz, ram_user;
        char chip[16], name[64];
    } nvif;
    memset(&nvif, 0, sizeof nvif);
    nvif.type = 0x04; nvif.owner = 0xff; nvif.mthd = 0x00;
    if (NV_IOCTL(fd, DRM_IOWR(0x40 + 0x07, sizeof nvif), &nvif) == 0 && nvif.chipset > 0)
        fprintf(out, "[PASS] NOUVEAU_NVIF(DEVICE_INFO) chip=0x%x family=0x%x %s\n", nvif.chipset, nvif.family, nvif.name);
    else { fprintf(out, "[FAIL] NOUVEAU_NVIF(DEVICE_INFO)\n"); fails++; }

    /* 8. DRM_IOCTL_SYNCOBJ_CREATE (0xBF) + DESTROY (0xC0) */
    struct { uint32_t handle, flags; } sc = { 0, 1 };
    if (NV_IOCTL(fd, DRM_IOWR(0xBF, sizeof sc), &sc) == 0 && sc.handle > 0) {
        struct { uint32_t handle, pad; } sd = { sc.handle, 0 };
        NV_IOCTL(fd, DRM_IOWR(0xC0, sizeof sd), &sd);
        fprintf(out, "[PASS] DRM_SYNCOBJ_CREATE/DESTROY handle=%u\n", sc.handle);
    } else { fprintf(out, "[FAIL] DRM_SYNCOBJ_CREATE\n"); fails++; }

    /* 9. NOUVEAU_CHANNEL_FREE (0x03) */
    if (ch.channel > 0) {
        uint32_t cid = ch.channel;
        if (NV_IOCTL(fd, DRM_IOWR(0x40 + 0x03, sizeof cid), &cid) == 0)
            fprintf(out, "[PASS] NOUVEAU_CHANNEL_FREE id=%u\n", cid);
        else { fprintf(out, "[FAIL] NOUVEAU_CHANNEL_FREE\n"); fails++; }
    }

    close(fd);
    fprintf(out, "NVINFO_SELFTEST fails=%d\n", fails);
    return fails ? 1 : 0;
}

int main(int argc, char **argv)
{
    if (argc > 1 && strcmp(argv[1], "--test") == 0)
        return run_drm_selftest(stdout);

    int save = (argc > 1 && strcmp(argv[1], "--save") == 0);
    FILE *out = stdout;
    if (save) {
        out = fopen("/home/nvdiag.txt", "w");
        if (!out) {
            printf("nvinfo: cannot open /home/nvdiag.txt\n");
            return 1;
        }
    }

    fprintf(out, "=== Monis NVIDIA GPU Telemetry (/proc/nv) ===\n");
    dump_file("/proc/nv", out);
    fprintf(out, "\n=== Monis DRM/KMS Subsystem (/proc/dri) ===\n");
    dump_file("/proc/dri", out);
    fprintf(out, "\n=== GSP Firmware Logs (/proc/nvlog) ===\n");
    dump_file("/proc/nvlog", out);
    fprintf(out, "\n=== PCI GPU Devices (/proc/gpu) ===\n");
    dump_file("/proc/gpu", out);
    fprintf(out, "\n=== Intel iGPU (/proc/i915) ===\n");
    dump_file("/proc/i915", out);

    if (save) {
        fprintf(out, "\n=== Live DRM/Nouveau Self-Test ===\n");
        run_drm_selftest(out);
        fclose(out);
        printf("Saved full NVIDIA diagnostic + self-test report to /home/nvdiag.txt\n");
    }
    return 0;
}
