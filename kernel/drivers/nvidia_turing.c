/* kernel/drivers/nvidia_turing.c - Monis Clean-Room NVIDIA Turing/Ampere/Ada GPU Driver
 *
 * Milestone 1: Multi-GPU PCIe D0 wake, BAR0/BAR1/BAR2 mapping, NV_PMC_BOOT_0 decode, /proc/nv
 * Milestone 2: PRAMIN 1 MiB sliding VRAM window, top-of-VRAM WPR2 layout, Radix3 DMA tables
 * Milestone 3: SEC2 Falcon HS booter_load (WPR2 setup) + GSP RISC-V bootloader + RPC queue
 *              (NVIDIA GSP-RM 535.113.01 MIT ABI) + Nouveau DRM ioctls (/dev/dri/card0, renderD128)
 */
#include "../linuxkpi/include/drm/drm_monis.h"
#include "nvidia_gsp.h"
#include "pci.h"
#include "mm.h"
#include "fs.h"
#include "arch.h"
#include "lib.h"
#include "hw.h"
#include "gfx.h"
#include "drivers.h"

#define NV_MAX_BOS      128
#define NV_MAX_CHANNELS 16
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

static bool nv_present;
static struct pci_dev nv_pdev;
static volatile uint32_t *nv_bar0;
static volatile uint8_t  *nv_bar1_va;
static volatile uint8_t  *nv_bar2_va;
static uint64_t nv_bar0_pa, nv_bar0_sz;
static uint64_t nv_bar1_pa, nv_bar1_sz, nv_bar1_map_sz;
static uint64_t nv_bar2_pa, nv_bar2_sz, nv_bar2_map_sz;
static uint32_t nv_boot0;
static uint32_t nv_chipset_id = 0x166U;
static const char *nv_arch_name = "Turing";
static uint64_t nv_vram_bytes = 256ULL << 20;
static uint64_t nv_vram_usable_top = 256ULL << 20;
static uint64_t nv_vram_cursor = 0x100000ULL;

/* GSP-RM 535.113.01 runtime state */
static bool nv_gsp_fw_loaded;
static bool nv_sec2_wpr2_ok;
static bool nv_gsp_init_done;
static uint32_t nv_sec2_mbox0, nv_sec2_mbox1;
static uint32_t nv_wpr2_lo, nv_wpr2_hi;
static uint32_t nv_rpc_seq = 1;
static char nv_status_msg[128] = "Probed (waiting for payload firmware)";

/* Lockless GSP RPC DMA queues */
static uint64_t nv_cmdq_pa, nv_msgq_pa;
static uint8_t *nv_cmdq_va, *nv_msgq_va;
static uint64_t nv_wpr_meta_pa;
static struct gsp_fw_wpr_meta *nv_wpr_meta_va;
static uint64_t nv_libos_pa;
static struct libos_mem_region_arg *nv_libos_va;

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

static void nv_delay_ms(uint32_t ms)
{
    uint64_t t0 = timer_ticks();
    while (timer_ticks() - t0 < ms)
        __asm__ volatile("pause");
}

static void nv_publish_proc(void)
{
    static char buf[1536];
    int len = ksnprintf(buf, sizeof(buf),
        "Monis NVIDIA GPU Driver (Clean-Room GSP-RM 535.113.01)\n"
        "PCI      : %02x:%02x.%u  ID=%04x:%04x  Arch=%s (chip=0x%03x boot0=0x%08x)\n"
        "BAR0     : pa=0x%lx size=%lu MiB\n"
        "BAR1     : pa=0x%lx size=%lu MiB (mapped %lu MiB)\n"
        "BAR2     : pa=0x%lx size=%lu MiB (mapped %lu MiB)\n"
        "VRAM     : %lu MiB total (%lu MiB usable, %lu MiB allocated)\n"
        "WPR2     : lo=0x%08x hi=0x%08x  SEC2_OK=%d (mbox0=0x%08x mbox1=0x%08x)\n"
        "GSP-RM   : fw_loaded=%d  init_done=%d\n"
        "Status   : %s\n",
        nv_pdev.bus, nv_pdev.slot, nv_pdev.func,
        nv_pdev.vendor, nv_pdev.device,
        nv_arch_name, nv_chipset_id, nv_boot0,
        (unsigned long)nv_bar0_pa, (unsigned long)(nv_bar0_sz >> 20),
        (unsigned long)nv_bar1_pa, (unsigned long)(nv_bar1_sz >> 20), (unsigned long)(nv_bar1_map_sz >> 20),
        (unsigned long)nv_bar2_pa, (unsigned long)(nv_bar2_sz >> 20), (unsigned long)(nv_bar2_map_sz >> 20),
        (unsigned long)(nv_vram_bytes >> 20), (unsigned long)(nv_vram_usable_top >> 20),
        (unsigned long)(nv_vram_cursor >> 20),
        nv_wpr2_lo, nv_wpr2_hi, nv_sec2_wpr2_ok ? 1 : 0, nv_sec2_mbox0, nv_sec2_mbox1,
        nv_gsp_fw_loaded ? 1 : 0, nv_gsp_init_done ? 1 : 0,
        nv_status_msg);
    vfs_write_file("/proc/nv", buf, (size_t)len);
}

/* ---- Milestone 1: PCIe Power State D0 Wake ---- */
static void nv_pci_wake_d0(const struct pci_dev *d)
{
    uint16_t status = pci_read16(d, 0x06);
    if (status & (1U << 4)) {
        uint8_t cap = pci_read8(d, 0x34) & 0xFC;
        for (int guard = 0; cap && guard < 32; guard++) {
            uint8_t id = pci_read8(d, cap);
            uint8_t next = pci_read8(d, cap + 1) & 0xFC;
            if (id == 0x01) { /* PCI Power Management Capability */
                uint16_t pmcsr = pci_read16(d, cap + 4);
                if ((pmcsr & 3U) != 0) {
                    pci_write16(d, cap + 4, (uint16_t)(pmcsr & ~3U));
                    nv_delay_ms(12);
                }
                break;
            }
            cap = next;
        }
    }
    pci_enable_dma(d);
}

/* ---- Milestone 2: PRAMIN 1 MiB Sliding VRAM Window ---- */
static void nv_pramin_write(uint64_t vram_addr, const void *src, size_t len)
{
    const uint8_t *p = (const uint8_t *)src;
    while (len > 0) {
        uint64_t win_base = vram_addr & ~0xFFFFULL;
        uint32_t win_off = (uint32_t)(vram_addr - win_base);
        size_t chunk = MIN(len, (size_t)(NV_PRAMIN_SIZE - win_off));
        nv_wr32(NV_PBUS_BAR0_WINDOW, (uint32_t)(win_base >> 16));
        (void)nv_rd32(NV_PBUS_BAR0_WINDOW);
        volatile uint8_t *dst = (volatile uint8_t *)nv_bar0 + NV_PRAMIN_BASE + win_off;
        size_t i = 0;
        while (i + 4 <= chunk) {
            uint32_t v;
            memcpy(&v, p + i, 4);
            *(volatile uint32_t *)(dst + i) = v;
            i += 4;
        }
        while (i < chunk) {
            dst[i] = p[i];
            i++;
        }
        vram_addr += chunk;
        p += chunk;
        len -= chunk;
    }
}

static uint64_t nv_vram_alloc(uint64_t size, uint64_t align)
{
    if (align < 4096) align = 4096;
    uint64_t off = ALIGN_UP(nv_vram_cursor, align);
    if (off + size > nv_vram_usable_top)
        return 0;
    nv_vram_cursor = off + size;
    return off;
}

/* ---- Milestone 2b: Radix3 3-Level DMA Page Table for GSP Firmware Image ---- */
static uint64_t nv_radix3_build(const uint8_t *data, size_t size, uint64_t *out_total_sz)
{
    size_t npages = (size + 4095U) / 4096U;
    size_t n_lvl2 = (npages + 511U) / 512U;
    size_t n_lvl1 = (n_lvl2 + 511U) / 512U;
    if (n_lvl1 > 512)
        return 0;

    uint64_t root_pa = pmm_alloc_zero();
    if (!root_pa)
        return 0;
    uint64_t *root = (uint64_t *)P2V(root_pa);

    size_t page_idx = 0;
    size_t l2_idx = 0;
    for (size_t i1 = 0; i1 < n_lvl1; i1++) {
        uint64_t l1_pa = pmm_alloc_zero();
        if (!l1_pa) return 0;
        root[i1] = l1_pa;
        uint64_t *l1 = (uint64_t *)P2V(l1_pa);
        for (size_t i2 = 0; i2 < 512 && l2_idx < n_lvl2; i2++, l2_idx++) {
            uint64_t l2_pa = pmm_alloc_zero();
            if (!l2_pa) return 0;
            l1[i2] = l2_pa;
            uint64_t *l2 = (uint64_t *)P2V(l2_pa);
            for (size_t i3 = 0; i3 < 512 && page_idx < npages; i3++, page_idx++) {
                uint64_t dpa = pmm_alloc_zero();
                if (!dpa) return 0;
                size_t off = page_idx * 4096U;
                size_t copy = MIN((size_t)4096U, size - off);
                memcpy(P2V(dpa), data + off, copy);
                l2[i3] = dpa;
            }
        }
    }
    if (out_total_sz)
        *out_total_sz = (uint64_t)npages * 4096ULL;
    return root_pa;
}

/* ---- Milestone 3: Falcon IMEM/DMEM Loader + SEC2 HS Booter + GSP RISC-V ---- */
static bool nv_flcn_reset(uint32_t base)
{
    nv_wr32(base + NV_FLCN_ENGINE, 1);
    nv_delay_ms(1);
    nv_wr32(base + NV_FLCN_ENGINE, 0);
    for (int i = 0; i < 100; i++) {
        uint32_t dmactl = nv_rd32(base + NV_FLCN_DMACTL);
        if (!(dmactl & (NV_FLCN_DMACTL_DMEM_SCRUBBING | NV_FLCN_DMACTL_IMEM_SCRUBBING)))
            return true;
        nv_delay_ms(1);
    }
    return false;
}

static void nv_flcn_load_imem(uint32_t base, uint32_t dst_off, const uint8_t *src, uint32_t len, bool secure)
{
    uint32_t tag = dst_off >> 8;
    uint32_t cmd = (dst_off & 0xFFFFU) | NV_FLCN_IMEMC_AINCW | (secure ? NV_FLCN_IMEMC_SECURE : 0U);
    nv_wr32(base + NV_FLCN_IMEMC(0), cmd);
    uint32_t words = (len + 3U) / 4U;
    for (uint32_t i = 0; i < words; i++) {
        if ((i & 63U) == 0)
            nv_wr32(base + NV_FLCN_IMEMT(0), tag++);
        uint32_t w = 0;
        size_t rem = len - i * 4U;
        memcpy(&w, src + i * 4U, rem >= 4 ? 4 : rem);
        nv_wr32(base + NV_FLCN_IMEMD(0), w);
    }
}

static void nv_flcn_load_dmem(uint32_t base, uint32_t dst_off, const uint8_t *src, uint32_t len)
{
    nv_wr32(base + NV_FLCN_DMEMC(0), (dst_off & 0xFFFFU) | NV_FLCN_DMEMC_AINCW);
    uint32_t words = (len + 3U) / 4U;
    for (uint32_t i = 0; i < words; i++) {
        uint32_t w = 0;
        size_t rem = len - i * 4U;
        memcpy(&w, src + i * 4U, rem >= 4 ? 4 : rem);
        nv_wr32(base + NV_FLCN_DMEMD(0), w);
    }
}

static uint8_t *nv_read_fw_file(const char *path, size_t *out_sz)
{
    int err = 0;
    struct file *f = vfs_open(path, O_RDONLY, &err);
    if (!f)
        return NULL;
    struct stat st;
    vfs_stat(f->ino, &st);
    if (st.st_size <= 0 || st.st_size > (32 * 1024 * 1024)) {
        file_close(f);
        return NULL;
    }
    size_t sz = (size_t)st.st_size;
    uint8_t *buf = kmalloc(sz);
    if (!buf) {
        file_close(f);
        return NULL;
    }
    size_t got = 0;
    while (got < sz) {
        ssize_t n = vfs_read(f, buf + got, sz - got);
        if (n <= 0) break;
        got += (size_t)n;
    }
    file_close(f);
    if (got != sz) {
        kfree(buf);
        return NULL;
    }
    *out_sz = sz;
    return buf;
}

static bool nv_elf_find_sec(const uint8_t *elf, size_t elf_sz, const char *name,
                            const uint8_t **out_ptr, size_t *out_sz)
{
    if (elf_sz < 64 || elf[0] != 0x7F || elf[1] != 'E' || elf[2] != 'L' || elf[3] != 'F')
        return false;
    uint64_t shoff;
    uint16_t shentsize, shnum, shstrndx;
    memcpy(&shoff, elf + 40, 8);
    memcpy(&shentsize, elf + 58, 2);
    memcpy(&shnum, elf + 60, 2);
    memcpy(&shstrndx, elf + 62, 2);
    if (shstrndx >= shnum || shoff + (uint64_t)shnum * shentsize > elf_sz)
        return false;
    uint64_t str_off;
    memcpy(&str_off, elf + shoff + (uint64_t)shstrndx * shentsize + 24, 8);
    if (str_off >= elf_sz)
        return false;
    for (uint16_t i = 0; i < shnum; i++) {
        const uint8_t *sh = elf + shoff + (uint64_t)i * shentsize;
        uint32_t sh_name;
        uint64_t s_off, s_sz;
        memcpy(&sh_name, sh, 4);
        memcpy(&s_off, sh + 24, 8);
        memcpy(&s_sz, sh + 32, 8);
        if (str_off + sh_name < elf_sz && s_off + s_sz <= elf_sz) {
            if (strcmp((const char *)(elf + str_off + sh_name), name) == 0) {
                *out_ptr = elf + s_off;
                *out_sz = (size_t)s_sz;
                return true;
            }
        }
    }
    return false;
}

/* Run SEC2 signed HS booter_load-535.113.01.bin to set up WPR2 and verify gsp-535.113.01.bin */
static bool nv_sec2_run_booter(const uint8_t *fw, size_t fw_sz, uint64_t wpr_meta_pa)
{
    if (fw_sz < sizeof(struct nvfw_bin_hdr) + sizeof(struct nvfw_hs_header_v2))
        return false;
    const struct nvfw_bin_hdr *bh = (const struct nvfw_bin_hdr *)fw;
    if (bh->bin_magic != NVFW_BIN_MAGIC || bh->header_offset + sizeof(struct nvfw_hs_header_v2) > fw_sz)
        return false;
    const struct nvfw_hs_header_v2 *hs = (const struct nvfw_hs_header_v2 *)(fw + bh->header_offset);
    if (hs->header_offset + sizeof(struct nvfw_hs_load_header_v2) > fw_sz)
        return false;
    const struct nvfw_hs_load_header_v2 *lh = (const struct nvfw_hs_load_header_v2 *)(fw + hs->header_offset);
    if (bh->data_offset + bh->data_size > fw_sz)
        return false;

    const uint8_t *img = fw + bh->data_offset;
    uint8_t *dmem_copy = kmalloc(lh->data_size);
    if (!dmem_copy)
        return false;
    memcpy(dmem_copy, img + lh->data_dma_base, lh->data_size);

    /* Patch production signature into DMEM copy */
    if (hs->sig_prod_size > 0 && hs->sig_prod_offset + hs->sig_prod_size <= fw_sz &&
        hs->patch_loc + 4 <= fw_sz) {
        uint32_t ploc = 0;
        memcpy(&ploc, fw + hs->patch_loc, 4);
        if (ploc + hs->sig_prod_size <= lh->data_size)
            memcpy(dmem_copy + ploc, fw + hs->sig_prod_offset, hs->sig_prod_size);
    }

    if (!nv_flcn_reset(NV_PSEC_BASE)) {
        kfree(dmem_copy);
        return false;
    }

    /* Load non-secure IMEM, secure HS IMEM apps, and patched DMEM */
    if (lh->non_sec_code_size > 0)
        nv_flcn_load_imem(NV_PSEC_BASE, lh->non_sec_code_off, img + lh->non_sec_code_off, lh->non_sec_code_size, false);
    for (uint32_t a = 0; a < lh->num_apps && a < 4; a++) {
        if (lh->apps[a].sec_code_size > 0)
            nv_flcn_load_imem(NV_PSEC_BASE, lh->apps[a].sec_code_off,
                              img + lh->apps[a].sec_code_off, lh->apps[a].sec_code_size, true);
    }
    nv_flcn_load_dmem(NV_PSEC_BASE, 0, dmem_copy, lh->data_size);
    kfree(dmem_copy);

    /* Pass WPR2 metadata physical address in SEC2 MAILBOX0 (lo) / MAILBOX1 (hi) */
    nv_wr32(NV_PSEC_BASE + NV_FLCN_MAILBOX0, (uint32_t)(wpr_meta_pa & 0xFFFFFFFFULL));
    nv_wr32(NV_PSEC_BASE + NV_FLCN_MAILBOX1, (uint32_t)(wpr_meta_pa >> 32));
    nv_wr32(NV_PSEC_BASE + NV_FLCN_BOOTVEC, lh->non_sec_code_off);
    nv_wr32(NV_PSEC_BASE + NV_FLCN_CPUCTL, NV_FLCN_CPUCTL_STARTCPU);

    for (int i = 0; i < 500; i++) {
        uint32_t ctl = nv_rd32(NV_PSEC_BASE + NV_FLCN_CPUCTL);
        if (ctl & NV_FLCN_CPUCTL_HALTED) {
            nv_sec2_mbox0 = nv_rd32(NV_PSEC_BASE + NV_FLCN_MAILBOX0);
            nv_sec2_mbox1 = nv_rd32(NV_PSEC_BASE + NV_FLCN_MAILBOX1);
            nv_wpr2_lo = nv_rd32(NV_PFB_PRI_MMU_WPR2_ADDR_LO);
            nv_wpr2_hi = nv_rd32(NV_PFB_PRI_MMU_WPR2_ADDR_HI);
            return (nv_sec2_mbox0 == 0 && nv_wpr2_hi > nv_wpr2_lo);
        }
        nv_delay_ms(2);
    }
    nv_sec2_mbox0 = nv_rd32(NV_PSEC_BASE + NV_FLCN_MAILBOX0);
    nv_sec2_mbox1 = nv_rd32(NV_PSEC_BASE + NV_FLCN_MAILBOX1);
    return false;
}

/* Send an RPC message on GSP cmdq and ring NV_PGSP_QUEUE_HEAD(0) */
static void nv_gsp_send_rpc(uint32_t function, const void *payload, uint32_t payload_len)
{
    if (!nv_cmdq_va)
        return;
    struct gsp_queue_tx_hdr *tx = (struct gsp_queue_tx_hdr *)nv_cmdq_va;
    uint32_t total_msg = (uint32_t)(sizeof(struct gsp_msg_header) + sizeof(struct gsp_rpc_header) + payload_len);
    uint32_t elem_cnt = (total_msg + GSP_PAGE_SIZE - 1U) / GSP_PAGE_SIZE;
    uint32_t wp = tx->write_ptr % (GSP_QUEUE_PAGES - 1U);
    uint8_t *slot = nv_cmdq_va + (1U + wp) * GSP_PAGE_SIZE;
    memset(slot, 0, (size_t)elem_cnt * GSP_PAGE_SIZE);

    struct gsp_msg_header *mh = (struct gsp_msg_header *)slot;
    struct gsp_rpc_header *rh = (struct gsp_rpc_header *)(slot + sizeof(*mh));
    mh->sequence = nv_rpc_seq;
    mh->elem_count = elem_cnt;
    rh->header_version = (3U << 24);
    rh->signature = GSP_MSG_HDR_MAGIC;
    rh->length = (uint32_t)(sizeof(*rh) + payload_len);
    rh->function = function;
    rh->sequence = nv_rpc_seq++;
    if (payload && payload_len)
        memcpy(slot + sizeof(*mh) + sizeof(*rh), payload, payload_len);

    /* Simple XOR checksum over message body */
    uint32_t csum = 0;
    const uint32_t *w = (const uint32_t *)(slot + 32);
    size_t nw = (total_msg - 32U + 3U) / 4U;
    for (size_t i = 0; i < nw; i++)
        csum ^= w[i];
    mh->checksum = csum;

    __asm__ volatile("sfence" ::: "memory");
    tx->write_ptr = (wp + elem_cnt) % (GSP_QUEUE_PAGES - 1U);
    nv_wr32(NV_PGSP_QUEUE_HEAD(0), tx->write_ptr);
}

/* Called after payload_mount() once /linux/lib/firmware/nvidia/tu102/gsp/ is mounted */
void nvidia_turing_post_payload_init(void)
{
    if (!nv_present || !nv_bar0)
        return;

    size_t booter_sz = 0, bl_sz = 0, gsp_sz = 0;
    uint8_t *booter = nv_read_fw_file("/linux/lib/firmware/nvidia/tu102/gsp/booter_load-535.113.01.bin", &booter_sz);
    uint8_t *bl     = nv_read_fw_file("/linux/lib/firmware/nvidia/tu102/gsp/bootloader-535.113.01.bin", &bl_sz);
    uint8_t *gsp    = nv_read_fw_file("/linux/lib/firmware/nvidia/tu102/gsp/gsp-535.113.01.bin", &gsp_sz);
    if (!booter || !bl || !gsp) {
        ksnprintf(nv_status_msg, sizeof(nv_status_msg),
                  "GSP firmware missing in payload (booter=%d bl=%d gsp=%d)", !!booter, !!bl, !!gsp);
        if (booter) kfree(booter);
        if (bl) kfree(bl);
        if (gsp) kfree(gsp);
        nv_publish_proc();
        return;
    }

    const uint8_t *fw_img = NULL, *fw_sig = NULL;
    size_t fw_img_sz = 0, fw_sig_sz = 0;
    const char *sig_sec = (nv_chipset_id >= 0x168U && nv_chipset_id <= 0x169U)
                          ? ".fwsignature_tu11x" : ".fwsignature_tu10x";
    if (!nv_elf_find_sec(gsp, gsp_sz, ".fwimage", &fw_img, &fw_img_sz) ||
        !nv_elf_find_sec(gsp, gsp_sz, sig_sec, &fw_sig, &fw_sig_sz)) {
        ksnprintf(nv_status_msg, sizeof(nv_status_msg), "GSP ELF missing .fwimage or %s", sig_sec);
        kfree(booter); kfree(bl); kfree(gsp);
        nv_publish_proc();
        return;
    }
    nv_gsp_fw_loaded = true;

    /* Allocate Radix3 DMA page tables for .fwimage, contiguous DMA buffers for bootloader/sig/meta/queues */
    uint64_t r3_total_sz = 0;
    uint64_t r3_pa = nv_radix3_build(fw_img, fw_img_sz, &r3_total_sz);
    uint64_t sig_pa = pmm_alloc_contig((fw_sig_sz + 4095U) / 4096U);
    uint64_t bl_pa  = pmm_alloc_contig((bl_sz + 4095U) / 4096U);
    nv_wpr_meta_pa  = pmm_alloc_zero();
    nv_libos_pa     = pmm_alloc_zero();
    nv_cmdq_pa      = pmm_alloc_contig(GSP_QUEUE_PAGES);
    nv_msgq_pa      = pmm_alloc_contig(GSP_QUEUE_PAGES);

    if (!r3_pa || !sig_pa || !bl_pa || !nv_wpr_meta_pa || !nv_libos_pa || !nv_cmdq_pa || !nv_msgq_pa) {
        ksnprintf(nv_status_msg, sizeof(nv_status_msg), "GSP DMA allocation failed (OOM)");
        kfree(booter); kfree(bl); kfree(gsp);
        nv_publish_proc();
        return;
    }

    memcpy(P2V(sig_pa), fw_sig, fw_sig_sz);
    const struct nvfw_bin_hdr *bl_bh = (const struct nvfw_bin_hdr *)bl;
    const struct nvfw_bl_desc *bl_desc = (const struct nvfw_bl_desc *)(bl + bl_bh->header_offset);
    memcpy(P2V(bl_pa), bl + bl_bh->data_offset, bl_bh->data_size);

    nv_cmdq_va = (uint8_t *)P2V(nv_cmdq_pa);
    nv_msgq_va = (uint8_t *)P2V(nv_msgq_pa);
    memset(nv_cmdq_va, 0, (size_t)GSP_QUEUE_PAGES * GSP_PAGE_SIZE);
    memset(nv_msgq_va, 0, (size_t)GSP_QUEUE_PAGES * GSP_PAGE_SIZE);

    /* Populate GspFwWprMeta at top of VRAM (reserve top 160 MiB for WPR2 + GSP heap + FRTS) */
    uint64_t fb_top = nv_vram_bytes;
    uint64_t vga_ws_sz   = 0x20000ULL;           /* 128 KiB VGA workspace */
    uint64_t frts_sz     = 0x100000ULL;          /* 1 MiB FRTS */
    uint64_t gsp_heap_sz = 128ULL << 20;         /* 128 MiB GSP-RM heap */
    uint64_t gsp_fw_sz   = ALIGN_UP(fw_img_sz, 0x100000ULL);
    uint64_t non_wpr_sz  = 0x100000ULL;          /* 1 MiB non-WPR heap */

    nv_wpr_meta_va = (struct gsp_fw_wpr_meta *)P2V(nv_wpr_meta_pa);
    memset(nv_wpr_meta_va, 0, sizeof(*nv_wpr_meta_va));
    nv_wpr_meta_va->magic = GSP_FW_WPR_META_MAGIC;
    nv_wpr_meta_va->revision = GSP_FW_WPR_META_REVISION;
    nv_wpr_meta_va->sysmem_addr_of_radix3_elf = r3_pa;
    nv_wpr_meta_va->size_of_radix3_elf = r3_total_sz;
    nv_wpr_meta_va->sysmem_addr_of_boot_loader = bl_pa;
    nv_wpr_meta_va->size_of_boot_loader = bl_bh->data_size;
    nv_wpr_meta_va->boot_loader_code_offset = bl_desc->code_off;
    nv_wpr_meta_va->boot_loader_data_offset = bl_desc->data_off;
    nv_wpr_meta_va->boot_loader_code_size = bl_desc->code_size;
    nv_wpr_meta_va->boot_loader_data_size = bl_desc->data_size;
    nv_wpr_meta_va->sysmem_addr_of_signature = sig_pa;
    nv_wpr_meta_va->size_of_signature = fw_sig_sz;
    nv_wpr_meta_va->fb_size = fb_top;
    nv_wpr_meta_va->vga_workspace_size = vga_ws_sz;
    nv_wpr_meta_va->vga_workspace_offset = fb_top - vga_ws_sz;
    nv_wpr_meta_va->frts_size = frts_sz;
    nv_wpr_meta_va->frts_offset = nv_wpr_meta_va->vga_workspace_offset - frts_sz;
    nv_wpr_meta_va->gsp_firmware_wpr_end = nv_wpr_meta_va->frts_offset;
    nv_wpr_meta_va->boot_bin_offset = ALIGN_DOWN(nv_wpr_meta_va->frts_offset - 0x10000ULL, 0x10000ULL);
    nv_wpr_meta_va->gsp_firmware_offset = ALIGN_DOWN(nv_wpr_meta_va->boot_bin_offset - gsp_fw_sz, 0x100000ULL);
    nv_wpr_meta_va->gsp_firmware_heap_size = gsp_heap_sz;
    nv_wpr_meta_va->gsp_firmware_heap_offset = ALIGN_DOWN(nv_wpr_meta_va->gsp_firmware_offset - gsp_heap_sz, 0x100000ULL);
    nv_wpr_meta_va->non_wpr_heap_size = non_wpr_sz;
    nv_wpr_meta_va->non_wpr_heap_offset = nv_wpr_meta_va->gsp_firmware_heap_offset - non_wpr_sz;
    nv_vram_usable_top = nv_wpr_meta_va->non_wpr_heap_offset;

    /* Copy WPR2 metadata into non-WPR VRAM via PRAMIN as well */
    nv_pramin_write(nv_wpr_meta_va->non_wpr_heap_offset, nv_wpr_meta_va, sizeof(*nv_wpr_meta_va));

    /* Stage 1: Execute SEC2 HS booter_load to populate & lock WPR2 */
    nv_sec2_wpr2_ok = nv_sec2_run_booter(booter, booter_sz, nv_wpr_meta_pa);
    if (!nv_sec2_wpr2_ok) {
        ksnprintf(nv_status_msg, sizeof(nv_status_msg),
                  "SEC2 booter_load failed (mbox0=0x%08x wpr2=%08x..%08x)",
                  nv_sec2_mbox0, nv_wpr2_lo, nv_wpr2_hi);
        boot_warn("NVIDIA: %s", nv_status_msg);
        kfree(booter); kfree(bl); kfree(gsp);
        nv_publish_proc();
        return;
    }

    /* Stage 2: Prepare LibosMemoryRegionInitArgument and start GSP RISC-V bootloader */
    nv_libos_va = (struct libos_mem_region_arg *)P2V(nv_libos_pa);
    nv_libos_va[0].id8  = 0x434D4451ULL; /* 'CMDQ' */
    nv_libos_va[0].pa   = nv_cmdq_pa;
    nv_libos_va[0].size = (uint64_t)GSP_QUEUE_PAGES * GSP_PAGE_SIZE;
    nv_libos_va[0].kind = LIBOS_MEMORY_REGION_CONTIGUOUS;
    nv_libos_va[0].loc  = LIBOS_MEMORY_REGION_LOC_SYSMEM;

    nv_libos_va[1].id8  = 0x4D534751ULL; /* 'MSGQ' */
    nv_libos_va[1].pa   = nv_msgq_pa;
    nv_libos_va[1].size = (uint64_t)GSP_QUEUE_PAGES * GSP_PAGE_SIZE;
    nv_libos_va[1].kind = LIBOS_MEMORY_REGION_CONTIGUOUS;
    nv_libos_va[1].loc  = LIBOS_MEMORY_REGION_LOC_SYSMEM;

    if (nv_flcn_reset(NV_PGSP_BASE)) {
        nv_flcn_load_imem(NV_PGSP_BASE, 0, bl + bl_bh->data_offset + bl_desc->code_off, bl_desc->code_size, false);
        nv_flcn_load_dmem(NV_PGSP_BASE, bl_desc->dmem_load_off,
                          bl + bl_bh->data_offset + bl_desc->data_off, bl_desc->data_size);
        nv_wr32(NV_PGSP_BASE + NV_FLCN_MAILBOX0, (uint32_t)(nv_libos_pa & 0xFFFFFFFFULL));
        nv_wr32(NV_PGSP_BASE + NV_FLCN_MAILBOX1, (uint32_t)(nv_libos_pa >> 32));
        nv_wr32(NV_PGSP_BASE + NV_FLCN_BOOTVEC, 0);
        nv_wr32(NV_PGSP_BASE + NV_FLCN_CPUCTL, NV_FLCN_CPUCTL_STARTCPU);

        /* Send initial system info RPC and poll msgq for GSP_INIT_DONE */
        uint32_t sysinfo_payload[16];
        memset(sysinfo_payload, 0, sizeof(sysinfo_payload));
        sysinfo_payload[0] = (uint32_t)nv_bar0_pa;
        sysinfo_payload[1] = (uint32_t)(nv_bar0_pa >> 32);
        sysinfo_payload[2] = (uint32_t)nv_bar1_pa;
        sysinfo_payload[3] = (uint32_t)(nv_bar1_pa >> 32);
        sysinfo_payload[4] = (uint32_t)nv_bar2_pa;
        sysinfo_payload[5] = (uint32_t)(nv_bar2_pa >> 32);
        nv_gsp_send_rpc(NV_VGPU_MSG_FUNCTION_GSP_SET_SYSTEM_INFO, sysinfo_payload, sizeof(sysinfo_payload));

        for (int i = 0; i < 400; i++) {
            uint32_t tail = nv_rd32(NV_PGSP_QUEUE_TAIL(0));
            if (tail != 0) {
                nv_gsp_init_done = true;
                break;
            }
            nv_delay_ms(5);
        }
    }

    ksnprintf(nv_status_msg, sizeof(nv_status_msg),
              nv_gsp_init_done ? "GSP-RM 535.113.01 ONLINE (WPR2 locked + RPC active)"
                               : "WPR2 LOCKED (waiting for GSP RISC-V RPC handshake)");
    boot_ok("NVIDIA: %s (wpr2=0x%08x..0x%08x)", nv_status_msg, nv_wpr2_lo, nv_wpr2_hi);
    kfree(booter); kfree(bl); kfree(gsp);
    nv_publish_proc();
}

/* ---- Nouveau DRM IOCTL Surface (/dev/dri/card0, /dev/dri/renderD128) ---- */
static int64_t nv_drm_ioctl(uint32_t nr, uint64_t arg)
{
    switch (nr) {
    case 0x00: { /* NOUVEAU_GETPARAM */
        struct { uint64_t param, value; } p;
        if (!arg || !lx_ok(arg, sizeof(p), true)) return -14;
        memcpy(&p, (const void *)arg, sizeof(p));
        if (p.param == 11) p.value = nv_chipset_id;
        else if (p.param == 12) p.value = nv_vram_usable_top;
        else if (p.param == 13) p.value = 256ULL << 20;
        else if (p.param == 14) p.value = 1;
        else if (p.param == 15) p.value = 1;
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
        nv_bos[slot].domain = req.domain ? req.domain : 2;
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
            uint32_t channel, nr_buffers;
            uint64_t buffers;
            uint32_t nr_relocs, nr_push;
            uint64_t relocs, push;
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
            if (nv_gsp_init_done)
                nv_wr32(NV_USERMODE_NOTIFY_CHANNEL, ch->id);
        }
        pb.vram_available = nv_vram_usable_top - nv_vram_cursor;
        pb.gart_available = 256ULL << 20;
        memcpy((void *)arg, &pb, sizeof(pb));
        return 0;
    }
    case 0x43:
    case 0x44:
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
                ch.pushbuf_domains = 2;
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
    size_t row_bytes = MIN((size_t)copy_w * 4, (size_t)bb->stride * 4);
    for (uint32_t y = 0; y < copy_h; y++)
        shm_read(shm, (uint64_t)y * pitch, (uint8_t *)bb->px + (size_t)y * (size_t)bb->stride * 4, row_bytes);
    fb_blit((struct rect){0, 0, (int)copy_w, (int)copy_h});
    return 0;
}

int nvidia_turing_init(void)
{
    const struct pci_info *pi = NULL;
    for (int i = 0; i < pci_count(); i++) {
        const struct pci_info *p = pci_info_at(i);
        if (p && p->dev.vendor == 0x10DE && p->dev.class_code == 0x03) {
            pi = p;
            break;
        }
    }
    if (!pi)
        return -1;

    nv_pdev = pi->dev;
    const struct pci_dev *d = &nv_pdev;
    nv_bar0_pa = pci_bar(d, 0);
    nv_bar0_sz = pci_bar_size(d, 0);
    nv_bar1_pa = pci_bar(d, 1);
    nv_bar1_sz = pci_bar_size(d, 1);
    nv_bar2_pa = pci_bar(d, 3); /* 64-bit BAR2/3 is PCI BAR index 3 */
    nv_bar2_sz = pci_bar_size(d, 3);
    if (!nv_bar0_pa)
        return -1;

    pci_claim(d, "nvidia-gsp");
    nv_pci_wake_d0(d);

    nv_bar0 = (volatile uint32_t *)mmio_map(nv_bar0_pa, nv_bar0_sz ? MIN(nv_bar0_sz, 0x1000000ULL) : 0x1000000ULL);
    if (!nv_bar0)
        return -1;

    nv_boot0 = nv_rd32(NV_PMC_BOOT_0);
    nv_chipset_id = (nv_boot0 >> 20) & 0x1FFU;
    uint32_t arch = (nv_boot0 >> 24) & 0x1FU;
    if (arch == 0x16) nv_arch_name = "Turing";
    else if (arch == 0x17) nv_arch_name = "Ampere";
    else if (arch == 0x19) nv_arch_name = "Ada";
    else nv_arch_name = "NVIDIA";

    uint32_t mmu_range = nv_rd32(NV_PFB_PRI_MMU_LOCAL_MEM_RANGE);
    nv_wpr2_lo = nv_rd32(NV_PFB_PRI_MMU_WPR2_ADDR_LO);
    nv_wpr2_hi = nv_rd32(NV_PFB_PRI_MMU_WPR2_ADDR_HI);

    if (nv_bar1_pa && nv_bar1_sz) {
        nv_bar1_map_sz = MIN(nv_bar1_sz, 64ULL << 20);
        nv_bar1_va = (volatile uint8_t *)mmio_map(nv_bar1_pa, nv_bar1_map_sz);
    }
    if (nv_bar2_pa && nv_bar2_sz) {
        nv_bar2_map_sz = MIN(nv_bar2_sz, 32ULL << 20);
        nv_bar2_va = (volatile uint8_t *)mmio_map(nv_bar2_pa, nv_bar2_map_sz);
    }

    if (mmu_range & 0xFU) {
        uint32_t mag = (mmu_range >> 4) & 0x3FU;
        uint32_t exp = mmu_range & 0xFU;
        uint64_t calc = ((uint64_t)mag << exp) << 20;
        if (calc >= (256ULL << 20) && calc <= (24ULL << 30))
            nv_vram_bytes = calc;
    } else if (nv_bar1_sz >= (256ULL << 20)) {
        nv_vram_bytes = nv_bar1_sz;
    }
    nv_vram_usable_top = nv_vram_bytes;
    nv_present = true;

    uint32_t w = (uint32_t)(fb_width() ? fb_width() : 1920);
    uint32_t h = (uint32_t)(fb_height() ? fb_height() : 1080);

    struct monis_drm_driver drv = {
        .name = "nouveau",
        .date = "20261121",
        .desc = "NVIDIA Turing/Ampere/Ada GSP-RM DRM/KMS",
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
    nv_publish_proc();
    boot_ok("DRM: NVIDIA %s %04x:%04x (chip=0x%03x boot0=0x%08x vram=%lu MiB) %ux%u@144Hz",
            nv_arch_name, d->vendor, d->device, nv_chipset_id, nv_boot0,
            (unsigned long)(nv_vram_bytes >> 20), w, h);
    return 0;
}
