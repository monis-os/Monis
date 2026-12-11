/* kernel/drivers/nvidia_turing.c - Monis Universal Clean-Room NVIDIA GPU Driver
 * Supports all 96 Turing / Ampere / Ada Lovelace / Blackwell GeForce PCI IDs (universal.txt).
 *
 * Milestone 1: PCIe D0 wake, BAR0/BAR1/BAR2 mapping, NV_PMC_BOOT_0 + universal.txt ID lookup, /proc/nv
 * Milestone 2: PRAMIN 1 MiB sliding VRAM window, WPR2 layout, Radix3 DMA tables, VMM v2 page tables
 * Milestone 3: SEC2 Falcon HS booter_load (WPR2) + GSP RISC-V bootloader + Lockless RPC queues
 * Milestone 4: GSP-RM RM_ALLOC/RM_CONTROL (Client -> Device -> Subdevice -> VASpace -> GPFIFO + 3D + Copy)
 *              + Full Nouveau DRM uAPI (classic PUSHBUF + modern Mesa 25 VM_INIT / VM_BIND / EXEC)
 */
#include "../linuxkpi/include/drm/drm_monis.h"
#include "nvidia_gsp.h"
#include "nvidia_ids.h"
#include "nv_zpatch.h"
#include "nv_st3d.h"
#include "pci.h"
#include "mm.h"
#include "fs.h"
#include "arch.h"
#include "lib.h"
#include "hw.h"
#include "gfx.h"
#include "drivers.h"
#include "sched.h"

#define NV_MAX_BOS      16384
#define NV_MAX_CHANNELS 64
#define NV_GPFIFO_ENTS  512

struct nv_bo {
    bool     used;
    bool     exported;
    bool     is_gart;
    bool     cpu_mapped;
    bool     cpu_dirty;
    uint32_t handle;
    uint64_t size;
    uint64_t vram_off;
    uint64_t gpu_va;
    uint64_t map_handle;
    uint32_t domain;
    uint32_t tile_mode;
    uint32_t tile_flags;
    uint32_t busy_seq;   /* completion fence seq of the last submission that used this BO (0 = idle) */
    uint8_t  busy_slot;  /* channel slot of that submission */
};

struct nv_channel {
    bool     used;
    uint32_t id;
    uint32_t h_channel;
    uint32_t h_3d;
    uint32_t h_copy;
    uint32_t h_2d;
    uint32_t h_i2m;
    uint32_t h_compute;
    uint64_t userd_vram_off;
    uint64_t gpfifo_vram_off;
    uint32_t gpfifo_put;
    uint32_t gpfifo_entries;
    uint32_t work_submit_token;
};

static bool nv_present;
static bool nv_sim_mode;
static uint32_t nv_sim_sec2_mb0, nv_sim_sec2_mb1, nv_sim_sec2_ctl;
static uint32_t nv_sim_gsp_mb0, nv_sim_gsp_mb1, nv_sim_gsp_ctl, nv_sim_gsp_tail;
static uint32_t nv_sim_wpr2_lo, nv_sim_wpr2_hi;
static uint32_t nv_sim_fbif_sec2, nv_sim_fbif_gsp;
static struct pci_dev nv_pdev;
static const struct nv_gpu_id *nv_gpu_info;
static volatile uint32_t *nv_bar0;
static volatile uint8_t  *nv_bar1_va;
static volatile uint8_t  *nv_bar2_va;
static uint64_t nv_bar0_pa, nv_bar0_sz;
static uint64_t nv_bar1_pa, nv_bar1_sz, nv_bar1_map_sz;
static uint64_t nv_bar2_pa, nv_bar2_sz, nv_bar2_map_sz;
static uint32_t nv_boot0;
static uint32_t nv_chipset_id = 0x166U;
static uint8_t  nv_gen = NV_GEN_TURING;
static const char *nv_arch_name = "Turing";
static const char *nv_gpu_name = "NVIDIA GeForce";
static const char *nv_chip_name = "TU106";
static uint32_t nv_gpfifo_class = TURING_CHANNEL_GPFIFO_A;
static uint32_t nv_3d_class     = TURING_A_3D;
static uint32_t nv_copy_class   = TURING_DMA_COPY_A;
static uint64_t nv_vram_bytes = 256ULL << 20;
static uint64_t nv_vram_usable_top = 256ULL << 20;
static uint64_t nv_vram_cursor = 0x02000000ULL; /* Start at 32 MiB, safely above live UEFI GOP framebuffer */
static uint64_t nv_gpu_va_cursor = 0x40000000ULL; /* Above GSP-RM reserved 0x20000000..0x3FFFFFFF PDE range */

/* GSP-RM 535.113.01 runtime state */
static bool nv_gsp_fw_loaded;
static bool nv_sec2_wpr2_ok;
static bool nv_gsp_init_done;
static bool nv_rm_objects_ready;
static uint32_t nv_sec2_mbox0, nv_sec2_mbox1;
static uint32_t nv_wpr2_lo, nv_wpr2_hi;
static uint64_t nv_wpr2_verified;
static bool nv_msi_cap_found;
static uint32_t nv_rpc_seq = 0;
static uint32_t nv_h_client    = 0xC1000001U;
static uint32_t nv_h_device    = 0xD0000001U;
static uint32_t nv_h_subdevice = 0x50000001U;
static uint32_t nv_h_vaspace   = 0xA0000001U;
static uint32_t nv_next_obj_h  = 0xE0000001U;
static uint64_t nv_vmm_pd3_pa, nv_vmm_pd2_pa, nv_vmm_pd1_pa;
static uint64_t nv_vm_bindings;
static uint64_t nv_exec_submits;
static uint64_t nv_fence_pa;
static volatile uint32_t *nv_fence_va;
static uint32_t nv_fence_seq;
static uint32_t nv_last_work_token;
static uint32_t nv_gp_ovf;
static uint32_t nv_last_gp_get;
static uint32_t nv_last_gp_put;
static uint32_t nv_hw_fence_val;
static uint32_t nv_rm_st_cli = 0xFFFFFFFFU, nv_rm_st_dev = 0xFFFFFFFFU, nv_rm_st_sub = 0xFFFFFFFFU;
static uint32_t nv_rm_st_vas = 0xFFFFFFFFU, nv_rm_st_pdes = 0xFFFFFFFFU, nv_rm_st_prom = 0xFFFFFFFFU, nv_rm_st_ch = 0xFFFFFFFFU, nv_rm_st_gr = 0xFFFFFFFFU;
static uint32_t nv_rm_st_bind = 0xFFFFFFFFU, nv_rm_st_sched = 0xFFFFFFFFU, nv_rm_st_tok = 0xFFFFFFFFU;
static uint32_t nv_rm_st_gch = 0xFFFFFFFFU, nv_rm_st_gprom = 0xFFFFFFFFU, nv_rm_st_g3d = 0xFFFFFFFFU;
static uint32_t nv_diag_userd_put_rb = 0, nv_diag_pgraph_st = 0, nv_diag_fe_esr = 0, nv_diag_db_en = 0;
static uint64_t nv_diag_inst_pdb = 0, nv_diag_fault_addr = 0;
static uint32_t nv_diag_fault_info = 0, nv_diag_fault_st = 0;
static uint32_t nv_diag_st_3d = 0xFFFFFFFFU, nv_diag_st_copy = 0xFFFFFFFFU, nv_diag_ce_inst = 0xFFFFFFFFU;
static uint32_t nv_diag_st_2d = 0xFFFFFFFFU, nv_diag_st_i2m = 0xFFFFFFFFU, nv_diag_st_comp = 0xFFFFFFFFU;
static uint32_t nv_diag_trap_addr = 0, nv_diag_trap_data = 0, nv_diag_cls_err = 0;
static uint32_t nv_mthdbuf_sz = 5U * 4096U;
static uint32_t nv_init_done_res = 0xFFFFFFFFU, nv_seq_cmds = 0, nv_seq_last_op = 0, nv_seq_sec2_mb0 = 0, nv_seq_timeouts = 0;
static uint32_t nv_bar1_blk_pre = 0, nv_bar1_blk_post = 0, nv_bar1_blk_now = 0;
static uint64_t nv_irq_count;
static uint32_t nv_riscv_cpuctl, nv_riscv_bcr, nv_riscv_br_ret;
static uint32_t nv_pre_wpr2_lo, nv_pre_wpr2_hi;
static bool nv_fwsec_ok;
static uint32_t nv_fwsec_step, nv_fwsec_src, nv_fwsec_pmu, nv_fwsec_pt, nv_fwsec_desc, nv_fwsec_err, nv_sec2_ctl;
static uint32_t nv_vbios_img0_sz, nv_vbios_e0_base;
static uint8_t *nv_booter_unload;
static size_t nv_booter_unload_sz;
static char nv_status_msg[128] = "Probed (waiting for payload firmware)";

/* Lockless GSP RPC DMA queues + 64 KiB Libos log buffers */
static uint64_t nv_cmdq_pa, nv_msgq_pa;
static uint64_t nv_loginit_pa, nv_logintr_pa, nv_logrm_pa;
static uint8_t *nv_cmdq_va, *nv_msgq_va;
static uint64_t nv_wpr_meta_pa;
static struct gsp_fw_wpr_meta *nv_wpr_meta_va;
static uint64_t nv_libos_pa;
static struct libos_mem_region_arg *nv_libos_va;

static struct nv_bo nv_bos[NV_MAX_BOS];
static uint16_t nv_bo_idx[16384]; /* O(1) direct cache: (slot + 1) keyed by handle & 16383 */
static int nv_exported_cnt = 0;
static struct nv_channel nv_channels[NV_MAX_CHANNELS];

static struct nv_bo *nv_bo_find(uint32_t handle)
{
    if (!handle)
        return NULL;
    uint16_t cached = nv_bo_idx[handle & 16383U];
    if (cached && cached <= NV_MAX_BOS) {
        struct nv_bo *b = &nv_bos[cached - 1U];
        if (b->used && b->handle == handle)
            return b;
    }
    for (int i = 0; i < NV_MAX_BOS; i++) {
        if (nv_bos[i].used && nv_bos[i].handle == handle) {
            nv_bo_idx[handle & 16383U] = (uint16_t)(i + 1);
            return &nv_bos[i];
        }
    }
    return NULL;
}
static uint32_t nv_next_chan = 1;
extern bool lx_ok(uint64_t p, uint64_t n, bool write);
extern bool cmdline_has(const char *key);

static inline uint32_t nv_rd32(uint32_t reg)
{
    if (nv_sim_mode) {
        if (reg == NV_PMC_BOOT_0) return 0x166000A1U; /* TU106 A1 (RTX 2060) */
        if (reg == NV_PFB_PRI_MMU_LOCAL_MEM_RANGE) return (6U << 4) | 10U; /* 6144 MiB */
        if (reg == NV_PFB_PRI_MMU_WPR2_ADDR_LO) return nv_sim_wpr2_lo;
        if (reg == NV_PFB_PRI_MMU_WPR2_ADDR_HI) return nv_sim_wpr2_hi;
        if (reg == NV_PSEC_BASE + NV_FLCN_CPUCTL) return nv_sim_sec2_ctl;
        if (reg == NV_PSEC_BASE + NV_FLCN_MAILBOX0) return nv_sim_sec2_mb0;
        if (reg == NV_PSEC_BASE + NV_FLCN_MAILBOX1) return nv_sim_sec2_mb1;
        if (reg == NV_PGSP_BASE + NV_FLCN_CPUCTL) return nv_sim_gsp_ctl;
        if (reg == NV_PGSP_QUEUE_TAIL(0)) return nv_sim_gsp_tail;
        if (reg == NV_PTIMER_TIME_0) return (uint32_t)(timer_ticks() * 1000000ULL);
        if (reg == NV_PTIMER_TIME_1) return (uint32_t)((timer_ticks() * 1000000ULL) >> 32);
        return 0;
    }
    return nv_bar0 ? nv_bar0[reg >> 2] : 0;
}

static void nv_sim_handle_wr32(uint32_t reg, uint32_t val)
{
    if (reg == NV_PSEC_BASE + NV_FLCN_FBIF_CTL) { nv_sim_fbif_sec2 = val; return; }
    if (reg == NV_PGSP_BASE + NV_FLCN_FBIF_CTL) { nv_sim_fbif_gsp = val; return; }
    if (reg == NV_PSEC_BASE + NV_FLCN_MAILBOX0) { nv_sim_sec2_mb0 = val; return; }
    if (reg == NV_PSEC_BASE + NV_FLCN_MAILBOX1) { nv_sim_sec2_mb1 = val; return; }
    if (reg == NV_PGSP_BASE + NV_FLCN_MAILBOX0) { nv_sim_gsp_mb0 = val; return; }
    if (reg == NV_PGSP_BASE + NV_FLCN_MAILBOX1) { nv_sim_gsp_mb1 = val; return; }
    if (reg == NV_PSEC_BASE + NV_FLCN_CPUCTL && (val & NV_FLCN_CPUCTL_STARTCPU)) {
        /* Validate exact 256-byte GspFwWprMeta + FBIF + Radix3 root */
        uint64_t pa = ((uint64_t)nv_sim_sec2_mb1 << 32) | nv_sim_sec2_mb0;
        struct gsp_fw_wpr_meta *m = pa ? (struct gsp_fw_wpr_meta *)P2V(pa) : NULL;
        bool ok = m && (nv_sim_fbif_sec2 & NV_FLCN_FBIF_CTL_ENABLE) &&
                  m->magic == GSP_FW_WPR_META_MAGIC && m->revision == GSP_FW_WPR_META_REVISION &&
                  m->sysmem_addr_of_radix3_elf != 0 && m->size_of_radix3_elf > 0x1000000ULL &&
                  m->gsp_fw_wpr_start < m->gsp_firmware_heap_offset &&
                  m->gsp_firmware_heap_offset < m->gsp_firmware_offset &&
                  m->gsp_firmware_offset < m->gsp_firmware_wpr_end;
        if (ok) {
            m->verified = GSP_FW_WPR_META_VERIFIED;
            nv_sim_wpr2_lo = (uint32_t)(m->gsp_fw_wpr_start >> 12);
            nv_sim_wpr2_hi = (uint32_t)(m->gsp_firmware_wpr_end >> 12);
            nv_sim_sec2_mb0 = 0;
        } else {
            nv_sim_sec2_mb0 = 0xDEAD0001U;
        }
        nv_sim_sec2_ctl = NV_FLCN_CPUCTL_HALTED;
        return;
    }
    if ((reg == (NV_PGSP_BASE + 0x080U) || reg == NV_PGSP_QUEUE_HEAD(0)) &&
        nv_sim_wpr2_hi > nv_sim_wpr2_lo && nv_msgq_va && nv_sim_gsp_tail == 0 &&
        (nv_sim_fbif_gsp & NV_FLCN_FBIF_CTL_ENABLE)) {
        /* Validate Libos args + emit real GSP_INIT_DONE (0x1001) RPC into msgq + write LOGINIT */
        if (nv_loginit_pa) {
            const char *msg = "[TU106-SIM] GSP-RM 535.113.01 booted in WPR2 (verified=0xa0a0a0a0a0a0a0a0)\n"
                              "[TU106-SIM] PGRAPH TURING_A (0xC597) + COPY (0xC5B5) + VMM v2 ONLINE\n";
            memcpy((uint8_t *)P2V(nv_loginit_pa) + 136, msg, strlen(msg));
        }
        struct gsp_queue_tx_hdr *tx = (struct gsp_queue_tx_hdr *)nv_msgq_va;
        uint8_t *slot = nv_msgq_va + GSP_PAGE_SIZE;
        memset(slot, 0, GSP_PAGE_SIZE);
        struct gsp_msg_header *mh = (struct gsp_msg_header *)slot;
        struct gsp_rpc_header *rh = (struct gsp_rpc_header *)(slot + sizeof(*mh));
        mh->sequence = 1;
        mh->elem_count = 1;
        rh->header_version = (3U << 24);
        rh->signature = GSP_MSG_HDR_MAGIC;
        rh->length = (uint32_t)sizeof(*rh);
        rh->function = NV_VGPU_MSG_EVENT_GSP_INIT_DONE;
        rh->sequence = 1;
        tx->write_ptr = 1;
        nv_sim_gsp_tail = 1;
    }
}

static inline void nv_wr32(uint32_t reg, uint32_t val)
{
    if (nv_sim_mode) {
        nv_sim_handle_wr32(reg, val);
        return;
    }
    if (nv_bar0)
        nv_bar0[reg >> 2] = val;
}

static uint64_t nv_read_ptimer(void)
{
    uint32_t hi0, lo, hi1;
    do {
        hi0 = nv_rd32(NV_PTIMER_TIME_1);
        lo  = nv_rd32(NV_PTIMER_TIME_0);
        hi1 = nv_rd32(NV_PTIMER_TIME_1);
    } while (hi0 != hi1);
    return ((uint64_t)hi1 << 32) | (uint64_t)lo;
}

static bool nv_in_kthread = false;

static void nv_delay_ms(uint32_t ms)
{
    if (nv_in_kthread && current) {
        sleep_ms(ms ? ms : 1U);
        return;
    }
    uint64_t rflags;
    __asm__ volatile("pushfq; popq %0" : "=r"(rflags));
    if (!(rflags & 0x200ULL) || !current) {
        /* Interrupts disabled or early boot: busy-wait via TSC so we never deadlock */
        uint64_t hz = cpu.tsc_mhz ? (uint64_t)cpu.tsc_mhz * 1000ULL : 2000000ULL;
        uint64_t t0 = rdtsc();
        while (rdtsc() - t0 < (uint64_t)ms * hz)
            __asm__ volatile("pause");
        return;
    }
    sleep_ms(ms);
}

static uint64_t nv_vram_in_use;
static void nv_publish_proc(void)
{
    static char buf[4096];
    uint32_t temp_c = 46;
    bool pgraph_busy = false;
    if (!nv_sim_mode && nv_bar0) {
        uint32_t raw_t = nv_rd32(0x00020400U); /* NV_THERM_TEMPENC */
        uint32_t c = (raw_t >> 5) & 0x1FFU;
        temp_c = (c <= 125U) ? c : 0U;
        pgraph_busy = (nv_rd32(0x00400700U) != 0); /* NV_PGRAPH_STATUS */
    }
    int len = ksnprintf(buf, sizeof(buf),
        "Monis Universal NVIDIA GPU Driver (Clean-Room GSP-RM 535.113.01)\n"
        "GPU      : %s (%s / %s, chip=0x%03x)\n"
        "PCI      : %02x:%02x.%u  ID=%04x:%04x  boot0=0x%08x\n"
        "Classes  : GPFIFO=0x%04x  3D=0x%04x  COPY=0x%04x\n"
        "BAR0     : pa=0x%lx size=%lu MiB\n"
        "BAR1     : pa=0x%lx size=%lu MiB (mapped %lu MiB)\n"
        "BAR2     : pa=0x%lx size=%lu MiB (mapped %lu MiB)\n"
        "VRAM     : %lu MiB total (%lu MiB usable, %lu MiB allocated)\n"
        "Thermal  : %u C  PGRAPH=%s\n"
        "WPR2     : lo=0x%08x hi=0x%08x  pre=%08x..%08x  fwsec=%d(s=%u src=%u i0=0x%x e0=0x%x pmu=0x%x pt=0x%x desc=0x%x err=0x%x)  SEC2_OK=%d (ctl=0x%08x mbox0=0x%08x mbox1=0x%08x verified=0x%lx)\n"
        "GSP-RM   : fw_loaded=%d  init_done=%d(res=0x%x seq=%u op=%u mb0=0x%x to=%u)  rm_objects=%d  msi_cap=%d  riscv_ctl=0x%08x br_ret=0x%08x\n"
        "RMStatus : cli=0x%x dev=0x%x sub=0x%x vas=0x%x pdes=0x%x prom=0x%x ch=0x%x gr=0x%x bind=0x%x sched=0x%x tok=0x%x\n"
        "VMM/Exec : pd3=0x%lx  vm_binds=%lu  exec_submits=%lu  fence_seq=%u  irqs=%lu  tok=0x%x  gp=%u/%u  hw_fence=0x%08x  gp_ovf=%u\n"
        "Status   : %s\n",
        nv_gpu_name, nv_chip_name, nv_arch_name, nv_chipset_id,
        nv_pdev.bus, nv_pdev.slot, nv_pdev.func,
        nv_pdev.vendor, nv_pdev.device, nv_boot0,
        nv_gpfifo_class, nv_3d_class, nv_copy_class,
        (unsigned long)nv_bar0_pa, (unsigned long)(nv_bar0_sz >> 20),
        (unsigned long)nv_bar1_pa, (unsigned long)(nv_bar1_sz >> 20), (unsigned long)(nv_bar1_map_sz >> 20),
        (unsigned long)nv_bar2_pa, (unsigned long)(nv_bar2_sz >> 20), (unsigned long)(nv_bar2_map_sz >> 20),
        (unsigned long)(nv_vram_bytes >> 20), (unsigned long)(nv_vram_usable_top >> 20),
        (unsigned long)(nv_vram_in_use >> 20),
        temp_c, pgraph_busy ? "BUSY" : "IDLE",
        nv_wpr2_lo, nv_wpr2_hi, nv_pre_wpr2_lo, nv_pre_wpr2_hi,
        nv_fwsec_ok ? 1 : 0, nv_fwsec_step, nv_fwsec_src, nv_vbios_img0_sz, nv_vbios_e0_base,
        nv_fwsec_pmu, nv_fwsec_pt, nv_fwsec_desc, nv_fwsec_err,
        nv_sec2_wpr2_ok ? 1 : 0, nv_sec2_ctl, nv_sec2_mbox0, nv_sec2_mbox1, (unsigned long)nv_wpr2_verified,
        nv_gsp_fw_loaded ? 1 : 0, nv_gsp_init_done ? 1 : 0,
        nv_init_done_res, nv_seq_cmds, nv_seq_last_op, nv_seq_sec2_mb0, nv_seq_timeouts,
        nv_rm_objects_ready ? 1 : 0, nv_msi_cap_found ? 1 : 0,
        nv_riscv_cpuctl, nv_riscv_br_ret,
        nv_rm_st_cli, nv_rm_st_dev, nv_rm_st_sub, nv_rm_st_vas, nv_rm_st_pdes, nv_rm_st_prom,
        nv_rm_st_ch, nv_rm_st_gr, nv_rm_st_bind, nv_rm_st_sched, nv_rm_st_tok,
        (unsigned long)nv_vmm_pd3_pa, (unsigned long)nv_vm_bindings, (unsigned long)nv_exec_submits,
        nv_fence_seq, (unsigned long)nv_irq_count, nv_last_work_token, nv_last_gp_get, nv_last_gp_put, nv_hw_fence_val, nv_gp_ovf,
        nv_status_msg);
    vfs_write_file("/proc/nv", buf, (size_t)len);
}

static void nv_dump_gsp_logs(void);
static void nv_pramin_read(uint64_t vram_addr, void *dst_buf, size_t len);
static void nv_pramin_write(uint64_t vram_addr, const void *src, size_t len);

/* ---- GPFIFO push-segment instrumentation (diagnostic only, no behaviour change) ---- */
struct nv_pushrec {
    uint32_t seq, chid, token, put;
    uint64_t gpraw, gva;
    uint32_t len_dw, handle;
    uint8_t  is_gart, oob, found, pad;
    uint64_t bo_va, bo_size, off, lenraw;
    uint32_t cpu[8], gpu[8];
};
static struct nv_pushrec nv_push_log[64];
static uint32_t nv_push_seq;
/* First 16 GP pushes (<=256 dwords each, CPU view) per channel slot, slots 0..7 */
struct nv_bodesc {
    bool     found, is_gart;
    uint32_t handle, tile_mode, tile_flags, kind;
    uint64_t va, bova, vram_off, size;
};
struct nv_pfcap {
    bool     set;
    uint32_t chid;
    uint16_t mask;
    uint16_t n[16];
    uint32_t dw[16][256];
    uint32_t rt_hi, rt_lo, z_hi, z_lo;
    struct nv_bodesc rt, zeta;
};
static uint64_t nv_turing_pte_kind(uint32_t tile_flags, bool is_gart);

static void nv_bo_describe(uint64_t va, struct nv_bodesc *o)
{
    memset(o, 0, sizeof(*o));
    o->va = va;
    for (int i = 0; i < NV_MAX_BOS; i++) {
        const struct nv_bo *b = &nv_bos[i];
        if (b->used && va >= b->gpu_va && va < b->gpu_va + b->size) {
            o->found = true;
            o->is_gart = b->is_gart;
            o->handle = b->handle;
            o->tile_mode = b->tile_mode;
            o->tile_flags = b->tile_flags;
            o->kind = (uint32_t)(nv_turing_pte_kind(b->tile_flags, b->is_gart) >> 56);
            o->bova = b->gpu_va;
            o->vram_off = b->vram_off;
            o->size = b->size;
            return;
        }
    }
}

/* Track RT0 (0x800/0x804) and ZETA (0xfe0/0xfe4) addresses written by a captured push */
static void nv_pf_scan(struct nv_pfcap *pf, uint32_t gi)
{
    const uint32_t *d = pf->dw[gi];
    uint32_t n = pf->n[gi], i = 0;
    bool chg = false;
    while (i < n) {
        uint32_t w = d[i], op = w >> 29, cnt = (w >> 16) & 0x1FFFU, m = (w & 0xFFFU) << 2;
        if (op == 1U || op == 3U || op == 5U) {
            for (uint32_t k = 0; k < cnt && i + 1U + k < n; k++) {
                uint32_t a = (op == 1U) ? m + 4U * k : (op == 5U ? m + (k ? 4U : 0U) : m);
                uint32_t v = d[i + 1U + k];
                if (a == 0x800U) { pf->rt_hi = v; chg = true; }
                else if (a == 0x804U) { pf->rt_lo = v; chg = true; }
                else if (a == 0xFE0U) { pf->z_hi = v; chg = true; }
                else if (a == 0xFE4U) { pf->z_lo = v; chg = true; }
            }
            i += 1U + cnt;
        } else {
            i += 1U;
        }
    }
    if (chg) {
        nv_bo_describe(((uint64_t)pf->rt_hi << 32) | pf->rt_lo, &pf->rt);
        nv_bo_describe(((uint64_t)pf->z_hi << 32) | pf->z_lo, &pf->zeta);
    }
}
static struct nv_pfcap nv_pf[8];
static uint32_t nv_ch_gget[NV_MAX_CHANNELS]; /* last GP_GET read per channel slot */
static bool nv_ch_used_pb[NV_MAX_CHANNELS], nv_ch_used_ex[NV_MAX_CHANNELS];


/* Snapshot of a channel taken at CHANNEL_FREE (kept after the channel is gone) */
struct nv_chsnap {
    bool     valid;
    uint32_t id, token, put, get, h3d;
    bool     pb, ex;
    uint64_t gpent[4]; /* gp[get-2 .. get+1] */
};
static struct nv_chsnap nv_snaps[16];
static uint32_t nv_nsnap;
static bool nv_halted_set;
static struct nv_chsnap nv_halted_snap;
static struct nv_pfcap nv_halted_cap;

static void nv_chan_snapshot(uint32_t slot)
{
    const struct nv_channel *c = &nv_channels[slot];
    struct nv_chsnap s;
    memset(&s, 0, sizeof(s));
    s.valid = true;
    s.id = c->id;
    s.token = c->work_submit_token;
    s.put = c->gpfifo_put;
    s.h3d = c->h_3d;
    s.pb = nv_ch_used_pb[slot];
    s.ex = nv_ch_used_ex[slot];
    if (c->userd_vram_off && !nv_sim_mode && nv_bar0)
        nv_pramin_read(c->userd_vram_off + 0x88U, &s.get, 4U);
    else
        s.get = nv_ch_gget[slot];
    if (c->gpfifo_vram_off && c->gpfifo_entries) {
        const volatile uint64_t *gp = (const volatile uint64_t *)P2V(c->gpfifo_vram_off);
        for (uint32_t j = 0; j < 4U; j++)
            s.gpent[j] = gp[(s.get + c->gpfifo_entries - 2U + j) % c->gpfifo_entries];
    }
    nv_snaps[nv_nsnap % 16U] = s;
    nv_nsnap++;
    if (!nv_halted_set && c->gpfifo_entries && s.get != (s.put % c->gpfifo_entries) && (s.pb || s.ex)) {
        nv_halted_set = true;
        nv_halted_snap = s;
        if (slot < 8U)
            nv_halted_cap = nv_pf[slot];
    }
    /* A reused slot must not inherit the old capture */
    if (slot < 8U) {
        memset(&nv_pf[slot], 0, sizeof(nv_pf[slot]));
        nv_ch_used_pb[slot] = false;
        nv_ch_used_ex[slot] = false;
        nv_ch_gget[slot] = 0;
    }
}
/* Count a push that fills the ring up to the last-read GP_GET while GP_GET != put (pure counting) */
static void nv_gp_ovf_check(const struct nv_channel *ch, uint32_t put_before)
{
    uint32_t slot = (uint32_t)(ch - nv_channels);
    uint32_t gg = nv_ch_gget[slot];
    uint32_t newput = (put_before + 1U) % ch->gpfifo_entries;
    if (gg != put_before && newput == gg)
        nv_gp_ovf++;
}

static void nv_push_record(const struct nv_channel *ch, uint32_t put, uint64_t gpraw, uint64_t gva,
                           uint64_t len_dw, const struct nv_bo *bo, uint64_t off, uint64_t lenraw,
                           bool allow_pf)
{
    uint32_t slot = (uint32_t)(ch - nv_channels);
    if (slot < NV_MAX_CHANNELS) {
        if (allow_pf) nv_ch_used_pb[slot] = true; else nv_ch_used_ex[slot] = true;
    }
    struct nv_pushrec *r = &nv_push_log[nv_push_seq % 64U];
    memset(r, 0, sizeof(*r));
    r->chid = ch->id;
    r->token = ch->work_submit_token;
    r->put = put;
    r->gpraw = gpraw;
    r->gva = gva;
    r->len_dw = (uint32_t)len_dw;
    r->off = off;
    r->lenraw = lenraw;
    if (bo) {
        r->found = 1;
        r->handle = bo->handle;
        r->is_gart = bo->is_gart ? 1 : 0;
        r->bo_va = bo->gpu_va;
        r->bo_size = bo->size;
        if (off + lenraw > bo->size)
            r->oob = 1;
        if (off + 4U <= bo->size) {
            uint64_t avail = bo->size - off;
            size_t nb = avail < 32U ? (size_t)avail : 32U;
            if (drm_gem_copy_out_off(bo->handle, off, r->cpu, nb) != 0)
                memset(r->cpu, 0, sizeof(r->cpu));
            if (bo->is_gart) {
                for (size_t i = 0; i < nb / 4U; i++) {
                    uint64_t o = off + i * 4U;
                    uint64_t pa = drm_gem_page_pa(bo->handle, o >> 12);
                    if (pa)
                        r->gpu[i] = *(volatile uint32_t *)((uint8_t *)P2V(pa) + (o & 0xFFFU));
                }
            } else if (!nv_sim_mode && nv_bar0) {
                nv_pramin_read(bo->vram_off + off, r->gpu, nb);
            }
        }
        if (slot < 8U && put < 16U && off + 4U <= bo->size) {
            struct nv_pfcap *pf = &nv_pf[slot];
            if (!pf->set) { pf->set = true; pf->chid = ch->id; }
            if (!(pf->mask & (1U << put))) {
                uint64_t avail = bo->size - off;
                uint64_t want = lenraw < 1024U ? lenraw : 1024U;
                if (want > avail) want = avail;
                if (drm_gem_copy_out_off(bo->handle, off, pf->dw[put], (size_t)want) == 0) {
                    pf->n[put] = (uint16_t)(want / 4U);
                        nv_pf_scan(pf, put);
                    }
                pf->mask |= (uint16_t)(1U << put);
            }
        }
    } else {
        r->oob = 1;
    }
    r->seq = ++nv_push_seq;
}

/* ------------------------------------------------------------------------------------------------
 * Bisect mode (XID 69 hunt): the first NV_BIS_PUSHES push entries of every Mesa channel are split at
 * method-header boundaries; each piece is its own GPFIFO entry pointing INTO the same BO (no copy),
 * followed by a kernel-owned semaphore-release entry that we poll with a bounded wait.  The first
 * segment whose release never arrives is the culprit.  Real hardware only; nothing runs in QEMU.
 *
 * Fence memory: the boot hw_fence test maps nv_fence_pa at GPU VA 0x0F000000 in the shared client
 * PDB (pd3) that every channel's inst block joins, so all channels can write it.  The semaphore lives
 * at +0x100 of that page (the boot test owns +0x0).  The fence pushbuffers live in a small kernel page
 * mapped at 0x0DF11000, next to the boot pushbuffer (0x0DF10000) and below the per-channel GPFIFO
 * range (0x0E000000+), i.e. outside the 0x40000000+ user VA allocator.
 * The release uses the host NVC46F SEMAPHORE methods (verified on Tulpar by hw_fence) with WFI ENABLED
 * (no RELEASE_WFI_DIS), so it only fires once the engine has drained the preceding segment.
 * ---------------------------------------------------------------------------------------------- */
#define NV_BIS_PUSHES    48U
#define NV_BIS_MAXDW     8192U
#define NV_BIS_FENCE_CAP 1500U
#define NV_BIS_SEM_OFF   0x100U
#define NV_BIS_FENCE_GVA 0x0F000000ULL
#define NV_BIS_PB_GVA    0x0DF11000ULL
/* Bisect mode did its job (first draw was slow, not hung) and its 6 ms segment timeout drops the rest of a
 * slow push, which corrupts channel state.  Off for normal use. */
static const bool nv_bisect_enabled = false;

struct nv_bisect {
    bool     used, done, culprit;
    uint32_t chid, npush, pushes_ok, segs_ok;
    uint32_t c_push, c_seg, c_off, c_hdr, c_nd, c_get, c_put, c_pg, c_fe;
    uint32_t c_data[16];
    uint32_t p_n, p_off[3], p_hdr[3], p_d0[3]; /* last 3 completed segments, oldest first */
    /* shadow of the latest values written by the bisected pushes (all pushes, passing or not) */
    uint32_t sh_rt[9], sh_z[5], sh_zen, sh_rtctl, sh_clip[2];
    uint32_t sh_ce[8], sh_launch, sh_b708, sh_b70c[6];
    /* culprit-time snapshot: INTR, 0x108, 0x10c, CLASS_ERR, STATUS, TRAP_A, TRAP_D, FE_ESR, 0x409c18 */
    uint32_t c_regs[9];
    uint32_t c_rc_n, c_rc_w1, c_rc_xid, c_rc_chk; /* RC_EV events visible in the MSGQ at timeout */
};

/* One record per CLEAR_BUFFERS / CE launch seen by the bisect (static: survives channel free) */
struct nv_clrrec {
    bool used;
    uint8_t res; /* 0 ok, 1 HANG, 2 pending */
    uint32_t chid, push, off, val, w, h, fmt, tm, zfmt, ztm;
    uint64_t rtva, zva;
    struct nv_bodesc rtb, zb;
};
struct nv_cerec {
    bool used;
    uint8_t res;
    uint32_t chid, push, off, pin, pout, len, lines, launch, blk[3], b708;
    uint64_t in, out;
    struct nv_bodesc inb, outb;
};
#define NV_CLR_KEEP 16U
static struct nv_clrrec nv_clr[NV_CLR_KEEP];
static struct nv_cerec nv_cerecs[NV_CLR_KEEP];
static uint32_t nv_clr_total, nv_ce_total;
static int nv_pend_clr[4], nv_pend_ce[4];
static uint32_t nv_pend_nclr, nv_pend_nce;
/* Raw CPU view of up to two culprit pushes */
static uint32_t nv_craw[2][256];
static uint32_t nv_craw_n[2], nv_craw_tot[2], nv_craw_chid[2], nv_craw_push[2];
static uint32_t nv_craw_cnt;
static struct nv_bisect nv_bis[NV_MAX_CHANNELS];
static struct nv_bisect nv_bis_hist[8];
static uint32_t nv_bis_nhist;
static bool nv_ch_stalled[NV_MAX_CHANNELS];
static uint64_t nv_bis_pb_pa;
static uint32_t *nv_bis_pb_va;
static uint32_t nv_bis_fences, nv_bis_payload = 0xB15E0000U;
static volatile int nv_bis_busy;
static uint32_t nv_bis_buf[NV_BIS_MAXDW];

/* Full 3D-state shadow (subchannel 0, methods 0x0000..0x3FFC) per bisected channel slot (slots 0..15),
 * plus a one-time copy taken at the first culprit, its address candidates and the GR ctx buffer list */
#define NV_ST3D_SLOTS 16U
#define NV_ADDR_MAX   40U
static struct nv_st3d nv_st3d_tab[NV_ST3D_SLOTS];
static struct nv_st3d nv_st3d_cul;
static bool nv_cst_set;
static uint32_t nv_cst_chid, nv_cst_hch;
static struct { uint32_t m, v; uint8_t found; struct nv_bodesc d; } nv_addr[NV_ADDR_MAX];
static uint32_t nv_addr_n;

struct nv_grctx_rec {
    uint32_t h_ch;
    uint8_t  n, golden;
    struct { uint16_t id; uint8_t nonmapped; uint64_t va; uint32_t size; } e[12];
};
static struct nv_grctx_rec nv_grctx[8];
static uint32_t nv_grctx_n;

/* Extended wait record (once per boot) */
#define NV_BX_MS 400U
struct nv_bisx {
    bool     used;
    uint8_t  state; /* 0 none, 1 slow (fence arrived), 2 PGRAPH intr, 3 RC event, 4 stuck */
    uint32_t chid, t_ms, regs[8], rc_w1, rc_xid, rc_slot, st_rep[3];
};
static struct nv_bisx nv_bx;

/* Fermi-and-later PGRAPH rejects a pitch-linear colour target (RT0 tile_mode flag 0x1000) while a zeta
 * target is enabled: CLEAR_BUFFERS with the depth bit raises DATA_ERROR (class error 0x12
 * RT_LINEAR_WITH_ZETA, seen as 0x3 INVALID_OPERATION on Tulpar) and the channel hangs with XID 69.
 * Mesa's window-system framebuffer is linear because the Monis compositor only advertises
 * DRM_FORMAT_MOD_LINEAR.  That buffer never needs depth (Minecraft renders the world in its own tiled
 * FBO), so while RT0 is linear we rewrite ZETA_ENABLE to 0 and strip depth/stencil bits from
 * CLEAR_BUFFERS.  Only Mesa channel pushes via GEM_PUSHBUF are touched, never the boot channel. */
static const bool nv_linear_rt_zeta_workaround = true;
static struct nv_zp_state nv_zp[NV_MAX_CHANNELS];
static uint32_t nv_zp_zeta_off, nv_zp_clear_masked, nv_zp_linear_seen, nv_zp_last_gp, nv_zp_oversize;
#define NV_ZP_MAXDW 32768U
static uint32_t nv_zp_buf[NV_ZP_MAXDW];
static volatile int nv_zp_busy;

static void nv_bis_open(uint32_t slot, uint32_t chid)
{
    if (slot < NV_MAX_CHANNELS) memset(&nv_zp[slot], 0, sizeof(nv_zp[slot]));
    if (slot >= NV_MAX_CHANNELS) return;
    if (nv_bis[slot].used && nv_bis[slot].npush)
        nv_bis_hist[nv_bis_nhist++ % 8U] = nv_bis[slot];
    memset(&nv_bis[slot], 0, sizeof(nv_bis[slot]));
    if (slot < NV_ST3D_SLOTS) memset(&nv_st3d_tab[slot], 0, sizeof(nv_st3d_tab[slot]));
    nv_bis[slot].used = true;
    nv_bis[slot].chid = chid;
    nv_ch_stalled[slot] = false;
}

static uint32_t nv_gp_get_live(struct nv_channel *ch)
{
    uint32_t g = 0;
    nv_pramin_read(ch->userd_vram_off + 0x88U, &g, 4U);
    nv_ch_gget[ch - nv_channels] = g;
    return g % ch->gpfifo_entries;
}

/* Publish GP_PUT and ring the doorbell exactly like the normal path */
static void nv_gp_kick(struct nv_channel *ch)
{
    uint32_t gput = ch->gpfifo_put;
    nv_pramin_write(ch->userd_vram_off + 0x8CU, &gput, 4U);
    (void)nv_rd32(NV_PBUS_BAR0_WINDOW);
    nv_last_gp_put = ch->gpfifo_put;
    __asm__ volatile("sfence" ::: "memory");
    nv_wr32(nv_gen >= NV_GEN_AMPERE ? 0xB90090U : NV_USERMODE_NOTIFY_CHANNEL, ch->work_submit_token);
}

static void nv_gp_put_entry(struct nv_channel *ch, uint64_t ent)
{
    volatile uint64_t *gp = (volatile uint64_t *)P2V(ch->gpfifo_vram_off);
    uint32_t put = ch->gpfifo_put % ch->gpfifo_entries;
    gp[put] = ent;
    __asm__ volatile("clflush (%0)" :: "r"((void *)&gp[put]) : "memory");
    ch->gpfifo_put = (put + 1U) % ch->gpfifo_entries;
}

/* Bounded (<= 5 ms) wait until the ring has `need` free entries; false if it never does */
static bool nv_gp_room(struct nv_channel *ch, uint32_t need)
{
    uint32_t n = ch->gpfifo_entries;
    for (uint32_t t = 0; t < 5U; t++) {
        uint32_t get = nv_gp_get_live(ch);
        uint32_t used = (ch->gpfifo_put % n + n - get) % n;
        if (n - 1U - used >= need) return true;
        nv_delay_ms(1);
    }
    return false;
}

/* GPFIFO overflow fix (normal path): only when the ring is really full, publish what is queued and
 * wait a bounded time for GP_GET to move.  If it does not move the channel is halted: remember that
 * and never wait on it again, so a dead channel cannot slow the desktop. */
static void nv_gp_wait_ring(struct nv_channel *ch)
{
    uint32_t slot = (uint32_t)(ch - nv_channels);
    uint32_t n = ch->gpfifo_entries;
    if (slot >= NV_MAX_CHANNELS || nv_ch_stalled[slot] || nv_sim_mode || !nv_bar0 ||
        !nv_rm_objects_ready || !ch->userd_vram_off || !n)
        return;
    uint32_t get = nv_gp_get_live(ch);
    if ((ch->gpfifo_put % n + 1U) % n != get)
        return; /* not full */
    nv_gp_ovf++;
    nv_gp_kick(ch); /* entries queued in this ioctl are not published yet, GP_GET cannot move before this */
    for (uint32_t t = 0; t < 3U; t++) {
        nv_delay_ms(1);
        uint32_t g2 = nv_gp_get_live(ch);
        if ((ch->gpfifo_put % n + 1U) % n != g2)
            return; /* room again */
        if (g2 == get) { /* no progress in 1 ms: treat as halted */
            nv_ch_stalled[slot] = true;
            return;
        }
        get = g2;
    }
}

/* ---------------------------------------------------------------------------------------------
 * Per-channel completion fence (real hardware only).  Every GEM_PUSHBUF ends with a host NVC46F
 * semaphore release (WFI enabled, so it fires only after the engine drained the submission) of a
 * per-channel sequence number into the shared fence page (GPU VA 0x0F000000 + NV_PF_SEM_OFF + slot*4).
 * BOs remember the seq of the last submission that referenced them, so CPU_PREP and Wayland
 * presentation wait for exactly that work instead of guessing from PGRAPH idle.
 * Fence pushbuffers: one 4 KiB page per channel slot at NV_PF_PB_GVA + slot*0x1000, 32 x 128-byte slots
 * (above the bisect page 0x0DF11000, below the per-channel GPFIFOs at 0x0E000000).
 * ---------------------------------------------------------------------------------------------- */
static bool nv_vmm_map_4k(uint64_t gpu_va, uint64_t phys_addr, bool is_sysmem);
static void nv_vmm_flush_tlb(void);
#define NV_PF_SEM_OFF 0x800U
#define NV_PF_PB_GVA  0x0DF20000ULL
static uint64_t nv_pf_pb_pa[NV_MAX_CHANNELS];
static uint32_t nv_pf_seq[NV_MAX_CHANNELS];      /* last emitted seq per slot */
static bool     nv_pf_dead[NV_MAX_CHANNELS];     /* missed a deadline; skip waits until the fence moves */
static uint32_t nv_pf_dead_val[NV_MAX_CHANNELS];
extern uint64_t pit_lost_ticks;
static uint32_t nv_pf_emits, nv_pf_skips, nv_pf_waits, nv_pf_timeouts, nv_pf_max_ms;
static uint32_t nv_pf_prep_waits, nv_pf_prep_busy, nv_pf_present_waits, nv_pf_present_to;
static uint32_t nv_pf_last_present[NV_MAX_CHANNELS]; /* last fence seq of a submit that drew into a Wayland swapchain BO */
static bool     nv_dmabuf_sync_seen;   /* the compositor does DMA_BUF_IOCTL_SYNC: submits need not wait */
static uint32_t nv_pf_syncs, nv_pf_sync_waits, nv_pf_sync_to;
static uint64_t nv_pf_wait_us;

static inline uint32_t nv_pf_done(uint32_t slot)
{
    volatile uint32_t *sem = nv_fence_va + NV_PF_SEM_OFF / 4U + slot;
    __asm__ volatile("clflush (%0)" :: "r"((void *)sem) : "memory");
    __asm__ volatile("lfence" ::: "memory");
    return *sem;
}

static inline bool nv_pf_reached(uint32_t slot, uint32_t seq)
{
    return (int32_t)(nv_pf_done(slot) - seq) >= 0;
}

/* Bounded wait (short spin, then 1 ms sleeps, TSC-timed) for slot to reach seq */
static bool nv_pf_wait(uint32_t slot, uint32_t seq, uint32_t max_ms)
{
    if (slot >= NV_MAX_CHANNELS || !seq || !nv_fence_va || nv_sim_mode)
        return true;
    if (nv_pf_reached(slot, seq))
        return true;
    if (nv_pf_dead[slot]) {
        if (nv_pf_done(slot) == nv_pf_dead_val[slot])
            return false;
        nv_pf_dead[slot] = false; /* it moved again: the channel is alive */
    }
    nv_pf_waits++;
    uint64_t hz = cpu.tsc_mhz ? (uint64_t)cpu.tsc_mhz * 1000ULL : 2000000ULL; /* TSC ticks per ms */
    uint64_t t0 = rdtsc();
    for (;;) {
        uint64_t dt = rdtsc() - t0;
        uint32_t ms = (uint32_t)(dt / hz);
        if (nv_pf_reached(slot, seq)) {
            if (ms > nv_pf_max_ms) nv_pf_max_ms = ms;
            nv_pf_wait_us += (dt * 1000ULL) / hz;
            return true;
        }
        if (ms >= max_ms)
            break;
        if (dt < hz / 2U) { __asm__ volatile("pause"); continue; } /* first 0.5 ms: spin */
        nv_delay_ms(1);
    }
    nv_pf_timeouts++;
    nv_pf_dead[slot] = true;
    nv_pf_dead_val[slot] = nv_pf_done(slot);
    return false;
}

/* Queue the completion fence for everything queued so far on ch (caller publishes GP_PUT).  Returns the
 * seq, or 0 when no fence could be queued.  flush: the submission draws into a buffer the CPU reads next
 * (Wayland PRIME swapchain), so before the release: host WFI, L2 FLUSH_DIRTY (GPU L2 may still hold the
 * frame's sysmem writes), SYS_MEMBAR.  Method values from NVIDIA clc46f.h (535.113.01). */
static uint32_t nv_pf_flushes;
static uint32_t nv_pf_emit(struct nv_channel *ch, bool flush)
{
    uint32_t slot = (uint32_t)(ch - nv_channels);
    if (slot >= NV_MAX_CHANNELS || !nv_pf_pb_pa[slot] || !nv_fence_va || nv_sim_mode || !nv_bar0 ||
        !ch->gpfifo_entries || !ch->userd_vram_off)
        return 0;
    uint32_t seq = nv_pf_seq[slot] + 1U;
    if (seq == 0U) seq = 1U;
    /* the pushbuffer slot is reused every 32 fences: its previous fence must have executed */
    if (seq > 32U && !nv_pf_reached(slot, seq - 32U) && !nv_pf_wait(slot, seq - 32U, 20U)) {
        nv_pf_skips++;
        return 0;
    }
    nv_gp_wait_ring(ch);
    uint32_t n = ch->gpfifo_entries;
    uint32_t used = (ch->gpfifo_put % n + n - nv_gp_get_live(ch)) % n;
    if (n - 1U - used < 1U) {
        nv_pf_skips++;
        return 0;
    }
    uint64_t sva = NV_BIS_FENCE_GVA + NV_PF_SEM_OFF + (uint64_t)slot * 4U;
    uint32_t *fp = (uint32_t *)P2V(nv_pf_pb_pa[slot]) + (seq & 31U) * 32U;
    uint32_t k = 0;
    if (flush) {
        fp[k++] = 0x2001001EU; fp[k++] = 1U;          /* NVC46F_WFI, SCOPE_ALL */
        fp[k++] = 0x2004000AU;                        /* NVC46F_MEM_OP_A..D */
        fp[k++] = 0U; fp[k++] = 0U; fp[k++] = 0U;
        fp[k++] = 0x10U << 27;                        /* MEM_OP_D OPERATION_L2_FLUSH_DIRTY */
        fp[k++] = 0x2004000AU;
        fp[k++] = 0U; fp[k++] = 0U; fp[k++] = 0U;     /* MEM_OP_C MEMBAR_TYPE_SYS_MEMBAR */
        fp[k++] = 0x05U << 27;                        /* MEM_OP_D OPERATION_MEMBAR */
        nv_pf_flushes++;
    }
    fp[k++] = 0x20040004U; /* NVC46F_SEMAPHOREA..D */
    fp[k++] = (uint32_t)(sva >> 32);
    fp[k++] = (uint32_t)(sva & 0xFFFFFFFFU);
    fp[k++] = seq;
    fp[k++] = 0x01000002U; /* OPERATION_RELEASE | RELEASE_SIZE_4BYTE, WFI enabled */
    __asm__ volatile("clflush (%0)" :: "r"((void *)fp) : "memory");
    __asm__ volatile("clflush (%0)" :: "r"((void *)(fp + 16)) : "memory");
    __asm__ volatile("sfence" ::: "memory");
    nv_gp_put_entry(ch, ((NV_PF_PB_GVA + (uint64_t)slot * 0x1000ULL + (uint64_t)(seq & 31U) * 128ULL) & ~3ULL) |
                        ((uint64_t)k << 42));
    nv_pf_seq[slot] = seq;
    nv_pf_emits++;
    return seq;
}

/* Channel slot (re)allocated: map its fence pushbuffer page once, treat everything before as complete */
static void nv_pf_open(uint32_t slot)
{
    if (slot >= NV_MAX_CHANNELS || nv_sim_mode || !nv_vmm_pd3_pa || !nv_fence_va)
        return;
    if (!nv_pf_pb_pa[slot]) {
        uint64_t pa = pmm_alloc_zero();
        if (!pa) return;
        if (!nv_vmm_map_4k(NV_PF_PB_GVA + (uint64_t)slot * 0x1000ULL, pa, true)) { pmm_free(pa); return; }
        nv_vmm_flush_tlb();
        nv_pf_pb_pa[slot] = pa;
    }
    volatile uint32_t *sem = nv_fence_va + NV_PF_SEM_OFF / 4U + slot;
    *sem = nv_pf_seq[slot];
    __asm__ volatile("clflush (%0)" :: "r"((void *)sem) : "memory");
    __asm__ volatile("sfence" ::: "memory");
    nv_pf_dead[slot] = false;
    nv_pf_last_present[slot] = 0;
}

static bool nv_bis_wait_sem(uint32_t payload)
{
    volatile uint32_t *sem = nv_fence_va + NV_BIS_SEM_OFF / 4U;
    uint64_t hz = cpu.tsc_mhz ? (uint64_t)cpu.tsc_mhz * 1000ULL : 2000000ULL; /* TSC ticks per ms */
    for (uint32_t ms = 0; ms < 5U; ms++) {
        uint64_t t0 = rdtsc();
        do {
            __asm__ volatile("clflush (%0)" :: "r"((void *)sem) : "memory");
            __asm__ volatile("lfence" ::: "memory");
            if (*sem == payload) return true;
            __asm__ volatile("pause");
        } while (rdtsc() - t0 < hz / 4U);
        nv_delay_ms(1);
    }
    __asm__ volatile("clflush (%0)" :: "r"((void *)sem) : "memory");
    __asm__ volatile("lfence" ::: "memory");
    return *sem == payload;
}

/* Apply one method write (subchannel, byte address, value) to the shadow; create CLR / CE records */
static void nv_bis_shadow_wr(struct nv_bisect *b, uint32_t push, uint32_t off, uint32_t sc, uint32_t a, uint32_t v)
{
    a &= ~3U;
    if (sc == 4U) {
        if (a >= 0x400U && a <= 0x41CU) b->sh_ce[(a - 0x400U) >> 2] = v;
        else if (a == 0x708U) b->sh_b708 = v;
        else if (a >= 0x70CU && a <= 0x720U) b->sh_b70c[(a - 0x70CU) >> 2] = v;
        else if (a == 0x300U) {
            b->sh_launch = v;
            if (nv_pend_nce < 4U) {
                uint32_t slot = nv_ce_total < NV_CLR_KEEP ? nv_ce_total : NV_CLR_KEEP - 1U;
                struct nv_cerec *c = &nv_cerecs[slot];
                memset(c, 0, sizeof(*c));
                c->used = true; c->res = 2U;
                c->chid = b->chid; c->push = push; c->off = off;
                c->in = ((uint64_t)b->sh_ce[0] << 32) | b->sh_ce[1];
                c->out = ((uint64_t)b->sh_ce[2] << 32) | b->sh_ce[3];
                c->pin = b->sh_ce[4]; c->pout = b->sh_ce[5];
                c->len = b->sh_ce[6]; c->lines = b->sh_ce[7];
                c->launch = v;
                c->blk[0] = b->sh_b70c[0]; c->blk[1] = b->sh_b70c[1]; c->blk[2] = b->sh_b70c[2];
                c->b708 = b->sh_b708;
                nv_ce_total++;
                nv_pend_ce[nv_pend_nce++] = (int)slot;
            }
        }
        return;
    }
    if (sc != 0U) return;
    if (a >= 0x800U && a <= 0x820U) b->sh_rt[(a - 0x800U) >> 2] = v;
    else if (a >= 0xFE0U && a <= 0xFF0U) b->sh_z[(a - 0xFE0U) >> 2] = v;
    else if (a == 0xFF4U) b->sh_clip[0] = v;
    else if (a == 0xFF8U) b->sh_clip[1] = v;
    else if (a == 0x121CU) b->sh_rtctl = v;
    else if (a == 0x1538U) b->sh_zen = v;
    else if (a == 0x19D0U && nv_pend_nclr < 4U) {
        uint32_t slot = nv_clr_total < NV_CLR_KEEP ? nv_clr_total : NV_CLR_KEEP - 1U;
        struct nv_clrrec *c = &nv_clr[slot];
        memset(c, 0, sizeof(*c));
        c->used = true; c->res = 2U;
        c->chid = b->chid; c->push = push; c->off = off; c->val = v;
        c->rtva = ((uint64_t)b->sh_rt[0] << 32) | b->sh_rt[1];
        c->w = b->sh_rt[2]; c->h = b->sh_rt[3]; c->fmt = b->sh_rt[4]; c->tm = b->sh_rt[5];
        c->zva = ((uint64_t)b->sh_z[0] << 32) | b->sh_z[1];
        c->zfmt = b->sh_z[2]; c->ztm = b->sh_z[3];
        nv_clr_total++;
        nv_pend_clr[nv_pend_nclr++] = (int)slot;
    }
}

/* Walk one segment (a single method header plus its data); d points at the header, sl dwords valid */
static void nv_bis_shadow_seg(struct nv_bisect *b, const uint32_t *d, uint32_t sl, uint32_t push, uint32_t off)
{
    uint32_t w = d[0], op = w >> 29, cnt = (w >> 16) & 0x1FFFU, sc = (w >> 13) & 7U, m = (w & 0xFFFU) << 2;
    nv_pend_nclr = 0;
    nv_pend_nce = 0;
    if (op == 4U) {
        nv_bis_shadow_wr(b, push, off, sc, m, cnt); /* IMMD: 13-bit data lives in the count field */
    } else if (op == 1U || op == 3U || op == 5U) {
        for (uint32_t k = 0; k < cnt && 1U + k < sl; k++) {
            uint32_t a = (op == 1U) ? m + 4U * k : (op == 5U ? m + (k ? 4U : 0U) : m);
            nv_bis_shadow_wr(b, push, off + 1U + k, sc, a, d[1U + k]);
        }
    }
}

/* After the fence wait: resolve BO lookups for the records created by this segment and set their result */
static void nv_bis_finalize(uint8_t res)
{
    for (uint32_t q = 0; q < nv_pend_nclr && q < 4U; q++) {
        struct nv_clrrec *c = &nv_clr[nv_pend_clr[q] % NV_CLR_KEEP];
        c->res = res;
        nv_bo_describe(c->rtva, &c->rtb);
        nv_bo_describe(c->zva, &c->zb);
    }
    for (uint32_t q = 0; q < nv_pend_nce && q < 4U; q++) {
        struct nv_cerec *c = &nv_cerecs[nv_pend_ce[q] % NV_CLR_KEEP];
        c->res = res;
        nv_bo_describe(c->in, &c->inb);
        nv_bo_describe(c->out, &c->outb);
    }
    nv_pend_nclr = 0;
    nv_pend_nce = 0;
}

/* Read-only look at the last 10 MSGQ slots (does not consume anything): count RC events.
 * Returns the slot index of the newest RC event, or 0xFFFFFFFF if none / no queue. */
static uint32_t nv_msgq_rc_probe(uint32_t *n_out, uint32_t *w1_out, uint32_t *xid_out)
{
    uint32_t last = 0xFFFFFFFFU, n = 0, w1 = 0, xid = 0;
    if (nv_msgq_va) {
        const uint32_t *mw = (const uint32_t *)nv_msgq_va;
        uint32_t mwp = mw[4] % (GSP_QUEUE_PAGES - 1U);
        uint32_t start_s = (mwp > 10U) ? (mwp - 10U) : 0U;
        for (uint32_t s = start_s; s < mwp; s++) {
            const uint32_t *ms = (const uint32_t *)(nv_msgq_va + (1U + s) * GSP_PAGE_SIZE);
            if (ms[13] == GSP_MSG_HDR_MAGIC && ms[15] == 0x1004U) {
                n++;
                w1 = ms[21];
                xid = ms[22];
                last = s;
            }
        }
    }
    *n_out = n; *w1_out = w1; *xid_out = xid;
    return last;
}

static void nv_bis_rc_scan(struct nv_bisect *b)
{
    b->c_rc_chk = 0;
    b->c_rc_n = b->c_rc_w1 = b->c_rc_xid = 0;
    if (!nv_msgq_va) return;
    b->c_rc_chk = 1;
    (void)nv_msgq_rc_probe(&b->c_rc_n, &b->c_rc_w1, &b->c_rc_xid);
}

static const uint32_t nv_bx_regs[8] = { 0x400100U, 0x400108U, 0x40010CU, 0x400110U,
                                        0x400700U, 0x400704U, 0x400708U, 0x404000U };

static void nv_bx_snap(uint32_t t_ms)
{
    nv_bx.t_ms = t_ms;
    for (uint32_t r = 0; r < 8U; r++) nv_bx.regs[r] = nv_rd32(nv_bx_regs[r]);
}

/* Bounded (~400 ms + 3 x 5 ms stuck probes, 1 ms steps, TSC-timed so a slow sleep cannot extend it) extra
 * wait after the first segment-fence timeout.  Once per boot.  Returns true only if the fence arrived. */
static bool nv_bis_ext_wait(struct nv_bisect *b, uint32_t payload)
{
    volatile uint32_t *sem = nv_fence_va + NV_BIS_SEM_OFF / 4U;
    uint64_t hz = cpu.tsc_mhz ? (uint64_t)cpu.tsc_mhz * 1000ULL : 2000000ULL; /* ticks per ms */
    uint32_t bn, bw1, bxid;
    uint32_t base_slot = nv_msgq_rc_probe(&bn, &bw1, &bxid);
    nv_bx.chid = b->chid;
    uint64_t t0 = rdtsc();
    for (;;) {
        uint32_t t_ms = (uint32_t)((rdtsc() - t0) / hz);
        __asm__ volatile("clflush (%0)" :: "r"((void *)sem) : "memory");
        __asm__ volatile("lfence" ::: "memory");
        if (*sem == payload) { nv_bx.state = 1; nv_bx.t_ms = t_ms; return true; }
        if (nv_rd32(0x400100U) != 0U) { nv_bx_snap(t_ms); nv_bx.state = 2; return false; }
        uint32_t n, w1, xid;
        uint32_t slot = nv_msgq_rc_probe(&n, &w1, &xid);
        if (slot != 0xFFFFFFFFU && slot != base_slot) {
            nv_bx_snap(t_ms);
            nv_bx.rc_slot = slot; nv_bx.rc_w1 = w1; nv_bx.rc_xid = xid;
            nv_bx.state = 3;
            return false;
        }
        if (t_ms >= NV_BX_MS) {
            nv_bx_snap(t_ms);
            for (uint32_t k = 0; k < 3U; k++) {
                nv_delay_ms(5);
                nv_bx.st_rep[k] = nv_rd32(0x400700U);
            }
            nv_bx.state = 4;
            return false;
        }
        nv_delay_ms(1);
    }
}

/* One-time capture at the first culprit: copy the 3D shadow, resolve up to 40 candidate user GPU
 * addresses (values 0x40000000..0x7FFFFFFF) against the BO table */
static void nv_cst_capture(uint32_t slot, const struct nv_channel *ch)
{
    if (nv_cst_set || slot >= NV_ST3D_SLOTS) return;
    nv_cst_set = true;
    nv_cst_chid = ch->id;
    nv_cst_hch = ch->h_channel;
    memcpy(&nv_st3d_cul, &nv_st3d_tab[slot], sizeof(nv_st3d_cul));
    nv_addr_n = 0;
    for (uint32_t i = 0; i < NV_ST3D_WORDS && nv_addr_n < NV_ADDR_MAX; i++) {
        if (!(nv_st3d_cul.bm[i >> 5] & (1U << (i & 31U)))) continue;
        uint32_t v = nv_st3d_cul.v[i];
        if (v < 0x40000000U || v > 0x7FFFFFFFU) continue;
        bool dup = false;
        for (uint32_t k = 0; k < nv_addr_n; k++) if (nv_addr[k].v == v) { dup = true; break; }
        if (dup) continue;
        uint32_t q = nv_addr_n++;
        nv_addr[q].m = i << 2;
        nv_addr[q].v = v;
        nv_bo_describe(v, &nv_addr[q].d);
        nv_addr[q].found = nv_addr[q].d.found ? 1U : 0U;
        if (!nv_addr[q].d.found) {
            struct nv_bodesc r;
            nv_bo_describe((uint64_t)(v & ~0xFFFU), &r);
            if (r.found) { nv_addr[q].d = r; nv_addr[q].found = 2U; }
        }
    }
}

/* Returns the number of dwords of this push entry that were handled here (submitted + fenced, or
 * abandoned after a culprit).  The caller submits any remainder through the normal path. */
static uint32_t nv_bisect_push(struct nv_channel *ch, const struct nv_bo *bo, uint64_t off, uint64_t gva,
                               uint64_t len_dw, uint32_t *pidx_out)
{
    uint32_t slot = (uint32_t)(ch - nv_channels);
    *pidx_out = 0;
    if (!nv_bisect_enabled || slot >= NV_MAX_CHANNELS || nv_sim_mode || !nv_bar0 || !nv_rm_objects_ready ||
        !nv_fence_va || !nv_bis_pb_va || !ch->userd_vram_off || !ch->gpfifo_entries)
        return 0;
    struct nv_bisect *b = &nv_bis[slot];
    if (!b->used || b->done || b->culprit)
        return 0;
    uint32_t pidx = b->npush++;
    *pidx_out = pidx;
    if (pidx >= NV_BIS_PUSHES) { b->done = true; return 0; }
    if (!bo || !gva || len_dw == 0 || len_dw > NV_BIS_MAXDW || off + len_dw * 4U > bo->size)
        return 0;
    if (__sync_lock_test_and_set(&nv_bis_busy, 1))
        return 0;
    uint32_t n = (uint32_t)len_dw, i = 0, seg = 0, consumed = 0;
    if (drm_gem_copy_out_off(bo->handle, off, nv_bis_buf, (size_t)n * 4U) != 0) {
        __sync_lock_release(&nv_bis_busy);
        return 0;
    }
    bool abandoned = false;
    while (i < n) {
        uint32_t w = nv_bis_buf[i], op = w >> 29, cnt = (w >> 16) & 0x1FFFU, sl;
        if (op == 1U || op == 3U || op == 5U) sl = 1U + cnt;
        else if (op == 4U) sl = 1U;
        else sl = n - i; /* END_PB_SEGMENT / unknown: rest goes out as one unsplit segment */
        if (sl > n - i) sl = n - i;
        if (nv_bis_fences >= NV_BIS_FENCE_CAP) { b->done = true; break; }
        if (!nv_gp_room(ch, 2U)) { b->done = true; break; }
        nv_gp_put_entry(ch, ((gva + 4ULL * i) & ~3ULL) | ((uint64_t)(sl & 0x1FFFFFU) << 42));
        uint32_t payload = ++nv_bis_payload;
        uint32_t *fp = nv_bis_pb_va + (payload & 63U) * 16U; /* 64-byte slot per fence */
        fp[0] = 0x20040004U; /* NVC46F_SEMAPHOREA..D */
        fp[1] = (uint32_t)((NV_BIS_FENCE_GVA + NV_BIS_SEM_OFF) >> 32);
        fp[2] = (uint32_t)((NV_BIS_FENCE_GVA + NV_BIS_SEM_OFF) & 0xFFFFFFFFU);
        fp[3] = payload;
        fp[4] = 0x01000002U; /* OPERATION_RELEASE | RELEASE_SIZE_4BYTE, WFI enabled */
        __asm__ volatile("clflush (%0)" :: "r"((void *)fp) : "memory");
        nv_gp_put_entry(ch, ((NV_BIS_PB_GVA + (uint64_t)(payload & 63U) * 64ULL) & ~3ULL) | (5ULL << 42));
        nv_gp_kick(ch);
        nv_bis_fences++;
        nv_bis_shadow_seg(b, &nv_bis_buf[i], sl, pidx, i); /* CPU-only, overlaps with the GPU running the segment */
        if (slot < NV_ST3D_SLOTS) nv_st3d_seg(&nv_st3d_tab[slot], 0U, &nv_bis_buf[i], sl);
        bool sem_ok = nv_bis_wait_sem(payload);
        bool ext_tried = false;
        if (!sem_ok && !nv_bx.used) {
            /* first timeout of the boot: take the usual snapshot now (the GSP may clear trap regs later),
             * then keep polling, bounded */
            static const uint32_t regs0[9] = { 0x400100U, 0x400108U, 0x40010CU, 0x400110U, 0x400700U,
                                               0x400704U, 0x400708U, 0x404000U, 0x409C18U };
            nv_bx.used = true;
            ext_tried = true;
            for (uint32_t r = 0; r < 9U; r++) b->c_regs[r] = nv_rd32(regs0[r]);
            nv_bis_rc_scan(b);
            sem_ok = nv_bis_ext_wait(b, payload);
        }
        if (!sem_ok) {
            b->culprit = true;
            b->done = true;
            if (nv_craw_cnt < 2U) {
                uint32_t ci = nv_craw_cnt++;
                uint32_t cn = n > 256U ? 256U : n;
                for (uint32_t d = 0; d < cn; d++) nv_craw[ci][d] = nv_bis_buf[d];
                nv_craw_n[ci] = cn; nv_craw_tot[ci] = n; nv_craw_chid[ci] = b->chid; nv_craw_push[ci] = pidx;
            }
            {
                static const uint32_t regs[9] = { 0x400100U, 0x400108U, 0x40010CU, 0x400110U, 0x400700U,
                                                  0x400704U, 0x400708U, 0x404000U, 0x409C18U };
                if (!ext_tried) {
                    for (uint32_t r = 0; r < 9U; r++) b->c_regs[r] = nv_rd32(regs[r]);
                    nv_bis_rc_scan(b);
                }
                nv_bis_finalize(1U);
            }
            b->c_push = pidx; b->c_seg = seg; b->c_off = i; b->c_hdr = w;
            b->c_nd = (op == 4U) ? 0U : (sl - 1U > 16U ? 16U : sl - 1U);
            for (uint32_t d = 0; d < b->c_nd; d++) b->c_data[d] = nv_bis_buf[i + 1U + d];
            b->c_get = nv_gp_get_live(ch);
            b->c_put = ch->gpfifo_put;
            b->c_pg = nv_rd32(0x400700U);
            b->c_fe = nv_rd32(0x404000U);
            nv_cst_capture(slot, ch);
            abandoned = true;
            break;
        }
        nv_bis_finalize(0U);
        b->segs_ok++;
        b->p_off[0] = b->p_off[1]; b->p_hdr[0] = b->p_hdr[1]; b->p_d0[0] = b->p_d0[1];
        b->p_off[1] = b->p_off[2]; b->p_hdr[1] = b->p_hdr[2]; b->p_d0[1] = b->p_d0[2];
        b->p_off[2] = i; b->p_hdr[2] = w; b->p_d0[2] = (sl > 1U && op != 4U) ? nv_bis_buf[i + 1U] : 0U;
        if (b->p_n < 3U) b->p_n++;
        i += sl;
        seg++;
    }
    if (abandoned) consumed = n;      /* channel is dead; submit nothing further from this push */
    else consumed = i;
    if (!abandoned && i >= n) b->pushes_ok++;
    __sync_lock_release(&nv_bis_busy);
    return consumed;
}

static const char *nv_clserr_name(uint32_t v)
{
    switch (v & 0xFFFFU) {
    case 0x03: return "INVALID_OPERATION";
    case 0x04: return "INVALID_VALUE";
    case 0x05: return "INVALID_ENUM";
    case 0x08: return "INVALID_OBJECT";
    case 0x09: return "READ_ONLY_OBJECT";
    case 0x0a: return "SUPERVISOR_OBJECT";
    case 0x0b: return "INVALID_ADDRESS_ALIGNMENT";
    case 0x0c: return "INVALID_BITFIELD";
    case 0x0d: return "BEGIN_END_ACTIVE";
    case 0x10: return "RT_DOUBLE_BIND";
    case 0x11: return "RT_TYPES_MISMATCH";
    case 0x12: return "RT_LINEAR_WITH_ZETA";
    case 0x16: return "ZETA_FORMAT_CSAA_MISMATCH";
    case 0x17: return "RT_LINEAR_WITH_MSAA";
    case 0x1a: return "RT_INVALID_ALIGNMENT";
    case 0x21: return "Z_OUT_OF_BOUNDS";
    case 0x23: return "XY_OUT_OF_BOUNDS";
    default:   return "unknown";
    }
}

static size_t nv_bis_dump_one(char *out, size_t pos, size_t cap, const struct nv_bisect *b)
{
    if (!b->used || !b->npush || pos + 600 >= cap) return pos;
    if (!b->culprit) {
        return pos + (size_t)ksnprintf(out + pos, cap - pos,
            "BISECT : chan=%u pushes_ok=%u segs_ok=%u culprit=none (pushes_seen=%u done=%u)\n",
            b->chid, b->pushes_ok, b->segs_ok, b->npush, b->done ? 1U : 0U);
    }
    pos += (size_t)ksnprintf(out + pos, cap - pos,
        "BISECT : chan=%u culprit push=%u seg=%u off=%u hdr=%08x data=",
        b->chid, b->c_push, b->c_seg, b->c_off, b->c_hdr);
    for (uint32_t d = 0; d < b->c_nd && d < 16U; d++)
        pos += (size_t)ksnprintf(out + pos, cap - pos, "%s%x", d ? " " : "", b->c_data[d]);
    pos += (size_t)ksnprintf(out + pos, cap - pos, "  gp=%u/%u pgraph=%08x fe_esr=%08x segs_ok=%u\n",
                             b->c_get, b->c_put, b->c_pg, b->c_fe, b->segs_ok);
    if (pos + 460 < cap) {
        pos += (size_t)ksnprintf(out + pos, cap - pos,
            "BISECT_REG : chan=%u intr=%08x r108=%08x r10c=%08x clserr=%08x status=%08x trap_a=%08x "
            "trap_d=%08x fe_esr=%08x fecs18=%08x gp_get=%u gp_put=%u rc_chk=%u rc_events=%u rc_last_w1=%x rc_last_xid=%u clserr_name=%s\n",
            b->chid, b->c_regs[0], b->c_regs[1], b->c_regs[2], b->c_regs[3], b->c_regs[4], b->c_regs[5],
            b->c_regs[6], b->c_regs[7], b->c_regs[8], b->c_get, b->c_put,
            b->c_rc_chk, b->c_rc_n, b->c_rc_w1, b->c_rc_xid, nv_clserr_name(b->c_regs[3]));
    }
    for (uint32_t q = 3U - b->p_n; q < 3U; q++) {
        uint32_t h = b->p_hdr[q];
        pos += (size_t)ksnprintf(out + pos, cap - pos,
            "BISECT_PREV : chan=%u off=%u hdr=%08x sub=%u meth=%x cnt=%u d0=%x\n",
            b->chid, b->p_off[q], h, (h >> 13) & 7U, (h & 0xFFFU) << 2, (h >> 16) & 0x1FFFU, b->p_d0[q]);
    }
    return pos;
}

static size_t nv_bis_bo_line(char *out, size_t pos, size_t cap, const char *tag, const struct nv_bodesc *b)
{
    if (pos + 260 >= cap) return pos;
    return pos + (size_t)ksnprintf(out + pos, cap - pos,
        "  %s=%lx found=%u h=%u g=%u vram=%lx size=%lx bova=%lx tm=%x tf=%x kind=%x\n",
        tag, (unsigned long)b->va, b->found, b->handle, b->is_gart, (unsigned long)b->vram_off,
        (unsigned long)b->size, (unsigned long)b->bova, b->tile_mode, b->tile_flags, b->kind);
}

static size_t nv_bis_dump2(char *out, size_t pos, size_t cap)
{
    for (uint32_t i = 0; i < NV_CLR_KEEP && i < nv_clr_total; i++) {
        const struct nv_clrrec *c = &nv_clr[i];
        if (!c->used || pos + 420 >= cap) continue;
        pos += (size_t)ksnprintf(out + pos, cap - pos,
            "CLR : chan=%u push=%u off=%u val=%x rt0=%lx w=%u h=%u fmt=%x tm=%x z=%lx zfmt=%x ztm=%x res=%s\n",
            c->chid, c->push, c->off, c->val, (unsigned long)c->rtva, c->w, c->h, c->fmt, c->tm,
            (unsigned long)c->zva, c->zfmt, c->ztm, c->res == 0U ? "ok" : (c->res == 1U ? "HANG" : "pending"));
        pos = nv_bis_bo_line(out, pos, cap, "rt0", &c->rtb);
        pos = nv_bis_bo_line(out, pos, cap, "zeta", &c->zb);
    }
    if (pos + 80 < cap)
        pos += (size_t)ksnprintf(out + pos, cap - pos, "CLR_G : total=%u kept=%u (last slot rolls)\n", nv_clr_total, NV_CLR_KEEP);
    for (uint32_t i = 0; i < NV_CLR_KEEP && i < nv_ce_total; i++) {
        const struct nv_cerec *c = &nv_cerecs[i];
        if (!c->used || pos + 420 >= cap) continue;
        pos += (size_t)ksnprintf(out + pos, cap - pos,
            "CE : chan=%u push=%u off=%u in=%lx out=%lx pitch_in=%x pitch_out=%x len=%x lines=%x launch=%x "
            "b708=%x blk=%x %x %x res=%s\n",
            c->chid, c->push, c->off, (unsigned long)c->in, (unsigned long)c->out, c->pin, c->pout, c->len,
            c->lines, c->launch, c->b708, c->blk[0], c->blk[1], c->blk[2],
            c->res == 0U ? "ok" : (c->res == 1U ? "HANG" : "pending"));
        pos = nv_bis_bo_line(out, pos, cap, "in", &c->inb);
        pos = nv_bis_bo_line(out, pos, cap, "out", &c->outb);
    }
    if (pos + 80 < cap)
        pos += (size_t)ksnprintf(out + pos, cap - pos, "CE_G : total=%u kept=%u (last slot rolls)\n", nv_ce_total, NV_CLR_KEEP);
    for (uint32_t q = 0; q < nv_craw_cnt && q < 2U; q++) {
        if (pos + 160 >= cap) break;
        pos += (size_t)ksnprintf(out + pos, cap - pos, "PBRAWC_H : chan=%u push=%u n=%u stored=%u\n",
                                 nv_craw_chid[q], nv_craw_push[q], nv_craw_tot[q], nv_craw_n[q]);
        for (uint32_t o = 0; o < nv_craw_n[q] && pos + 200 < cap; o += 16U) {
            pos += (size_t)ksnprintf(out + pos, cap - pos, "PBRAWC :");
            for (uint32_t j = o; j < o + 16U && j < nv_craw_n[q]; j++)
                pos += (size_t)ksnprintf(out + pos, cap - pos, " %08x", nv_craw[q][j]);
            pos += (size_t)ksnprintf(out + pos, cap - pos, "\n");
        }
    }
    return pos;
}

static const char *nv_grctx_name(uint32_t id)
{
    switch (id) {
    case 0:  return "main";
    case 2:  return "patch";
    case 3:  return "bundle_cb";
    case 4:  return "pagepool";
    case 5:  return "attribute_cb";
    case 6:  return "rtv_cb";
    case 9:  return "fecs_event";
    case 10: return "priv_access_map";
    case 11: return "unrestricted_priv_access_map";
    default: return "unknown";
    }
}

/* Extended-wait result, 3D shadow table, candidate address lookups and GR ctx buffers */
static size_t nv_bis_dump3(char *out, size_t pos, size_t cap)
{
    if (nv_bx.used && nv_bx.state && pos + 700 < cap) {
        const uint32_t *r = nv_bx.regs;
        if (nv_bx.state == 1U) {
            pos += (size_t)ksnprintf(out + pos, cap - pos, "BISECT_SLOW : waited_ms=%u\n", nv_bx.t_ms);
        } else {
            if (nv_bx.state == 3U)
                pos += (size_t)ksnprintf(out + pos, cap - pos,
                    "BISECT_RC : chan=%u t_ms=%u slot=%u w1=%x xid=%u\n",
                    nv_bx.chid, nv_bx.t_ms, nv_bx.rc_slot, nv_bx.rc_w1, nv_bx.rc_xid);
            if (nv_bx.state == 4U)
                pos += (size_t)ksnprintf(out + pos, cap - pos,
                    "BISECT_STUCK : status=%08x t_ms=%u status_re=%08x %08x %08x (5 ms apart)\n",
                    r[4], nv_bx.t_ms, nv_bx.st_rep[0], nv_bx.st_rep[1], nv_bx.st_rep[2]);
            pos += (size_t)ksnprintf(out + pos, cap - pos,
                "BISECT_REG2 : t_ms=%u intr=%08x r108=%08x r10c=%08x clserr=%08x clserr_name=%s status=%08x "
                "trap_a=%08x trap_d=%08x fe_esr=%08x\n",
                nv_bx.t_ms, r[0], r[1], r[2], r[3], nv_clserr_name(r[3]), r[4], r[5], r[6], r[7]);
        }
    }
    if (!nv_cst_set)
        return pos;
    /* ST3D: 8 entries per line, ascending method order */
    uint32_t col = 0;
    for (uint32_t i = 0; i < NV_ST3D_WORDS; i++) {
        if (!(nv_st3d_cul.bm[i >> 5] & (1U << (i & 31U)))) continue;
        if (pos + 160 >= cap) break;
        if (col == 0U) pos += (size_t)ksnprintf(out + pos, cap - pos, "ST3D :");
        pos += (size_t)ksnprintf(out + pos, cap - pos, " %x=%x", i << 2, nv_st3d_cul.v[i]);
        if (++col == 8U) { pos += (size_t)ksnprintf(out + pos, cap - pos, "\n"); col = 0; }
    }
    if (col && pos + 4 < cap) pos += (size_t)ksnprintf(out + pos, cap - pos, "\n");
    for (uint32_t q = 0; q < nv_addr_n && q < NV_ADDR_MAX && pos + 260 < cap; q++) {
        const struct nv_bodesc *d = &nv_addr[q].d;
        pos += (size_t)ksnprintf(out + pos, cap - pos,
            "ADDR : %x=%x found=%u h=%u g=%u vram=%lx size=%lx bova=%lx tm=%x tf=%x kind=%x\n",
            nv_addr[q].m, nv_addr[q].v, nv_addr[q].found, d->handle, d->is_gart ? 1U : 0U,
            (unsigned long)d->vram_off, (unsigned long)d->size, (unsigned long)d->bova,
            d->tile_mode, d->tile_flags, d->kind);
    }
    /* GRCTX: newest record for the culprit channel's handle (at most 16 lines) */
    const struct nv_grctx_rec *gr = NULL;
    for (uint32_t k = 1; k <= 8U && k <= nv_grctx_n; k++) {
        const struct nv_grctx_rec *c = &nv_grctx[(nv_grctx_n - k) % 8U];
        if (c->h_ch == nv_cst_hch) { gr = c; break; }
    }
    if (!gr) {
        if (pos + 100 < cap)
            pos += (size_t)ksnprintf(out + pos, cap - pos, "GRCTX : none recorded for h=%x\n", nv_cst_hch);
        return pos;
    }
    for (uint32_t k = 0; k < gr->n && k < 12U && k < 16U && pos + 160 < cap; k++)
        pos += (size_t)ksnprintf(out + pos, cap - pos, "GRCTX : %s(id=%u) va=%lx size=%x aperture=4%s h=%x\n",
                                 nv_grctx_name(gr->e[k].id), gr->e[k].id, (unsigned long)gr->e[k].va,
                                 gr->e[k].size, gr->e[k].nonmapped ? " nonmapped" : "", gr->h_ch);
    return pos;
}

static size_t nv_bis_dump(char *out, size_t pos, size_t cap)
{
    if (pos + 160 < cap)
        pos += (size_t)ksnprintf(out + pos, cap - pos,
            "ZPATCH : zeta_off=%u clear_masked=%u rt0_linear_seen=%u last_push_gp=%u oversize=%u enabled=%u\n",
            nv_zp_zeta_off, nv_zp_clear_masked, nv_zp_linear_seen, nv_zp_last_gp, nv_zp_oversize,
            nv_linear_rt_zeta_workaround ? 1U : 0U);
    if (pos + 200 < cap)
        pos += (size_t)ksnprintf(out + pos, cap - pos,
            "PFENCE : emits=%u skips=%u waits=%u timeouts=%u max_ms=%u prep_waits=%u prep_busy=%u present_waits=%u present_to=%u flushes=%u lost_ticks=%lu bisect=%u syncs=%u sync_waits=%u sync_to=%u wait_ms=%lu\n",
            nv_pf_emits, nv_pf_skips, nv_pf_waits, nv_pf_timeouts, nv_pf_max_ms, nv_pf_prep_waits,
            nv_pf_prep_busy, nv_pf_present_waits, nv_pf_present_to, nv_pf_flushes,
            (unsigned long)pit_lost_ticks, nv_bisect_enabled ? 1U : 0U,
            nv_pf_syncs, nv_pf_sync_waits, nv_pf_sync_to, (unsigned long)(nv_pf_wait_us / 1000ULL));
    for (uint32_t i = 0; i < NV_MAX_CHANNELS && pos + 80 < cap; i++) {
        if (!nv_channels[i].used || !nv_pf_pb_pa[i] || !nv_fence_va) continue;
        pos += (size_t)ksnprintf(out + pos, cap - pos, "PFENCE_CH : slot=%u chid=%u seq=%u done=%u dead=%u\n",
                                 i, nv_channels[i].id, nv_pf_seq[i], nv_pf_done(i), nv_pf_dead[i] ? 1U : 0U);
    }
    for (uint32_t i = 0; i < 8U; i++)
        pos = nv_bis_dump_one(out, pos, cap, &nv_bis_hist[i]);
    for (uint32_t i = 0; i < NV_MAX_CHANNELS; i++)
        pos = nv_bis_dump_one(out, pos, cap, &nv_bis[i]);
    if (pos + 80 < cap)
        pos += (size_t)ksnprintf(out + pos, cap - pos, "BISECT_G : fences=%u/%u\n", nv_bis_fences, NV_BIS_FENCE_CAP);
    pos = nv_bis_dump2(out, pos, cap);
    pos = nv_bis_dump3(out, pos, cap);
    return pos;
}

static size_t nv_pb_decode(char *out, size_t pos, size_t cap, const struct nv_pfcap *pf, uint32_t gi)
{
    if (!(pf->mask & (1U << gi)) || !pf->n[gi])
        return pos + (size_t)ksnprintf(out + pos, cap - pos, "PBDEC gp%u : nocap\n", gi);
    const uint32_t *d = pf->dw[gi];
    uint32_t n = pf->n[gi], i = 0, hdrs = 0;
    pos += (size_t)ksnprintf(out + pos, cap - pos, "PBDEC gp%u n=%u :", gi, n);
    while (i < n && hdrs < 12U && pos + 40 < cap) {
        uint32_t w = d[i];
        uint32_t op = w >> 29, cnt = (w >> 16) & 0x1FFFU, sc = (w >> 13) & 7U, m = (w & 0xFFFU) << 2;
        if (op == 1U || op == 3U || op == 5U) {
            uint32_t dat = (i + 1U < n) ? d[i + 1U] : 0U;
            if (m == 0U && cnt)
                pos += (size_t)ksnprintf(out + pos, cap - pos, " [%u:0 x%u !SETOBJ %x]", sc, cnt, dat);
            else
                pos += (size_t)ksnprintf(out + pos, cap - pos, " [%u:%x x%u %x]", sc, m, cnt, dat);
            i += 1U + cnt;
        } else if (op == 4U) {
            if (m == 0U)
                pos += (size_t)ksnprintf(out + pos, cap - pos, " [%u:0 !SETOBJ %x]", sc, cnt);
            else
                pos += (size_t)ksnprintf(out + pos, cap - pos, " [%u:%x i%x]", sc, m, cnt);
            i += 1U;
        } else {
            pos += (size_t)ksnprintf(out + pos, cap - pos, " [raw %x]", w);
            i += 1U;
        }
        hdrs++;
    }
    return pos + (size_t)ksnprintf(out + pos, cap - pos, "\n");
}

static uint32_t nv_ch_read_gget(const struct nv_channel *ch)
{
    uint32_t gg = 0;
    uint32_t slot = (uint32_t)(ch - nv_channels);
    if (ch->userd_vram_off && !nv_sim_mode && nv_bar0) {
        nv_pramin_read(ch->userd_vram_off + 0x88U, &gg, 4U);
        nv_ch_gget[slot] = gg;
    }
    return gg;
}

static size_t nv_push_dump(char *out, size_t pos, size_t cap)
{
    const struct nv_channel *ch = NULL;
    /* CHLIST: live channels, then saved snapshots of freed ones (F) */
    pos += (size_t)ksnprintf(out + pos, cap - pos, "CHLIST   :");
    for (int i = 0; i < NV_MAX_CHANNELS && pos + 100 < cap; i++) {
        const struct nv_channel *c = &nv_channels[i];
        if (!c->used) continue;
        uint32_t gg = nv_ch_read_gget(c);
        pos += (size_t)ksnprintf(out + pos, cap - pos, " [c%u t%x put=%u get=%u h3d=%x %s%s]",
                                 c->id, c->work_submit_token, c->gpfifo_put, gg, c->h_3d,
                                 nv_ch_used_pb[i] ? "PB" : "", nv_ch_used_ex[i] ? "EX" : "");
        if (!ch && c->work_submit_token == 8U) ch = c;
    }
    for (uint32_t i = 0; i < 16U && pos + 100 < cap; i++) {
        const struct nv_chsnap *s = &nv_snaps[i];
        if (!s->valid) continue;
        pos += (size_t)ksnprintf(out + pos, cap - pos, " [F c%u t%x put=%u get=%u h3d=%x %s%s]",
                                 s->id, s->token, s->put, s->get, s->h3d, s->pb ? "PB" : "", s->ex ? "EX" : "");
    }
    pos += (size_t)ksnprintf(out + pos, cap - pos, "\n");
    pos = nv_bis_dump(out, pos, cap);
    if (!ch) {
        for (int i = 0; i < NV_MAX_CHANNELS; i++) {
            const struct nv_channel *c = &nv_channels[i];
            if (c->used && c->gpfifo_entries && nv_ch_gget[i] != c->gpfifo_put % c->gpfifo_entries) { ch = c; break; }
        }
    }
    uint32_t chid = 0, gget = 0;
    uint64_t gpe[4] = { 0, 0, 0, 0 };
    const struct nv_pfcap *pf = NULL;
    bool have = false, freed = false;
    if (ch) {
        uint32_t cs = (uint32_t)(ch - nv_channels);
        chid = ch->id;
        gget = nv_ch_gget[cs];
        if (ch->gpfifo_vram_off && ch->gpfifo_entries) {
            const volatile uint64_t *gp = (const volatile uint64_t *)P2V(ch->gpfifo_vram_off);
            for (uint32_t j = 0; j < 4U; j++)
                gpe[j] = gp[(gget + ch->gpfifo_entries - 2U + j) % ch->gpfifo_entries];
        }
        if (cs < 8U && nv_pf[cs].set) pf = &nv_pf[cs];
        have = true;
    } else if (nv_halted_set) {
        chid = nv_halted_snap.id;
        gget = nv_halted_snap.get;
        for (uint32_t j = 0; j < 4U; j++) gpe[j] = nv_halted_snap.gpent[j];
        pf = &nv_halted_cap;
        have = freed = true;
    }
    for (uint32_t k = 0; k < 64U && pos + 330 < cap; k++) {
        const struct nv_pushrec *r = &nv_push_log[(nv_push_seq + k) % 64U];
        if (!r->seq) continue;
        bool tail = r->seq + 4U > nv_push_seq;
        uint32_t dd = (r->put + 512U - (gget & 511U)) & 511U;
        bool win = have && r->chid == chid && (dd <= 2U || dd >= 509U);
        if (!tail && !win) continue;
        pos += (size_t)ksnprintf(out + pos, cap - pos,
            "PUSHLOG s%u c%u t%x p%u gp=%016lx va=%lx n=%u h=%u g%u o%u bova=%lx bosz=%lx off=%lx len=%lx "
            "C:%x %x %x %x %x %x %x %x G:%x %x %x %x %x %x %x %x\n",
            r->seq, r->chid, r->token, r->put, (unsigned long)r->gpraw, (unsigned long)r->gva, r->len_dw,
            r->handle, r->is_gart, r->oob, (unsigned long)r->bo_va, (unsigned long)r->bo_size,
            (unsigned long)r->off, (unsigned long)r->lenraw,
            r->cpu[0], r->cpu[1], r->cpu[2], r->cpu[3], r->cpu[4], r->cpu[5], r->cpu[6], r->cpu[7],
            r->gpu[0], r->gpu[1], r->gpu[2], r->gpu[3], r->gpu[4], r->gpu[5], r->gpu[6], r->gpu[7]);
    }
    if (have) {
        pos += (size_t)ksnprintf(out + pos, cap - pos, "GPENT c%u%s get=%u :", chid, freed ? "F" : "", gget);
        for (uint32_t j = 0; j < 4U && pos + 40 < cap; j++)
            pos += (size_t)ksnprintf(out + pos, cap - pos, " [%u]=%016lx", (gget + 510U + j) & 511U,
                                     (unsigned long)gpe[j]);
        pos += (size_t)ksnprintf(out + pos, cap - pos, "\n");
        if (pf) {
            for (uint32_t g = 0; g < 12U && pos + 360 < cap; g++)
                pos = nv_pb_decode(out, pos, cap, pf, g);
            static const uint32_t rawg[4] = { 4U, 7U, 9U, 10U };
            for (uint32_t q = 0; q < 4U; q++) {
                uint32_t g = rawg[q];
                if (!(pf->mask & (1U << g))) {
                    pos += (size_t)ksnprintf(out + pos, cap - pos, "PBRAW gp%u : nocap\n", g);
                    continue;
                }
                for (uint32_t o = 0; o < pf->n[g] && pos + 200 < cap; o += 16U) {
                    pos += (size_t)ksnprintf(out + pos, cap - pos, "PBRAW gp%u :", g);
                    for (uint32_t j = o; j < o + 16U && j < pf->n[g]; j++)
                        pos += (size_t)ksnprintf(out + pos, cap - pos, " %08x", pf->dw[g][j]);
                    pos += (size_t)ksnprintf(out + pos, cap - pos, "\n");
                }
            }
            for (uint32_t q = 0; q < 2U && pos + 260 < cap; q++) {
                const struct nv_bodesc *b = q ? &pf->zeta : &pf->rt;
                pos += (size_t)ksnprintf(out + pos, cap - pos,
                    "RTBO %s=%lx found=%u h=%u g=%u vram=%lx size=%lx bova=%lx tm=%x tf=%x kind=%x\n",
                    q ? "zeta" : "rt0", (unsigned long)b->va, b->found, b->handle, b->is_gart,
                    (unsigned long)b->vram_off, (unsigned long)b->size, (unsigned long)b->bova,
                    b->tile_mode, b->tile_flags, b->kind);
            }
        }
    }
    return pos;
}

void nvidia_proc_refresh(void)
{
    if (!nv_present)
        return;
    if (!nv_sim_mode && nv_bar0 && nv_rm_objects_ready) {
        if (nv_channels[0].used && nv_channels[0].userd_vram_off) {
            uint32_t gget = 0;
            nv_pramin_read(nv_channels[0].userd_vram_off + 0x88U, &gget, 4U);
            nv_last_gp_get = gget;
            nv_last_gp_put = nv_channels[0].gpfifo_put;
        }
        nv_diag_pgraph_st  = nv_rd32(0x400700U);
        nv_diag_trap_addr  = nv_rd32(0x400704U);
        nv_diag_trap_data  = nv_rd32(0x400708U);
        nv_diag_cls_err    = nv_rd32(0x400110U);
        nv_diag_fe_esr     = nv_rd32(0x404000U);
        nv_diag_fault_addr = ((uint64_t)nv_rd32(0x100E64U) << 32) | nv_rd32(0x100E60U);
        nv_diag_fault_info = nv_rd32(0x100E70U);
        nv_diag_fault_st   = nv_rd32(0x100E74U);
        nv_dump_gsp_logs();
    }
    nv_publish_proc();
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
            if (id == 0x01) {
                uint16_t pmcsr = pci_read16(d, cap + 4);
                if ((pmcsr & 3U) != 0) {
                    pci_write16(d, cap + 4, (uint16_t)(pmcsr & ~3U));
                    nv_delay_ms(12);
                }
            } else if (id == 0x05) { /* PCI MSI Capability */
                nv_msi_cap_found = true;
            }
            cap = next;
        }
    }
    pci_enable_dma(d);
    /* Ensure Memory Space + Bus Master are enabled and INTx is unmasked */
    uint16_t cmd = pci_read16(d, 0x04);
    cmd = (uint16_t)((cmd | 0x0006U) & ~(1U << 10));
    pci_write16(d, 0x04, cmd);
}

/* ---- Milestone 2: PRAMIN 1 MiB Sliding VRAM Window + VMM v2 49-bit Page Tables ---- */
static void nv_pramin_read(uint64_t vram_addr, void *dst_buf, size_t len)
{
    if (nv_sim_mode) {
        memset(dst_buf, 0, len);
        return;
    }
    uint8_t *p = (uint8_t *)dst_buf;
    while (len > 0) {
        uint64_t win_base = vram_addr & ~0xFFFFULL;
        uint32_t win_off = (uint32_t)(vram_addr - win_base);
        size_t chunk = MIN(len, (size_t)(NV_PRAMIN_SIZE - win_off));
        nv_wr32(NV_PBUS_BAR0_WINDOW, (uint32_t)(win_base >> 16));
        (void)nv_rd32(NV_PBUS_BAR0_WINDOW);
        volatile uint8_t *src = (volatile uint8_t *)nv_bar0 + NV_PRAMIN_BASE + win_off;
        for (size_t i = 0; i < chunk; i++)
            p[i] = src[i];
        vram_addr += chunk;
        p += chunk;
        len -= chunk;
    }
}

static void nv_pramin_write(uint64_t vram_addr, const void *src, size_t len)
{
    if (nv_sim_mode)
        return;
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

#define NV_MAX_FREE_EXTENTS 1024
struct nv_vram_extent {
    uint64_t off;
    uint64_t size;
};
static struct nv_vram_extent nv_free_list[NV_MAX_FREE_EXTENTS];
static int nv_free_count;

static uint64_t nv_vram_alloc(uint64_t size, uint64_t align)
{
    if (align < 4096) align = 4096;
    size = ALIGN_UP(size, 4096);
    /* First-fit search in coalesced free-list */
    for (int i = 0; i < nv_free_count; i++) {
        uint64_t aligned = ALIGN_UP(nv_free_list[i].off, align);
        uint64_t lead = aligned - nv_free_list[i].off;
        if (nv_free_list[i].size >= lead + size) {
            uint64_t rem_off = aligned + size;
            uint64_t rem_sz  = nv_free_list[i].size - lead - size;
            if (lead > 0 && rem_sz > 0 && nv_free_count < NV_MAX_FREE_EXTENTS) {
                nv_free_list[i].size = lead;
                nv_free_list[nv_free_count++] = (struct nv_vram_extent){ rem_off, rem_sz };
            } else if (lead > 0) {
                nv_free_list[i].size = lead;
            } else if (rem_sz > 0) {
                nv_free_list[i].off = rem_off;
                nv_free_list[i].size = rem_sz;
            } else {
                nv_free_list[i] = nv_free_list[--nv_free_count];
            }
            nv_vram_in_use += size;
            return aligned;
        }
    }
    uint64_t off = ALIGN_UP(nv_vram_cursor, align);
    if (off + size > nv_vram_usable_top)
        return 0;
    nv_vram_cursor = off + size;
    nv_vram_in_use += size;
    return off;
}

static void nv_vram_free(uint64_t off, uint64_t size)
{
    if (!off || !size)
        return;
    size = ALIGN_UP(size, 4096);
    if (nv_vram_in_use >= size)
        nv_vram_in_use -= size;
    /* Reclaim directly from top cursor if freeing the tail extent */
    if (off + size == nv_vram_cursor) {
        nv_vram_cursor = off;
        bool shrunk = true;
        while (shrunk) {
            shrunk = false;
            for (int i = 0; i < nv_free_count; i++) {
                if (nv_free_list[i].off + nv_free_list[i].size == nv_vram_cursor) {
                    nv_vram_cursor = nv_free_list[i].off;
                    nv_free_list[i] = nv_free_list[--nv_free_count];
                    shrunk = true;
                    break;
                }
            }
        }
        return;
    }
    /* Coalesce with adjacent free extent if possible */
    for (int i = 0; i < nv_free_count; i++) {
        if (nv_free_list[i].off + nv_free_list[i].size == off) {
            nv_free_list[i].size += size;
            return;
        }
        if (off + size == nv_free_list[i].off) {
            nv_free_list[i].off = off;
            nv_free_list[i].size += size;
            return;
        }
    }
    if (nv_free_count < NV_MAX_FREE_EXTENTS)
        nv_free_list[nv_free_count++] = (struct nv_vram_extent){ off, size };
}

static bool nv_vmm_init(void)
{
    if (nv_vmm_pd3_pa)
        return true;
    nv_vmm_pd3_pa = pmm_alloc_zero();
    nv_vmm_pd2_pa = pmm_alloc_zero();
    nv_vmm_pd1_pa = pmm_alloc_zero();
    if (!nv_vmm_pd3_pa || !nv_vmm_pd2_pa || !nv_vmm_pd1_pa)
        return false;
    const uint64_t pde_flags = NV_VMM_PTE_APERTURE_SYS_COH | NV_VMM_PTE_VOLATILE;
    uint64_t *pd3 = (uint64_t *)P2V(nv_vmm_pd3_pa);
    uint64_t *pd2 = (uint64_t *)P2V(nv_vmm_pd2_pa);
    pd3[0] = (nv_vmm_pd2_pa >> 4) | pde_flags;
    pd2[0] = (nv_vmm_pd1_pa >> 4) | pde_flags;
    __asm__ volatile("clflush (%0); clflush (%1); sfence" :: "r"(pd3), "r"(pd2) : "memory");
    return true;
}

/* Map a 4 KiB page into Turing/Ampere/Ada/Blackwell 5-level VMM v2 page tables (exact gp100_vmm ABI):
 * - PDEs (PD3, PD2, PD1, PD0) have IS_PTE=0 (bit 0 MUST be 0!), aperture=2 (SYS_COH), VOL=1, addr>>4
 * - PD0 has 256 x 16-byte entries: [2*idx + 0] = LPT (64K), [2*idx + 1] = SPT (4K)
 * - SPT has 512 x 8-byte PTEs: IS_PTE=1 (bit 0), aperture, VOL, addr>>4 */
static bool nv_vmm_map_4k_flags(uint64_t gpu_va, uint64_t phys_addr, bool is_sysmem, uint64_t extra_flags)
{
    if (!nv_vmm_pd3_pa && !nv_vmm_init())
        return false;
    uint64_t idx[5] = {
        (gpu_va >> 47) & 0x3ULL,
        (gpu_va >> 38) & 0x1FFULL,
        (gpu_va >> 29) & 0x1FFULL,
        (gpu_va >> 21) & 0xFFULL,
        (gpu_va >> 12) & 0x1FFULL,
    };
    const uint64_t pde_flags = NV_VMM_PTE_APERTURE_SYS_COH | NV_VMM_PTE_VOLATILE;
    uint64_t *tbl = (uint64_t *)P2V(nv_vmm_pd3_pa);
    for (int lvl = 0; lvl < 3; lvl++) {
        uint64_t ent = tbl[idx[lvl]];
        uint64_t next_pa = 0;
        if ((ent & (3ULL << 1)) == 0) {
            next_pa = pmm_alloc_zero();
            if (!next_pa) return false;
            tbl[idx[lvl]] = (next_pa >> 4) | pde_flags;
            __asm__ volatile("clflush (%0)" :: "r"(&tbl[idx[lvl]]) : "memory");
        } else {
            next_pa = (ent >> 8) << 12;
        }
        tbl = (uint64_t *)P2V(next_pa);
    }
    /* PD0: 16-byte entries -> SPT pointer lives at slot (idx[3] * 2 + 1) */
    uint64_t spt_ent = tbl[idx[3] * 2U + 1U];
    uint64_t spt_pa = 0;
    if ((spt_ent & (3ULL << 1)) == 0) {
        spt_pa = pmm_alloc_zero();
        if (!spt_pa) return false;
        tbl[idx[3] * 2U + 1U] = (spt_pa >> 4) | pde_flags;
        __asm__ volatile("clflush (%0)" :: "r"(&tbl[idx[3] * 2U + 1U]) : "memory");
    } else {
        spt_pa = (spt_ent >> 8) << 12;
    }
    uint64_t *spt = (uint64_t *)P2V(spt_pa);
    uint64_t ap = is_sysmem ? (NV_VMM_PTE_APERTURE_SYS_COH | NV_VMM_PTE_VOLATILE)
                            : NV_VMM_PTE_APERTURE_VRAM;
    spt[idx[4]] = (phys_addr >> 4) | ap | extra_flags | NV_VMM_PTE_VALID;
    __asm__ volatile("clflush (%0)" :: "r"(&spt[idx[4]]) : "memory");
    return true;
}

static bool nv_vmm_map_4k(uint64_t gpu_va, uint64_t phys_addr, bool is_sysmem)
{
    return nv_vmm_map_4k_flags(gpu_va, phys_addr, is_sysmem, 0ULL);
}

static void nv_vmm_unmap_4k(uint64_t gpu_va)
{
    if (!nv_vmm_pd3_pa)
        return;
    uint64_t idx[5] = {
        (gpu_va >> 47) & 0x3ULL,
        (gpu_va >> 38) & 0x1FFULL,
        (gpu_va >> 29) & 0x1FFULL,
        (gpu_va >> 21) & 0xFFULL,
        (gpu_va >> 12) & 0x1FFULL,
    };
    uint64_t *tbl = (uint64_t *)P2V(nv_vmm_pd3_pa);
    for (int lvl = 0; lvl < 3; lvl++) {
        uint64_t ent = tbl[idx[lvl]];
        if ((ent & (3ULL << 1)) == 0)
            return;
        tbl = (uint64_t *)P2V((ent >> 8) << 12);
    }
    uint64_t spt_ent = tbl[idx[3] * 2U + 1U];
    if ((spt_ent & (3ULL << 1)) == 0)
        return;
    uint64_t *spt = (uint64_t *)P2V((spt_ent >> 8) << 12);
    spt[idx[4]] = 0;
    __asm__ volatile("clflush (%0)" :: "r"(&spt[idx[4]]) : "memory");
}

/* Populate a 4 KiB channel instance block with Turing/Volta PDB + 64-entry subcontext table (gv100_vmm_join) */
static void nv_vmm_join_inst(uint64_t inst_pa)
{
    if (!inst_pa || !nv_vmm_pd3_pa)
        return;
    uint8_t *inst = (uint8_t *)P2V(inst_pa);
    uint64_t base = nv_vmm_pd3_pa | (1ULL << 10) /* VER2 */ | (1ULL << 11) /* 64KiB */
                                  | (2ULL << 0)  /* HOST */ | (1ULL << 2)  /* VOL */;
    uint64_t limit = (1ULL << 49) - 1ULL;
    *(uint64_t *)(inst + 0x200) = base;
    *(uint64_t *)(inst + 0x208) = limit;
    *(uint32_t *)(inst + 0x21C) = 0U;
    uint32_t lo = (uint32_t)(base & 0xFFFFFFFFULL);
    uint32_t hi = (uint32_t)(base >> 32);
    for (uint32_t i = 0; i < 64U; i++) {
        *(uint32_t *)(inst + 0x2A0U + i * 0x10U) = (i == 0U) ? lo : 1U;
        *(uint32_t *)(inst + 0x2A4U + i * 0x10U) = (i == 0U) ? hi : 1U;
        *(uint32_t *)(inst + 0x2A8U + i * 0x10U) = 0U;
    }
    *(uint32_t *)(inst + 0x298) = 1U; /* subcontext valid mask bit 0 */
    *(uint32_t *)(inst + 0x29C) = 0U;
    for (size_t off = 0; off < 4096U; off += 64U)
        __asm__ volatile("clflush (%0)" :: "r"(inst + off) : "memory");
    __asm__ volatile("sfence" ::: "memory");
}

/* Re-apply our client PDB + subcontext 0 table into a VRAM instance block AFTER GSP-RM channel alloc/bind/sched
 * (preserving RAMFC at 0x000..0x1FF!), because GSP-RM overwrites inst+0x200 with its own empty server PDB! */
static void nv_vmm_join_inst_vram(uint64_t inst_vram)
{
    if (!inst_vram || !nv_vmm_pd3_pa || nv_sim_mode)
        return;
    uint64_t base = nv_vmm_pd3_pa | (1ULL << 10) /* VER2 */ | (1ULL << 11) /* 64KiB */
                                  | (2ULL << 0)  /* HOST */ | (1ULL << 2)  /* VOL */;
    uint64_t limit = (1ULL << 49) - 1ULL;
    uint64_t pdb[2] = { base, limit };
    uint32_t zero = 0U;
    uint32_t subctx[2 + 64 * 4];
    memset(subctx, 0, sizeof(subctx));
    subctx[0] = 1U; /* 0x298: subcontext valid mask bit 0 */
    subctx[1] = 0U; /* 0x29C */
    uint32_t lo = (uint32_t)(base & 0xFFFFFFFFULL);
    uint32_t hi = (uint32_t)(base >> 32);
    for (uint32_t i = 0; i < 64U; i++) {
        subctx[2U + i * 4U + 0U] = (i == 0U) ? lo : 1U;
        subctx[2U + i * 4U + 1U] = (i == 0U) ? hi : 1U;
        subctx[2U + i * 4U + 2U] = 0U;
        subctx[2U + i * 4U + 3U] = 0U;
    }
    nv_pramin_write(inst_vram + 0x200U, pdb, sizeof(pdb));
    nv_pramin_write(inst_vram + 0x21CU, &zero, sizeof(zero));
    nv_pramin_write(inst_vram + 0x298U, subctx, sizeof(subctx));
    (void)nv_rd32(NV_PBUS_BAR0_WINDOW);
}

static void nv_vmm_flush_tlb(void)
{
    if (nv_sim_mode || !nv_bar0 || !nv_vmm_pd3_pa)
        return;
    __asm__ volatile("sfence" ::: "memory");
    /* Turing+ NV_VIRTUAL_FUNCTION_PRIV_MMU_INVALIDATE_* (tu102_vmm_flush): bit1=SYS_MEM, ALL_PDB|PAGE_ALL */
    nv_wr32(0xB830A0U, (uint32_t)(nv_vmm_pd3_pa >> 8) | 0x00000002U);
    nv_wr32(0xB830A4U, 0x00000000U);
    nv_wr32(0xB830B0U, 0x80000003U); /* TRIGGER | ALL_PDB | PAGE_ALL */
    for (int i = 0; i < 2000; i++) {
        if (!(nv_rd32(0xB830B0U) & 0x80000000U))
            break;
        __asm__ volatile("pause");
    }
}

static uint64_t nv_turing_pte_kind(uint32_t tile_flags, bool is_gart)
{
    /* Exact Linux Nouveau tu102_mmu_kind[16]: maps compressed/uncompressed Turing kinds -> uncompressed HW kind */
    static const uint8_t tu102_kind[16] = {
        0x00, 0x01, 0x02, 0x03, 0x04, 0x05, 0x06, 0x07,
        0x06, 0x06, 0x02, 0x01, 0x03, 0x04, 0x05, 0x07,
    };
    uint8_t raw_k = (uint8_t)((tile_flags >> 8) & 0xFFU);
    uint8_t k = (raw_k < 16U) ? tu102_kind[raw_k] : 0x00U;
    if (k == 0x07U)
        k = 0x00U;
    if (is_gart && k != 0x00U)
        k = 0x06U; /* Turing SYSMEM only permits 0x00 or 0x06 */
    return ((uint64_t)k) << 56;
}

static void nv_vmm_unmap_range(uint64_t gpu_va, uint64_t size)
{
    uint64_t npages = (size + 4095ULL) / 4096ULL;
    for (uint64_t i = 0; i < npages; i++)
        nv_vmm_unmap_4k(gpu_va + i * 4096ULL);
    nv_vmm_flush_tlb();
}

static void nv_vmm_map_range(uint64_t gpu_va, uint64_t phys_base, uint64_t size, bool is_sysmem)
{
    uint64_t npages = (size + 4095ULL) / 4096ULL;
    for (uint64_t i = 0; i < npages; i++)
        nv_vmm_map_4k(gpu_va + i * 4096ULL, phys_base + i * 4096ULL, is_sysmem);
    nv_vmm_flush_tlb();
    nv_vm_bindings++;
}

/* Stream a large GSP ELF (.fwimage + .fwsignature_*) directly from VFS into Radix3 DMA pages
 * without calling kmalloc() for 23-37 MiB buffers! */
static bool nv_radix3_stream_elf(const char *path, const char *sig_sec,
                                 uint64_t *out_r3_pa, uint64_t *out_r3_sz,
                                 uint64_t *out_fw_sz,
                                 uint64_t *out_sig_pa, size_t *out_sig_sz)
{
    int err = 0;
    struct file *f = vfs_open(path, O_RDONLY, &err);
    if (!f)
        return false;
    struct stat st;
    vfs_stat(f->ino, &st);
    uint64_t elf_sz = (uint64_t)st.st_size;
    if (elf_sz < 64) { file_close(f); return false; }

    uint8_t ehdr[64];
    if (vfs_read(f, ehdr, 64) != 64 ||
        ehdr[0] != 0x7F || ehdr[1] != 'E' || ehdr[2] != 'L' || ehdr[3] != 'F') {
        file_close(f);
        return false;
    }
    uint64_t shoff;
    uint16_t shentsize, shnum, shstrndx;
    memcpy(&shoff, ehdr + 40, 8);
    memcpy(&shentsize, ehdr + 58, 2);
    memcpy(&shnum, ehdr + 60, 2);
    memcpy(&shstrndx, ehdr + 62, 2);
    if (shnum == 0 || shnum > 64 || shstrndx >= shnum ||
        shoff + (uint64_t)shnum * shentsize > elf_sz) {
        file_close(f);
        return false;
    }
    size_t sht_bytes = (size_t)shnum * shentsize;
    uint8_t *sht = kmalloc(sht_bytes);
    if (!sht) { file_close(f); return false; }
    f->off = shoff;
    if (vfs_read(f, sht, sht_bytes) != (ssize_t)sht_bytes) {
        kfree(sht); file_close(f); return false;
    }
    uint64_t shstr_off, shstr_sz;
    memcpy(&shstr_off, sht + (size_t)shstrndx * shentsize + 24, 8);
    memcpy(&shstr_sz,  sht + (size_t)shstrndx * shentsize + 32, 8);
    if (shstr_sz == 0 || shstr_sz > 4096 || shstr_off + shstr_sz > elf_sz) {
        kfree(sht); file_close(f); return false;
    }
    uint8_t *shstr = kmalloc((size_t)shstr_sz + 1);
    if (!shstr) { kfree(sht); file_close(f); return false; }
    f->off = shstr_off;
    if (vfs_read(f, shstr, (size_t)shstr_sz) != (ssize_t)shstr_sz) {
        kfree(shstr); kfree(sht); file_close(f); return false;
    }
    shstr[shstr_sz] = 0;

    uint64_t img_off = 0, img_sz = 0, sig_off = 0, sig_sz = 0;
    for (uint16_t i = 0; i < shnum; i++) {
        const uint8_t *sh = sht + (size_t)i * shentsize;
        uint32_t nm; uint64_t so, ss;
        memcpy(&nm, sh, 4); memcpy(&so, sh + 24, 8); memcpy(&ss, sh + 32, 8);
        if (nm < shstr_sz) {
            const char *sname = (const char *)(shstr + nm);
            if (strcmp(sname, ".fwimage") == 0) { img_off = so; img_sz = ss; }
            else if (strcmp(sname, sig_sec) == 0) { sig_off = so; sig_sz = ss; }
        }
    }
    kfree(shstr);
    kfree(sht);

    if (!img_sz || !sig_sz || img_off + img_sz > elf_sz || sig_off + sig_sz > elf_sz) {
        file_close(f);
        return false;
    }

    /* Read signature straight into contiguous DMA page(s) */
    uint64_t sig_pa = pmm_alloc_contig((size_t)((sig_sz + 4095ULL) / 4096ULL));
    if (!sig_pa) { file_close(f); return false; }
    f->off = sig_off;
    if (vfs_read(f, P2V(sig_pa), (size_t)sig_sz) != (ssize_t)sig_sz) {
        file_close(f); return false;
    }

    /* Stream .fwimage in 256 KiB chunks (64 pages/read = 50x faster on USB!) into Radix3 DMA pages */
    size_t npages = (size_t)((img_sz + 4095ULL) / 4096ULL);
    size_t n_lvl2 = (npages + 511U) / 512U;
    size_t n_lvl1 = (n_lvl2 + 511U) / 512U;
    uint64_t root_pa = pmm_alloc_zero();
    uint64_t stage_pa = pmm_alloc_contig(64); /* 256 KiB staging buffer */
    if (!root_pa || !stage_pa || n_lvl1 > 512) { file_close(f); return false; }
    uint64_t *root = (uint64_t *)P2V(root_pa);
    uint8_t *stage = (uint8_t *)P2V(stage_pa);
    size_t stage_pos = 0, stage_avail = 0;

    f->off = img_off;
    size_t page_idx = 0, l2_idx = 0;
    uint64_t rem = img_sz;
    for (size_t i1 = 0; i1 < n_lvl1; i1++) {
        uint64_t l1_pa = pmm_alloc_zero();
        if (!l1_pa) { file_close(f); return false; }
        root[i1] = l1_pa;
        uint64_t *l1 = (uint64_t *)P2V(l1_pa);
        for (size_t i2 = 0; i2 < 512 && l2_idx < n_lvl2; i2++, l2_idx++) {
            uint64_t l2_pa = pmm_alloc_zero();
            if (!l2_pa) { file_close(f); return false; }
            l1[i2] = l2_pa;
            uint64_t *l2 = (uint64_t *)P2V(l2_pa);
            for (size_t i3 = 0; i3 < 512 && page_idx < npages; i3++, page_idx++) {
                uint64_t dpa = pmm_alloc_zero();
                if (!dpa) { file_close(f); return false; }
                size_t want = rem >= 4096ULL ? 4096U : (size_t)rem;
                if (stage_pos >= stage_avail) {
                    size_t chunk = rem >= 262144ULL ? 262144U : (size_t)rem;
                    size_t got = 0;
                    while (got < chunk) {
                        ssize_t n = vfs_read(f, stage + got, chunk - got);
                        if (n <= 0) break;
                        got += (size_t)n;
                    }
                    stage_pos = 0;
                    stage_avail = got;
                    if (current)
                        schedule(); /* Keep boot animation silky smooth during 23 MiB USB read */
                }
                size_t copy = MIN(want, stage_avail - stage_pos);
                if (copy > 0)
                    memcpy(P2V(dpa), stage + stage_pos, copy);
                stage_pos += copy;
                rem -= copy;
                l2[i3] = dpa;
            }
        }
    }
    for (int k = 0; k < 64; k++)
        pmm_free(stage_pa + (uint64_t)k * 4096ULL);
    file_close(f);
    *out_r3_pa = root_pa;
    *out_r3_sz = (uint64_t)npages * 4096ULL;
    *out_fw_sz = img_sz;
    *out_sig_pa = sig_pa;
    *out_sig_sz = (size_t)sig_sz;
    return true;
}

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

    size_t page_idx = 0, l2_idx = 0;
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

/* Exact nvkm_falcon_start(): start Falcon CPU via CPUCTL_ALIAS (0x130) when ALIAS_EN (bit 6) is set;
 * never clobber DMACTL (SEC2 CORE_RESUME relies on SEC2's preserved DMACTL state!). */
static void nv_flcn_start(uint32_t base)
{
    uint32_t ctl = nv_rd32(base + NV_FLCN_CPUCTL);
    if (ctl & 0x00000040U) /* CPUCTL_ALIAS_EN (mandatory on Turing SEC2 & GSP!) */
        nv_wr32(base + 0x130U, NV_FLCN_CPUCTL_STARTCPU);
    else
        nv_wr32(base + NV_FLCN_CPUCTL, NV_FLCN_CPUCTL_STARTCPU);
}

/* Enable Falcon FBIF coherent physical sysmem DMA (only when explicitly needed by SEC2 booter_load!) */
static void nv_flcn_init_fbif(uint32_t base)
{
    if (nv_sim_mode)
        nv_wr32(base + NV_FLCN_FBIF_CTL, NV_FLCN_FBIF_CTL_ENABLE | NV_FLCN_FBIF_CTL_ALLOW_PHYS);
    else
        nv_wr32(base + NV_FLCN_FBIF_CTL, nv_rd32(base + NV_FLCN_FBIF_CTL) | NV_FLCN_FBIF_CTL_ALLOW_PHYS);
    for (uint32_t i = 0; i < 8; i++)
        nv_wr32(base + NV_FLCN_FBIF_TRANSCFG(i), NV_FLCN_FBIF_TRANSCFG_PHYS_COH);
}

/* Exact gp102_flcn_reset_eng(): toggle NV_FLCN_ENGINE bit 0 and wait for IMEM/DMEM scrubbing.
 * NEVER clobber FBIF_TRANSCFG(0..7) here: GSP CORE_RESET / CORE_RESUME expect hardware-default
 * LOCAL_FB (0x0) apertures unless explicitly programmed by the sequencer or ucode! */
static bool nv_flcn_reset(uint32_t base)
{
    nv_wr32(base + NV_FLCN_ENGINE, nv_rd32(base + NV_FLCN_ENGINE) | 1U);
    nv_delay_ms(1);
    nv_wr32(base + NV_FLCN_ENGINE, nv_rd32(base + NV_FLCN_ENGINE) & ~1U);
    for (int i = 0; i < 100; i++) {
        uint32_t dmactl = nv_rd32(base + NV_FLCN_DMACTL);
        if (!(dmactl & (NV_FLCN_DMACTL_DMEM_SCRUBBING | NV_FLCN_DMACTL_IMEM_SCRUBBING)))
            return true;
        nv_delay_ms(1);
    }
    return false;
}

static void nv_flcn_load_imem_tagged(uint32_t base, uint32_t dst_off, uint32_t tag,
                                     const uint8_t *src, uint32_t len, bool secure)
{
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

static void nv_flcn_load_imem(uint32_t base, uint32_t dst_off, const uint8_t *src, uint32_t len, bool secure)
{
    nv_flcn_load_imem_tagged(base, dst_off, dst_off >> 8, src, len, secure);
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
    if (st.st_size <= 0 || st.st_size > (48 * 1024 * 1024)) {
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

/* Read bytes from VBIOS source (src=1: NV_PROM_DATA 0x300000..0x3FFFFF, src=2: PRAMIN top 1 MiB) */
static void nv_vbios_read_raw(uint32_t src, uint32_t off, void *dst, size_t len)
{
    if (src == 1U) {
        uint8_t *p = (uint8_t *)dst;
        size_t i = 0;
        while (i < len) {
            uint32_t aligned = (off + (uint32_t)i) & ~3U;
            uint32_t shift = (off + (uint32_t)i) & 3U;
            uint32_t w = nv_rd32(0x300000U + aligned);
            uint8_t b[4];
            memcpy(b, &w, 4);
            size_t avail = 4U - shift;
            size_t copy = (len - i) < avail ? (len - i) : avail;
            memcpy(p + i, b + shift, copy);
            i += copy;
            if ((i & 4095U) == 0 && current)
                schedule();
        }
    } else {
        nv_pramin_read((nv_vram_bytes - 0x100000ULL) + off, dst, len);
    }
}

/* Exact Nouveau nvbios_addr() translation: offsets >= image0_size map into the PCIR 0xE0 FWSEC image */
static void nv_vbios_read_chunk(uint32_t src, uint32_t off, void *dst, size_t len)
{
    if (nv_vbios_img0_sz && nv_vbios_e0_base && off >= nv_vbios_img0_sz)
        off = (off - nv_vbios_img0_sz) + nv_vbios_e0_base;
    nv_vbios_read_raw(src, off, dst, len);
}

/* Clean-room VBIOS FWSEC-FRTS loader (Turing v2): initializes WPR2 FRTS if UEFI GOP did not */
static bool nv_gsp_fwsec_frts(uint64_t frts_offset, uint64_t frts_size)
{
    if (nv_sim_mode || !nv_bar0 || nv_vram_bytes < 0x100000ULL)
        return false;
    nv_fwsec_step = 1;
    nv_fwsec_src = 0;
    nv_fwsec_pmu = 0;
    nv_fwsec_desc = 0;
    nv_fwsec_err = 0;
    nv_vbios_img0_sz = 0;
    nv_vbios_e0_base = 0;

    /* Prefer raw NV_PROM_DATA (0x300000, full 1 MiB multi-image SPI ROM incl. PCIR 0xE0 FWSEC);
     * PRAMIN only shadows Image 0 (~64 KiB) on Turing laptops. Disable ROM shadow while reading PROM. */
    uint32_t saved_nv20 = nv_rd32(0x088050U);
    nv_wr32(0x088050U, saved_nv20 & ~1U);
    uint32_t prom_sig = nv_rd32(0x300000U);
    if ((prom_sig & 0xFFFFU) == 0xAA55U) {
        nv_fwsec_src = 1U;
    } else {
        nv_wr32(0x088050U, saved_nv20);
        uint16_t pram_sig = 0;
        nv_pramin_read(nv_vram_bytes - 0x100000ULL, &pram_sig, 2);
        if (pram_sig == 0xAA55U)
            nv_fwsec_src = 2U;
    }
    if (!nv_fwsec_src)
        return false;

    /* Walk multi-image PCI Option ROM chain (PCIR + optional NPDE) to find image0_size and 0xE0 FWSEC base */
    const uint32_t vbios_max = 0x100000U; /* Full 1 MiB NV_PROM_DATA window */
    uint32_t rom_off = 0;
    for (int img_idx = 0; img_idx < 8 && rom_off + 0x20U < vbios_max; img_idx++) {
        uint8_t ih[0x20];
        nv_vbios_read_raw(nv_fwsec_src, rom_off, ih, sizeof(ih));
        uint16_t isig = (uint16_t)ih[0] | ((uint16_t)ih[1] << 8);
        if (isig != 0xAA55U && isig != 0xBB77U && isig != 0x4E56U)
            break;
        uint16_t pcir_rel = 0;
        memcpy(&pcir_rel, ih + 0x18, 2);
        if (!pcir_rel || rom_off + pcir_rel + 0x18U > vbios_max)
            break;
        uint8_t pcir[0x18];
        nv_vbios_read_raw(nv_fwsec_src, rom_off + pcir_rel, pcir, sizeof(pcir));
        uint32_t psig = 0;
        memcpy(&psig, pcir, 4);
        if (psig != 0x52494350U && psig != 0x53494752U && psig != 0x5344504EU) /* PCIR / RGIS / NPDS */
            break;
        uint16_t pcir_len = 0, img_blocks = 0;
        memcpy(&pcir_len, pcir + 0x0A, 2);
        memcpy(&img_blocks, pcir + 0x10, 2);
        uint32_t img_sz = (uint32_t)img_blocks * 512U;
        uint8_t img_type = pcir[0x14];
        bool img_last = (pcir[0x15] & 0x80U) != 0;
        /* Check optional NVIDIA PCI Data Extension (NPDE) aligned to 16B after PCIR (unless type 0x70) */
        if (img_type != 0x70) {
            uint32_t npde_rel = (pcir_rel + pcir_len + 15U) & ~15U;
            if (rom_off + npde_rel + 0x10U <= vbios_max) {
                uint8_t npde[0x10];
                nv_vbios_read_raw(nv_fwsec_src, rom_off + npde_rel, npde, sizeof(npde));
                if (npde[0] == 'N' && npde[1] == 'P' && npde[2] == 'D' && npde[3] == 'E') {
                    uint16_t nb = 0;
                    memcpy(&nb, npde + 0x08, 2);
                    if (nb) img_sz = (uint32_t)nb * 512U;
                    img_last = (npde[0x0A] & 0x80U) != 0;
                }
            }
        } else {
            img_last = true;
        }
        if (img_sz == 0)
            break;
        if (img_idx == 0)
            nv_vbios_img0_sz = img_sz;
        else if (img_type == 0xE0 && !nv_vbios_e0_base)
            nv_vbios_e0_base = rom_off;
        if (img_last)
            break;
        rom_off += img_sz;
    }

    const size_t hdr_sz = 64U * 1024U;
    uint8_t *vhdr = kmalloc(hdr_sz);
    if (!vhdr) {
        if (nv_fwsec_src == 1U) nv_wr32(0x088050U, saved_nv20);
        return false;
    }
    nv_vbios_read_raw(nv_fwsec_src, 0, vhdr, hdr_sz);

    /* Locate BIT header (0xFF 0xB8 'B' 'I' 'T' 0x00) and token 'p' (0x70, v2) -> PMU table */
    nv_fwsec_step = 2;
    uint32_t pmu_tbl = 0;
    for (size_t i = 0; i + 16 < hdr_sz; i++) {
        if (vhdr[i] == 0xFF && vhdr[i+1] == 0xB8 && vhdr[i+2] == 'B' &&
            vhdr[i+3] == 'I' && vhdr[i+4] == 'T' && vhdr[i+5] == 0x00) {
            uint8_t bhdr = vhdr[i+8], bent = vhdr[i+9], bcnt = vhdr[i+10];
            for (uint8_t e = 0; e < bcnt && i + bhdr + (size_t)(e + 1) * bent <= hdr_sz; e++) {
                const uint8_t *tok = vhdr + i + bhdr + (size_t)e * bent;
                if (tok[0] == 'p' && tok[1] == 2) {
                    uint16_t tlen = 0, toff = 0;
                    memcpy(&tlen, tok + 2, 2);
                    memcpy(&toff, tok + 4, 2);
                    if (tlen >= 4 && (size_t)toff + 4 <= hdr_sz)
                        memcpy(&pmu_tbl, vhdr + toff, 4);
                    break;
                }
            }
            break;
        }
    }
    kfree(vhdr);
    nv_fwsec_pmu = pmu_tbl;
    if (!pmu_tbl || pmu_tbl + 4U > vbios_max) {
        if (nv_fwsec_src == 1U) nv_wr32(0x088050U, saved_nv20);
        return false;
    }

    /* Walk PMU table for entry type 0x85 (FWSEC) */
    nv_fwsec_step = 3;
    uint8_t pt_hdr[4] = {0, 0, 0, 0};
    nv_vbios_read_chunk(nv_fwsec_src, pmu_tbl, pt_hdr, 4);
    memcpy(&nv_fwsec_pt, pt_hdr, 4);
    uint8_t phdr = pt_hdr[1], plen = pt_hdr[2], pcnt = pt_hdr[3];
    uint32_t desc_off = 0;
    for (uint8_t idx = 0; idx < pcnt && plen >= 6 && pmu_tbl + phdr + (uint32_t)(idx + 1U) * plen <= vbios_max; idx++) {
        uint8_t pe[8];
        nv_vbios_read_chunk(nv_fwsec_src, pmu_tbl + phdr + (uint32_t)idx * plen, pe, 6);
        if (pe[0] == 0x85) {
            memcpy(&desc_off, pe + 2, 4);
            break;
        }
    }
    /* Fallback: if PMU table lookup missed 0x85, scan the 0xE0 partition directly for falcon_ucode_desc_v2
     * (hdr=0x003c0201, stored_sz == imem_load_sz + dmem_load_sz, dmem_off == imem_load_sz) */
    if (!desc_off && nv_vbios_e0_base && nv_vbios_img0_sz) {
        for (uint32_t scan = 0; scan + 60U <= 0x20000U; scan += 4U) {
            uint32_t w0 = 0;
            nv_vbios_read_raw(nv_fwsec_src, nv_vbios_e0_base + scan, &w0, 4);
            if ((w0 & 0xFFFFU) == 0x0201U && ((w0 >> 16) & 0xFFFFU) >= 60U) {
                uint32_t cand[15];
                nv_vbios_read_raw(nv_fwsec_src, nv_vbios_e0_base + scan, cand, sizeof(cand));
                uint32_t c_imem = cand[6], c_dmem_off = cand[10], c_dmem_sz = cand[12];
                if (c_imem > 0 && c_dmem_sz > 0 && c_imem + c_dmem_sz <= 0x40000U &&
                    c_dmem_off == c_imem && cand[1] == c_imem + c_dmem_sz) {
                    desc_off = nv_vbios_img0_sz + scan;
                    break;
                }
            }
        }
    }
    nv_fwsec_desc = desc_off;
    if (!desc_off || desc_off + 60U > vbios_max) {
        if (nv_fwsec_src == 1U) nv_wr32(0x088050U, saved_nv20);
        return false;
    }

    nv_fwsec_step = 4;
    struct {
        uint32_t hdr, stored_sz, uncomp_sz, virt_entry, if_off;
        uint32_t imem_phys, imem_load_sz, imem_virt, imem_sec_base, imem_sec_sz;
        uint32_t dmem_off, dmem_phys, dmem_load_sz, alt_imem, alt_dmem;
    } __attribute__((packed)) d2;
    nv_vbios_read_chunk(nv_fwsec_src, desc_off, &d2, sizeof(d2));
    uint16_t d_sz  = (uint16_t)((d2.hdr >> 16) & 0xFFFFU);
    uint8_t  d_ver = (uint8_t)((d2.hdr >> 8) & 0xFFU);
    uint32_t img_sz = d2.imem_load_sz + d2.dmem_load_sz;
    if (!(d2.hdr & 1U) || d_ver != 2 || img_sz == 0 ||
        desc_off + d_sz + img_sz > vbios_max || d2.dmem_off + d2.if_off + 16U > img_sz) {
        if (nv_fwsec_src == 1U) nv_wr32(0x088050U, saved_nv20);
        return false;
    }

    nv_fwsec_step = 5;
    size_t bl_sz = 0;
    uint8_t *acr_bl = nv_read_fw_file("/linux/lib/firmware/nvidia/tu102/acr/bl.bin", &bl_sz);
    if (!acr_bl || bl_sz < sizeof(struct nvfw_bin_hdr) + 24U) {
        if (acr_bl) kfree(acr_bl);
        if (nv_fwsec_src == 1U) nv_wr32(0x088050U, saved_nv20);
        return false;
    }
    const struct nvfw_bin_hdr *abh = (const struct nvfw_bin_hdr *)acr_bl;
    struct { uint32_t start_tag, dmem_off, code_off, code_sz, data_off, data_sz; } abld;
    if (abh->bin_magic != NVFW_BIN_MAGIC || abh->header_offset + sizeof(abld) > bl_sz ||
        abh->data_offset + abh->data_size > bl_sz) {
        kfree(acr_bl);
        if (nv_fwsec_src == 1U) nv_wr32(0x088050U, saved_nv20);
        return false;
    }
    memcpy(&abld, acr_bl + abh->header_offset, sizeof(abld));

    uint32_t npages = (img_sz + 4095U) / 4096U;
    uint64_t fw_pa = pmm_alloc_contig(npages);
    if (!fw_pa) {
        kfree(acr_bl);
        if (nv_fwsec_src == 1U) nv_wr32(0x088050U, saved_nv20);
        return false;
    }
    uint8_t *fw_va = (uint8_t *)P2V(fw_pa);
    memset(fw_va, 0, (size_t)npages * 4096U);
    nv_vbios_read_chunk(nv_fwsec_src, desc_off + d_sz, fw_va, img_sz);
    if (nv_fwsec_src == 1U)
        nv_wr32(0x088050U, saved_nv20);

    /* Patch DMEMMAPPER (id=4) with CMD_FRTS (0x15) + FRTS FB region */
    nv_fwsec_step = 6;
    uint8_t *dmem = fw_va + d2.dmem_off;
    uint8_t *if_hdr = dmem + d2.if_off;
    bool patched = false;
    if (if_hdr[0] == 1) {
        uint8_t ahdr = if_hdr[1], alen = if_hdr[2], acnt = if_hdr[3];
        for (uint8_t i = 0; i < acnt; i++) {
            uint32_t aid = 0, abase = 0;
            memcpy(&aid, if_hdr + ahdr + (size_t)i * alen, 4);
            memcpy(&abase, if_hdr + ahdr + (size_t)i * alen + 4, 4);
            if (aid == 4U && d2.dmem_off + abase + 64U <= img_sz) {
                uint32_t init_cmd = 0x15U; /* NVFW_FALCON_APPIF_DMEMMAPPER_CMD_FRTS */
                uint32_t cmd_in_off = 0;
                memcpy(&cmd_in_off, dmem + abase + 8, 4);
                memcpy(dmem + abase + 44, &init_cmd, 4);
                if (d2.dmem_off + cmd_in_off + 44U <= img_sz) {
                    struct {
                        uint32_t r_ver, r_hdr; uint64_t r_addr; uint32_t r_sz, r_flags;
                        uint32_t f_ver, f_hdr, f_addr, f_sz, f_type;
                    } __attribute__((packed)) fcmd;
                    fcmd.r_ver = 1; fcmd.r_hdr = 24; fcmd.r_addr = 0; fcmd.r_sz = 0; fcmd.r_flags = 2;
                    fcmd.f_ver = 1; fcmd.f_hdr = 20;
                    fcmd.f_addr = (uint32_t)(frts_offset >> 12);
                    fcmd.f_sz   = (uint32_t)(frts_size >> 12);
                    fcmd.f_type = 2; /* NVFW_FRTS_CMD_REGION_TYPE_FB */
                    memcpy(dmem + cmd_in_off, &fcmd, sizeof(fcmd));
                    patched = true;
                }
                break;
            }
        }
    }

    /* Flush CPU cache lines to DRAM before Falcon PHYS_NCOH DMA reads fw_pa */
    for (uint32_t off = 0; off < img_sz; off += 64U)
        __asm__ volatile("clflush (%0)" :: "r"(fw_va + off) : "memory");
    __asm__ volatile("sfence" ::: "memory");

    bool ok = false;
    uint32_t flcn_base = NV_PGSP_BASE;
    for (int attempt = 0; attempt < 2 && !ok; attempt++) {
        flcn_base = (attempt == 0) ? NV_PGSP_BASE : NV_PSEC_BASE;
        if (!patched || !nv_flcn_reset(flcn_base))
            continue;
        (void)abld;
        /* Load fwsec-frts directly into Falcon IMEM (non-sec + sec) and DMEM via PIO,
         * matching gm200_flcn_fw_load() direct PIO path and bypassing acr/bl.bin FBIF DMA! */
        nv_wr32(flcn_base + NV_FLCN_DMACTL, 0U);
        uint32_t non_sec_sz = (d2.imem_load_sz > d2.imem_sec_sz) ? (d2.imem_load_sz - d2.imem_sec_sz) : 0U;
        if (non_sec_sz > 0)
            nv_flcn_load_imem(flcn_base, d2.imem_phys, fw_va, non_sec_sz, false);
        if (d2.imem_sec_sz > 0)
            nv_flcn_load_imem(flcn_base, d2.imem_sec_base, fw_va + non_sec_sz, d2.imem_sec_sz, true);
        nv_flcn_load_dmem(flcn_base, d2.dmem_phys, fw_va + d2.dmem_off, d2.dmem_load_sz);
        nv_wr32(flcn_base + NV_FLCN_MAILBOX0, 0xCAFEBEEFU);
        nv_wr32(flcn_base + NV_FLCN_BOOTVEC, d2.imem_phys);
        nv_fwsec_step = 7;
        nv_flcn_start(flcn_base);
        nv_delay_ms(2);
        if (nv_rd32(flcn_base + NV_FLCN_CPUCTL) == 0U)
            nv_wr32(flcn_base + 0x130U, NV_FLCN_CPUCTL_STARTCPU);
        for (int i = 0; i < 500; i++) {
            if (nv_rd32(flcn_base + NV_FLCN_CPUCTL) & NV_FLCN_CPUCTL_HALTED) {
                nv_fwsec_err = nv_rd32(0x001400U + 0xEU * 4U) >> 16;
                uint32_t wlo = nv_rd32(NV_PFB_PRI_MMU_WPR2_ADDR_LO);
                uint32_t whi = nv_rd32(NV_PFB_PRI_MMU_WPR2_ADDR_HI);
                nv_fwsec_step = (nv_fwsec_err == 0 && whi > wlo) ? 9 : 8;
                ok = (nv_fwsec_err == 0 && whi > wlo);
                break;
            }
            nv_delay_ms(2);
        }
        if (!ok && nv_fwsec_step == 7) {
            nv_fwsec_err = nv_rd32(flcn_base + 0x04CU); /* IDLESTATE */
            nv_fwsec_pt  = nv_rd32(flcn_base + NV_FLCN_MAILBOX0);
        }
        if (nv_fwsec_step >= 8)
            break;
    }

    kfree(acr_bl);
    for (uint32_t p = 0; p < npages; p++)
        pmm_free(fw_pa + (uint64_t)p * 4096ULL);
    return ok;
}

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
    if (lh->data_dma_base + lh->data_size > bh->data_size || lh->data_size == 0)
        return false;
    uint8_t *dmem_copy = kmalloc(lh->data_size);
    if (!dmem_copy)
        return false;
    memcpy(dmem_copy, img + lh->data_dma_base, lh->data_size);

    uint32_t dmem_sign = 0;
    uint32_t meta_fuse = 0, meta_eng = 0, meta_ucode = 0;
    bool is_ampere_plus = (nv_gen >= NV_GEN_AMPERE && hs->metadata_size >= 12U &&
                           hs->metadata_offset + 12U <= fw_sz);
    if (is_ampere_plus) {
        memcpy(&meta_fuse,  fw + hs->metadata_offset + 0, 4);
        memcpy(&meta_eng,   fw + hs->metadata_offset + 4, 4);
        memcpy(&meta_ucode, fw + hs->metadata_offset + 8, 4);
    }

    if (hs->sig_prod_size > 0 && hs->patch_loc + 4 <= fw_sz &&
        hs->patch_sig + 4 <= fw_sz && hs->num_sig + 4 <= fw_sz) {
        uint32_t ploc = 0, psig = 0, cnt = 1;
        memcpy(&ploc, fw + hs->patch_loc, 4);
        memcpy(&psig, fw + hs->patch_sig, 4);
        memcpy(&cnt,  fw + hs->num_sig,   4);
        if (!cnt) cnt = 1;
        uint32_t sig_sz = hs->sig_prod_size / cnt;
        uint32_t sig_idx = 0;
        if (is_ampere_plus && cnt > 1 && meta_ucode > 0 && !nv_sim_mode) {
            uint32_t rf = nv_rd32(0x8241C0U + (meta_ucode - 1U) * 4U);
            uint32_t bit = 1U;
            while (rf) { bit <<= 1; rf >>= 1; }
            uint32_t sf = meta_fuse;
            while (bit && !(bit & sf & 1U)) {
                sig_idx += (sf & 1U);
                bit >>= 1;
                sf >>= 1;
            }
            if (sig_idx >= cnt) sig_idx = 0;
        }
        if (ploc >= lh->data_dma_base &&
            (ploc - lh->data_dma_base) + sig_sz <= lh->data_size &&
            hs->sig_prod_offset + psig + sig_idx * sig_sz + sig_sz <= fw_sz) {
            dmem_sign = ploc - lh->data_dma_base;
            memcpy(dmem_copy + dmem_sign, fw + hs->sig_prod_offset + psig + sig_idx * sig_sz, sig_sz);
        }
    }

    if (!nv_flcn_reset(NV_PSEC_BASE)) {
        kfree(dmem_copy);
        return false;
    }
    nv_wr32(NV_PSEC_BASE + 0x084U, nv_boot0);
    nv_wr32(NV_PSEC_BASE + NV_FLCN_DMACTL, 0U);
    nv_flcn_init_fbif(NV_PSEC_BASE);

    if (is_ampere_plus) {
        if (lh->num_apps > 0 && lh->apps[0].sec_code_size > 0 &&
            lh->apps[0].sec_code_off + lh->apps[0].sec_code_size <= bh->data_size)
            nv_flcn_load_imem(NV_PSEC_BASE, 0, img + lh->apps[0].sec_code_off, lh->apps[0].sec_code_size, true);
        nv_flcn_load_dmem(NV_PSEC_BASE, 0, dmem_copy, lh->data_size);
        kfree(dmem_copy);
        nv_wr32(NV_PSEC_BASE + 0x1180U, dmem_sign);  /* BROM_PARAADDR */
        nv_wr32(NV_PSEC_BASE + 0x11C0U, meta_eng);   /* BROM_ENGIDMASK */
        nv_wr32(NV_PSEC_BASE + 0x11C8U, meta_ucode); /* BROM_CURR_UCODE_ID */
        nv_wr32(NV_PSEC_BASE + 0x1184U, 1U);         /* MOD_SEL = RSA3K */
        nv_wr32(NV_PSEC_BASE + NV_FLCN_MAILBOX0, (uint32_t)(wpr_meta_pa & 0xFFFFFFFFULL));
        nv_wr32(NV_PSEC_BASE + NV_FLCN_MAILBOX1, (uint32_t)(wpr_meta_pa >> 32));
        nv_wr32(NV_PSEC_BASE + NV_FLCN_BOOTVEC, lh->apps[0].sec_code_off);
        nv_sec2_ctl = nv_rd32(NV_PSEC_BASE + NV_FLCN_CPUCTL);
        nv_flcn_start(NV_PSEC_BASE);
    } else {
        if (lh->non_sec_code_size > 0 && lh->non_sec_code_off + lh->non_sec_code_size <= bh->data_size)
            nv_flcn_load_imem(NV_PSEC_BASE, lh->non_sec_code_off, img + lh->non_sec_code_off, lh->non_sec_code_size, false);
        for (uint32_t a = 0; a < lh->num_apps && a < 4; a++) {
            if (lh->apps[a].sec_code_size > 0 &&
                lh->apps[a].sec_code_off + lh->apps[a].sec_code_size <= bh->data_size)
                nv_flcn_load_imem(NV_PSEC_BASE, lh->apps[a].sec_code_off,
                                  img + lh->apps[a].sec_code_off, lh->apps[a].sec_code_size, true);
        }
        nv_flcn_load_dmem(NV_PSEC_BASE, 0, dmem_copy, lh->data_size);
        kfree(dmem_copy);

        nv_wr32(NV_PSEC_BASE + NV_FLCN_MAILBOX0, (uint32_t)(wpr_meta_pa & 0xFFFFFFFFULL));
        nv_wr32(NV_PSEC_BASE + NV_FLCN_MAILBOX1, (uint32_t)(wpr_meta_pa >> 32));
        nv_wr32(NV_PSEC_BASE + NV_FLCN_BOOTVEC, lh->non_sec_code_off);
        nv_sec2_ctl = nv_rd32(NV_PSEC_BASE + NV_FLCN_CPUCTL);
        nv_flcn_start(NV_PSEC_BASE);
    }

    if (!nv_sim_mode)
        nv_delay_ms(2); /* Let Falcon clear HALTED bit before polling */
    for (int i = 0; i < 500; i++) {
        uint32_t ctl = nv_rd32(NV_PSEC_BASE + NV_FLCN_CPUCTL);
        if (ctl & NV_FLCN_CPUCTL_HALTED) {
            nv_sec2_ctl = ctl;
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

static uint32_t nv_gsp_poll_msgq(void);

/* ---- Milestone 4: Lockless GSP-RM RPC + RM_ALLOC / RM_CONTROL ---- */
static void nv_gsp_send_rpc(uint32_t function, const void *payload, uint32_t payload_len)
{
    if (!nv_cmdq_va)
        return;
    /* Drain completed msgq replies so GSP-RM's 63-slot status queue never fills up */
    if (nv_gsp_init_done) {
        for (int d = 0; d < 16 && nv_gsp_poll_msgq() != 0; d++)
            ;
    }
    struct gsp_queue_tx_hdr *tx = (struct gsp_queue_tx_hdr *)nv_cmdq_va;
    uint32_t total_msg = (uint32_t)(sizeof(struct gsp_msg_header) + sizeof(struct gsp_rpc_header) + payload_len);
    uint32_t elem_cnt = (total_msg + GSP_PAGE_SIZE - 1U) / GSP_PAGE_SIZE;
    uint32_t wp = tx->write_ptr % (GSP_QUEUE_PAGES - 1U);
    uint8_t *slot = nv_cmdq_va + (1U + wp) * GSP_PAGE_SIZE;
    memset(slot, 0, (size_t)elem_cnt * GSP_PAGE_SIZE);

    struct gsp_msg_header *mh = (struct gsp_msg_header *)slot;
    struct gsp_rpc_header *rh = (struct gsp_rpc_header *)(slot + sizeof(*mh));
    mh->sequence = nv_rpc_seq++;
    mh->elem_count = elem_cnt;
    rh->header_version = (3U << 24);
    rh->signature = GSP_MSG_HDR_MAGIC;
    rh->length = (uint32_t)(sizeof(*rh) + payload_len);
    rh->function = function;
    rh->rpc_result = 0xFFFFFFFFU;
    rh->rpc_result_private = 0xFFFFFFFFU;
    rh->sequence = 0U;
    if (payload && payload_len)
        memcpy(slot + sizeof(*mh) + sizeof(*rh), payload, payload_len);

    uint64_t csum64 = 0;
    const uint64_t *w64 = (const uint64_t *)slot;
    size_t nw64 = ((size_t)elem_cnt * GSP_PAGE_SIZE) / sizeof(uint64_t);
    for (size_t i = 0; i < nw64; i++)
        csum64 ^= w64[i];
    mh->checksum = (uint32_t)(csum64 >> 32) ^ (uint32_t)(csum64 & 0xFFFFFFFFU);

    for (size_t off = 0; off < (size_t)elem_cnt * GSP_PAGE_SIZE; off += 64U)
        __asm__ volatile("clflush (%0)" :: "r"(slot + off) : "memory");
    __asm__ volatile("sfence" ::: "memory");
    tx->write_ptr = (wp + elem_cnt) % (GSP_QUEUE_PAGES - 1U);
    __asm__ volatile("clflush (%0); sfence" :: "r"(tx) : "memory");
    nv_wr32(NV_PGSP_QUEUE_HEAD(0), 0U);
}

static int nv_gsp_rm_alloc(uint32_t h_root, uint32_t h_parent, uint32_t h_new, uint32_t h_class,
                           const void *params, uint32_t params_sz)
{
    if (!nv_gsp_init_done)
        return -1;
    uint8_t buf[512];
    if (sizeof(struct gsp_rm_alloc_req) + params_sz > sizeof(buf))
        return -22;
    struct gsp_rm_alloc_req *req = (struct gsp_rm_alloc_req *)buf;
    memset(req, 0, sizeof(*req));
    req->h_root = h_root;
    req->h_parent = h_parent;
    req->h_object_new = h_new;
    req->h_class = h_class;
    req->params_size = params_sz;
    if (params && params_sz)
        memcpy(buf + sizeof(*req), params, params_sz);
    nv_gsp_send_rpc(NV_VGPU_MSG_FUNCTION_GSP_RM_ALLOC, buf, (uint32_t)(sizeof(*req) + params_sz));
    return 0;
}

static int nv_gsp_rm_control(uint32_t h_client, uint32_t h_object, uint32_t cmd,
                             const void *params, uint32_t params_sz)
{
    if (!nv_gsp_init_done)
        return -1;
    static uint8_t buf[2048];
    if (sizeof(struct gsp_rm_ctrl_req) + params_sz > sizeof(buf))
        return -22;
    struct gsp_rm_ctrl_req *req = (struct gsp_rm_ctrl_req *)buf;
    memset(req, 0, sizeof(*req));
    req->h_client = h_client;
    req->h_object = h_object;
    req->cmd = cmd;
    req->params_size = params_sz;
    if (params && params_sz)
        memcpy(buf + sizeof(*req), params, params_sz);
    nv_gsp_send_rpc(NV_VGPU_MSG_FUNCTION_GSP_RM_CONTROL, buf, (uint32_t)(sizeof(*req) + params_sz));
    return 0;
}

static uint32_t nv_gsp_rm_alloc_sync(uint32_t h_root, uint32_t h_parent, uint32_t h_new, uint32_t h_class,
                                     const void *params, uint32_t params_sz)
{
    if (!nv_gsp_init_done)
        return 0xFFFFFFFFU;
    if (nv_gsp_rm_alloc(h_root, h_parent, h_new, h_class, params, params_sz) != 0)
        return 0xFFFFFFFEU;
    if (nv_sim_mode)
        return 0U;
    for (int i = 0; i < 8000; i++) {
        struct gsp_queue_tx_hdr *gsp_tx = (struct gsp_queue_tx_hdr *)nv_msgq_va;
        struct gsp_queue_rx_hdr *cpu_rx = (struct gsp_queue_rx_hdr *)(nv_cmdq_va + 32);
        __asm__ volatile("lfence" ::: "memory");
        uint32_t wp = gsp_tx->write_ptr % (GSP_QUEUE_PAGES - 1U);
        uint32_t rp = cpu_rx->read_ptr % (GSP_QUEUE_PAGES - 1U);
        if (wp != rp) {
            uint8_t *slot = nv_msgq_va + (1U + rp) * GSP_PAGE_SIZE;
            struct gsp_msg_header *mh = (struct gsp_msg_header *)slot;
            struct gsp_rpc_header *rh = (struct gsp_rpc_header *)(slot + sizeof(*mh));
            if (rh->signature == GSP_MSG_HDR_MAGIC &&
                rh->function == NV_VGPU_MSG_FUNCTION_GSP_RM_ALLOC &&
                rh->length >= sizeof(*rh) + sizeof(struct gsp_rm_alloc_req)) {
                struct gsp_rm_alloc_req *rep = (struct gsp_rm_alloc_req *)(slot + sizeof(*mh) + sizeof(*rh));
                uint32_t st = rep->status;
                uint32_t obj = rep->h_object_new;
                uint32_t step = mh->elem_count ? mh->elem_count : 1U;
                __asm__ volatile("sfence" ::: "memory");
                cpu_rx->read_ptr = (rp + step) % (GSP_QUEUE_PAGES - 1U);
                __asm__ volatile("clflush (%0); sfence" :: "r"(cpu_rx) : "memory");
                if (obj == h_new)
                    return st ? st : rh->rpc_result;
                continue;
            }
            if (rh->signature == GSP_MSG_HDR_MAGIC &&
                rh->function == NV_VGPU_MSG_FUNCTION_GSP_RM_ALLOC &&
                rh->rpc_result != 0U) {
                uint32_t rr = rh->rpc_result;
                uint32_t step = mh->elem_count ? mh->elem_count : 1U;
                __asm__ volatile("sfence" ::: "memory");
                cpu_rx->read_ptr = (rp + step) % (GSP_QUEUE_PAGES - 1U);
                __asm__ volatile("clflush (%0); sfence" :: "r"(cpu_rx) : "memory");
                return 0xEE000000U | (rr & 0xFFFFFFU);
            }
            nv_gsp_poll_msgq();
            continue;
        }
        nv_delay_ms(1);
    }
    return 0xFFFFFF92U; /* -110 timeout */
}

static uint32_t nv_gsp_rm_free_sync(uint32_t h_root, uint32_t h_obj)
{
    if (!nv_gsp_init_done || !nv_msgq_va || !nv_cmdq_va)
        return 0xFFFFFFFFU;
    /* Exact 16-byte rpc_free_v03_00 (NVOS00_PARAMETERS): hRoot, hObjectParent=0, hObjectOld, status */
    uint32_t req[4] = { h_root, 0U, h_obj, 0U };
    nv_gsp_send_rpc(NV_VGPU_MSG_FUNCTION_FREE, req, sizeof(req));
    if (nv_sim_mode)
        return 0U;
    for (int i = 0; i < 2000; i++) {
        struct gsp_queue_tx_hdr *gsp_tx = (struct gsp_queue_tx_hdr *)nv_msgq_va;
        struct gsp_queue_rx_hdr *cpu_rx = (struct gsp_queue_rx_hdr *)(nv_cmdq_va + 32);
        __asm__ volatile("lfence" ::: "memory");
        uint32_t wp = gsp_tx->write_ptr % (GSP_QUEUE_PAGES - 1U);
        uint32_t rp = cpu_rx->read_ptr % (GSP_QUEUE_PAGES - 1U);
        if (wp != rp) {
            uint8_t *slot = nv_msgq_va + (1U + rp) * GSP_PAGE_SIZE;
            struct gsp_msg_header *mh = (struct gsp_msg_header *)slot;
            struct gsp_rpc_header *rh = (struct gsp_rpc_header *)(slot + sizeof(*mh));
            if (rh->signature == GSP_MSG_HDR_MAGIC && rh->function == NV_VGPU_MSG_FUNCTION_FREE) {
                uint32_t st = rh->rpc_result;
                if (rh->length >= sizeof(*rh) + 16U) {
                    const uint32_t *rep = (const uint32_t *)(slot + sizeof(*mh) + sizeof(*rh));
                    if (rep[3] != 0U)
                        st = rep[3];
                }
                uint32_t step = mh->elem_count ? mh->elem_count : 1U;
                __asm__ volatile("sfence" ::: "memory");
                cpu_rx->read_ptr = (rp + step) % (GSP_QUEUE_PAGES - 1U);
                __asm__ volatile("clflush (%0); sfence" :: "r"(cpu_rx) : "memory");
                return st;
            }
            nv_gsp_poll_msgq();
            continue;
        }
        nv_delay_ms(1);
    }
    return 0xFFFFFF92U;
}

static uint32_t nv_gsp_rm_control_sync(uint32_t h_client, uint32_t h_object, uint32_t cmd,
                                       void *params, uint32_t params_sz)
{
    if (!nv_gsp_init_done || !nv_msgq_va || !nv_cmdq_va)
        return 0xFFFFFFFFU;
    if (nv_gsp_rm_control(h_client, h_object, cmd, params, params_sz) != 0)
        return 0xFFFFFFFEU;
    if (nv_sim_mode)
        return 0U;
    for (int i = 0; i < 1000; i++) {
        struct gsp_queue_tx_hdr *gsp_tx = (struct gsp_queue_tx_hdr *)nv_msgq_va;
        struct gsp_queue_rx_hdr *cpu_rx = (struct gsp_queue_rx_hdr *)(nv_cmdq_va + 32);
        __asm__ volatile("lfence" ::: "memory");
        uint32_t wp = gsp_tx->write_ptr % (GSP_QUEUE_PAGES - 1U);
        uint32_t rp = cpu_rx->read_ptr % (GSP_QUEUE_PAGES - 1U);
        if (wp != rp) {
            uint8_t *slot = nv_msgq_va + (1U + rp) * GSP_PAGE_SIZE;
            struct gsp_msg_header *mh = (struct gsp_msg_header *)slot;
            struct gsp_rpc_header *rh = (struct gsp_rpc_header *)(slot + sizeof(*mh));
            if (rh->signature == GSP_MSG_HDR_MAGIC &&
                rh->function == NV_VGPU_MSG_FUNCTION_GSP_RM_CONTROL &&
                rh->length >= sizeof(*rh) + sizeof(struct gsp_rm_ctrl_req)) {
                struct gsp_rm_ctrl_req *rep = (struct gsp_rm_ctrl_req *)(slot + sizeof(*mh) + sizeof(*rh));
                uint32_t st = rep->status;
                uint32_t rcmd = rep->cmd;
                if (rcmd == cmd && st == 0 && params && params_sz &&
                    rh->length >= sizeof(*rh) + sizeof(struct gsp_rm_ctrl_req) + params_sz) {
                    memcpy(params, slot + sizeof(*mh) + sizeof(*rh) + sizeof(struct gsp_rm_ctrl_req), params_sz);
                }
                uint32_t step = mh->elem_count ? mh->elem_count : 1U;
                __asm__ volatile("sfence" ::: "memory");
                cpu_rx->read_ptr = (rp + step) % (GSP_QUEUE_PAGES - 1U);
                __asm__ volatile("clflush (%0); sfence" :: "r"(cpu_rx) : "memory");
                if (rcmd == cmd)
                    return st ? st : rh->rpc_result;
                continue;
            }
            if (rh->signature == GSP_MSG_HDR_MAGIC &&
                rh->function == NV_VGPU_MSG_FUNCTION_GSP_RM_CONTROL &&
                rh->rpc_result != 0U) {
                uint32_t rr = rh->rpc_result;
                uint32_t step = mh->elem_count ? mh->elem_count : 1U;
                __asm__ volatile("sfence" ::: "memory");
                cpu_rx->read_ptr = (rp + step) % (GSP_QUEUE_PAGES - 1U);
                __asm__ volatile("clflush (%0); sfence" :: "r"(cpu_rx) : "memory");
                return 0xEE000000U | (rr & 0xFFFFFFU);
            }
            nv_gsp_poll_msgq();
            continue;
        }
        nv_delay_ms(1);
    }
    return 0xFFFFFF92U; /* -110 timeout */
}

static void nv_poll_irq_ack(void)
{
    if (nv_sim_mode || !nv_bar0)
        return;
    uint32_t gsp_irq = nv_rd32(NV_PGSP_BASE + NV_FLCN_IRQSTAT);
    if (gsp_irq) {
        nv_wr32(NV_PGSP_BASE + NV_FLCN_IRQSCLR, gsp_irq);
        nv_irq_count++;
    }
}

/* Restore Turing+ BAR1 (0xB80F40) to UEFI GOP physical linear VRAM mode so the live framebuffer at BAR1 never freezes */
static void nv_bar1_restore_physical(void)
{
    if (nv_sim_mode || !nv_bar0)
        return;
    nv_bar1_blk_post = nv_rd32(0xB80F40U);
    nv_wr32(0xB80F40U, nv_bar1_blk_pre & ~0x80000000U);
    for (int t = 0; t < 200; t++) {
        if (!(nv_rd32(0xB80F50U) & 0x3U))
            break;
        nv_delay_ms(1);
    }
    nv_bar1_blk_now = nv_rd32(0xB80F40U);
    if (fb_width() > 0 && fb_height() > 0)
        fb_blit((struct rect){0, 0, fb_width(), fb_height()});
}

static void nv_gsp_init_rm_hierarchy(void)
{
    if (!nv_gsp_init_done)
        return;
    nv_vmm_init();
    /* Acknowledge SWGEN0 (0x110004) after GSP_INIT_DONE */
    if (!nv_sim_mode && nv_bar0)
        nv_wr32(NV_PGSP_BASE + NV_FLCN_IRQSCLR, 0x00000040U);
    struct gsp_root_alloc_params root_p;
    memset(&root_p, 0, sizeof(root_p));
    root_p.h_client = nv_h_client;
    root_p.process_id = 0xFFFFFFFFU;
    nv_rm_st_cli = nv_gsp_rm_alloc_sync(nv_h_client, nv_h_client, nv_h_client,
                                        NV01_ROOT_CLIENT, &root_p, sizeof(root_p));

    struct gsp_device_alloc_params dev_p;
    memset(&dev_p, 0, sizeof(dev_p));
    dev_p.h_client_share = nv_h_client;
    nv_rm_st_dev = nv_gsp_rm_alloc_sync(nv_h_client, nv_h_client, nv_h_device,
                                        NV01_DEVICE_0, &dev_p, sizeof(dev_p));

    struct gsp_subdevice_alloc_params sub_p;
    memset(&sub_p, 0, sizeof(sub_p));
    nv_rm_st_sub = nv_gsp_rm_alloc_sync(nv_h_client, nv_h_device, nv_h_subdevice,
                                        NV20_SUBDEVICE_0, &sub_p, sizeof(sub_p));

    /* Exact r535_mmu_promote_vmm(): FERMI_VASPACE_A (index=0, flags=0) + COPY_SERVER_RESERVED_PDES */
    struct gsp_vaspace_alloc_params vas_p;
    memset(&vas_p, 0, sizeof(vas_p));
    vas_p.index = 0U; /* NV_VASPACE_ALLOCATION_INDEX_GPU_NEW */
    nv_rm_st_vas = nv_gsp_rm_alloc_sync(nv_h_client, nv_h_device, nv_h_vaspace,
                                        FERMI_VASPACE_A, &vas_p, sizeof(vas_p));
    if (nv_rm_st_vas == 0U && nv_vmm_pd3_pa && nv_vmm_pd2_pa && nv_vmm_pd1_pa) {
        struct gsp_vaspace_copy_pdes_params pdes;
        memset(&pdes, 0, sizeof(pdes));
        pdes.page_size = 0x20000000ULL;
        pdes.virt_addr_lo = 0x20000000ULL;
        pdes.virt_addr_hi = 0x3FFFFFFFULL;
        pdes.num_levels_to_copy = 3U;
        pdes.levels[0].phys_address = nv_vmm_pd3_pa;
        pdes.levels[0].size = 0x20ULL;
        pdes.levels[0].aperture = 2U; /* GMMU_APERTURE_SYS_COH */
        pdes.levels[0].page_shift = 0x2FU;
        pdes.levels[1].phys_address = nv_vmm_pd2_pa;
        pdes.levels[1].size = 0x1000ULL;
        pdes.levels[1].aperture = 2U;
        pdes.levels[1].page_shift = 0x26U;
        pdes.levels[2].phys_address = nv_vmm_pd1_pa;
        pdes.levels[2].size = 0x1000ULL;
        pdes.levels[2].aperture = 2U;
        pdes.levels[2].page_shift = 0x1DU;
        nv_rm_st_pdes = nv_gsp_rm_control_sync(nv_h_client, nv_h_vaspace,
                                               NV90F1_CTRL_CMD_VASPACE_COPY_SERVER_RESERVED_PDES,
                                               &pdes, sizeof(pdes));
    }
    nv_poll_irq_ack();
    nv_rm_objects_ready = true;
}

/* Dump GSP MAILBOX0/1, CMDQ/MSGQ headers, and raw LibOS LOGINIT/LOGRM hex records into /proc/nvlog */
static void nv_dump_gsp_logs(void)
{
    static char out[110592]; /* /proc/nv (<=16 KiB read cap) + this (108 KiB) must stay under persist.c's 131072 byte buffer */
    size_t pos = 0;
    uint32_t mb0 = nv_sim_mode ? 0 : nv_rd32(NV_PGSP_BASE + NV_FLCN_MAILBOX0);
    uint32_t mb1 = nv_sim_mode ? 0 : nv_rd32(NV_PGSP_BASE + NV_FLCN_MAILBOX1);
    pos += (size_t)ksnprintf(out + pos, sizeof(out) - pos,
        "GSP MBOX0=0x%08x MBOX1=0x%08x\n", mb0, mb1);
    if (nv_cmdq_va && pos + 256 < sizeof(out)) {
        const uint32_t *cw = (const uint32_t *)nv_cmdq_va;
        const uint32_t *s0 = (const uint32_t *)(nv_cmdq_va + GSP_PAGE_SIZE);
        const uint32_t *s2 = (const uint32_t *)(nv_cmdq_va + 3U * GSP_PAGE_SIZE);
        uint32_t qh = nv_sim_mode ? 0 : nv_rd32(NV_PGSP_QUEUE_HEAD(0));
        uint32_t qt = nv_sim_mode ? 0 : nv_rd32(NV_PGSP_QUEUE_TAIL(0));
        uint32_t is = nv_sim_mode ? 0 : nv_rd32(NV_PGSP_BASE + NV_FLCN_IRQSTAT);
        uint32_t ra = nv_sim_mode ? 0 : nv_rd32(NV_PGSP_BASE + 0x1240U);
        pos += (size_t)ksnprintf(out + pos, sizeof(out) - pos,
            "GSP REGS  : qhead=0x%08x qtail=0x%08x irqstat=0x%08x riscv_act=0x%08x\n"
            "BAR1_BLK  : pre=0x%08x post=0x%08x now=0x%08x\n"
            "GOLDEN/HW : gch=0x%x gprom=0x%x g3d=0x%x | gr_st=0x%08x fe_esr=0x%08x db_en=0x%08x uput_rb=%u\n"
            "CH_ENG    : 3d=0x%x ce=0x%x(i=%u) 2d=0x%x i2m=0x%x comp=0x%x | trap_a=0x%08x trap_d=0x%08x cls_err=0x%08x code=0x%x\n"
            "MMU/INST  : inst_pdb=0x%llx fault_va=0x%llx fault_info=0x%08x fault_st=0x%08x\n"
            "CMDQ[0..8]: %08x %08x %08x %08x %08x %08x %08x %08x | rx=%08x\n"
            "CMDQ_S0   : csum=%08x seq=%u ec=%u | ver=%08x sig=%08x len=%u fn=%u\n"
            "CMDQ_S2   : csum=%08x seq=%u ec=%u | ver=%08x sig=%08x len=%u fn=%u\n",
            qh, qt, is, ra,
            nv_bar1_blk_pre, nv_bar1_blk_post, nv_bar1_blk_now,
            nv_rm_st_gch, nv_rm_st_gprom, nv_rm_st_g3d,
            nv_diag_pgraph_st, nv_diag_fe_esr, nv_diag_db_en, nv_diag_userd_put_rb,
            nv_diag_st_3d, nv_diag_st_copy, nv_diag_ce_inst, nv_diag_st_2d, nv_diag_st_i2m, nv_diag_st_comp,
            nv_diag_trap_addr, nv_diag_trap_data, nv_diag_cls_err, (nv_diag_cls_err >> 16) & 0xffffU,
            (unsigned long long)nv_diag_inst_pdb, (unsigned long long)nv_diag_fault_addr,
            nv_diag_fault_info, nv_diag_fault_st,
            cw[0], cw[1], cw[2], cw[3], cw[4], cw[5], cw[6], cw[7], cw[8],
            s0[8], s0[9], s0[10], s0[12], s0[13], s0[14], s0[15],
            s2[8], s2[9], s2[10], s2[12], s2[13], s2[14], s2[15]);
    }
    if (nv_msgq_va && pos + 320 < sizeof(out)) {
        const uint32_t *mw = (const uint32_t *)nv_msgq_va;
        pos += (size_t)ksnprintf(out + pos, sizeof(out) - pos,
            "MSGQ[0..8]: %08x %08x %08x %08x %08x %08x %08x %08x | rx=%08x\n",
            mw[0], mw[1], mw[2], mw[3], mw[4], mw[5], mw[6], mw[7], mw[8]);
        /* Dump the latest 10 MSGQ slots so we always see the final replies & async events (MMU fault / Xid) */
        uint32_t mwp = mw[4] % (GSP_QUEUE_PAGES - 1U);
        uint32_t start_s = (mwp > 10U) ? (mwp - 10U) : 0U;
        for (uint32_t s = start_s; s < mwp && pos + 80 < sizeof(out); s++) {
            const uint32_t *ms = (const uint32_t *)(nv_msgq_va + (1U + s) * GSP_PAGE_SIZE);
            if (ms[13] == GSP_MSG_HDR_MAGIC) {
                pos += (size_t)ksnprintf(out + pos, sizeof(out) - pos,
                    "MSGQ_S%u   : seq=%u ec=%u fn=0x%x len=%u res=0x%x resp=0x%x\n",
                    s, ms[9], ms[10], ms[15], ms[14], ms[16], ms[17]);
                if (ms[15] == 0x1006U && ms[14] > 44U && pos + 140 < sizeof(out)) {
                    const char *xstr = (const char *)(nv_msgq_va + (1U + s) * GSP_PAGE_SIZE + 88U);
                    pos += (size_t)ksnprintf(out + pos, sizeof(out) - pos,
                        "  XID(%u) : %.100s\n", ms[20], xstr);
                } else if (ms[15] == 0x1004U && pos + 96 < sizeof(out)) {
                    pos += (size_t)ksnprintf(out + pos, sizeof(out) - pos,
                        "  RC_EV   : w0=0x%x w1=0x%x chid=%u type=%u lvl=%u\n",
                        ms[20], ms[21], ms[22], ms[23], ms[24]);
                }
            }
        }
    }
    if (!nv_sim_mode && nv_push_seq)
        pos = nv_push_dump(out, pos, sizeof(out));
    const uint64_t pas[2] = { nv_logrm_pa, nv_loginit_pa };
    const char *tags[2] = { "LOGRM", "LOGINIT" };
    const uint32_t pte_end[2] = { 65U, 17U };
    const uint32_t max_q[2] = { 32768U, 8192U };
    for (int b = 0; b < 2; b++) {
        if (!pas[b] || pos + 128 >= sizeof(out)) continue;
        const uint64_t *q = (const uint64_t *)P2V(pas[b]);
        uint64_t put = q[0];
        /* Find first non-zero qword after PTE array */
        uint32_t first = pte_end[b];
        while (first < max_q[b] && q[first] == 0ULL) first++;
        pos += (size_t)ksnprintf(out + pos, sizeof(out) - pos,
            "--- %s put=0x%lx first_off=0x%x ---\n", tags[b], (unsigned long)put, first * 8U);
        uint32_t nwords = (b == 0) ? 24U : 16U;
        for (uint32_t i = 0; i < nwords && first + i < max_q[b] && pos + 24 < sizeof(out); i++) {
            pos += (size_t)ksnprintf(out + pos, sizeof(out) - pos, "%016lx%s",
                (unsigned long)q[first + i], ((i & 3U) == 3U || i + 1U == nwords) ? "\n" : " ");
        }
        /* Also dump tail of LOGRM right before put (put is in BYTES, not qwords!) */
        uint32_t put_q = (uint32_t)(put / 8ULL);
        if (b == 0 && put_q > 24U && pte_end[0] + put_q <= max_q[0] && pos + 64 < sizeof(out)) {
            uint32_t tail_start = pte_end[0] + put_q - 24U;
            pos += (size_t)ksnprintf(out + pos, sizeof(out) - pos, "--- LOGRM_TAIL off=0x%x ---\n", tail_start * 8U);
            for (uint32_t i = 0; i < 24U && tail_start + i < max_q[0] && pos + 24 < sizeof(out); i++) {
                pos += (size_t)ksnprintf(out + pos, sizeof(out) - pos, "%016lx%s",
                    (unsigned long)q[tail_start + i], ((i & 3U) == 3U || i + 1U == 24U) ? "\n" : " ");
            }
        }
    }
    out[pos] = '\0';
    vfs_write_file("/proc/nvlog", out, pos);
}

static uint32_t nv_bl_app_version = 0;

static uint64_t nv_libos_id8(const char *name)
{
    uint64_t id = 0;
    for (int i = 0; i < 8 && name[i]; i++)
        id = (id << 8) | (uint8_t)name[i];
    return id;
}

static void nv_create_pte_array(uint64_t *ptes, uint64_t pa, size_t size)
{
    size_t pages = (size + GSP_PAGE_SIZE - 1U) / GSP_PAGE_SIZE;
    for (size_t i = 0; i < pages; i++)
        ptes[i] = pa + (uint64_t)i * GSP_PAGE_SIZE;
}

/* Execute GSP-RM 535.113.01 CPU sequencer opcodes (NV_VGPU_MSG_EVENT_GSP_RUN_CPU_SEQUENCER = 0x1002) */
static void nv_gsp_run_cpu_sequencer(struct gsp_run_cpu_seq_req *seq)
{
    if (!seq || seq->cmd_index == 0 || seq->cmd_index > 1024U)
        return;
    nv_seq_cmds = seq->cmd_index;
    uint32_t ptr = 0;
    while (ptr < seq->cmd_index) {
        uint32_t op = seq->command_buffer[ptr++];
        nv_seq_last_op = op;
        switch (op) {
        case GSP_SEQ_BUF_OPCODE_REG_WRITE:
            if (ptr + 2U > seq->cmd_index) return;
            nv_wr32(seq->command_buffer[ptr], seq->command_buffer[ptr + 1U]);
            ptr += 2U;
            break;
        case GSP_SEQ_BUF_OPCODE_REG_MODIFY:
            if (ptr + 3U > seq->cmd_index) return;
            nv_wr32(seq->command_buffer[ptr],
                    (nv_rd32(seq->command_buffer[ptr]) & ~seq->command_buffer[ptr + 1U]) |
                    (seq->command_buffer[ptr + 2U] & seq->command_buffer[ptr + 1U]));
            ptr += 3U;
            break;
        case GSP_SEQ_BUF_OPCODE_REG_POLL: {
            if (ptr + 5U > seq->cmd_index) return;
            uint32_t addr = seq->command_buffer[ptr];
            uint32_t mask = seq->command_buffer[ptr + 1U];
            uint32_t val  = seq->command_buffer[ptr + 2U];
            uint32_t usec = seq->command_buffer[ptr + 3U] ? seq->command_buffer[ptr + 3U] : 4000000U;
            uint32_t ms = (usec + 999U) / 1000U;
            if (ms > 4000U) ms = 4000U;
            (void)nv_rd32(addr);
            bool hit = false;
            for (uint32_t t = 0; t < ms; t++) {
                if ((nv_rd32(addr) & mask) == val) { hit = true; break; }
                nv_delay_ms(1);
            }
            if (!hit) nv_seq_timeouts++;
            ptr += 5U;
            break;
        }
        case GSP_SEQ_BUF_OPCODE_DELAY_US: {
            if (ptr + 1U > seq->cmd_index) return;
            uint32_t ms = (seq->command_buffer[ptr] + 999U) / 1000U;
            if (ms == 0) ms = 1U;
            if (ms > 1000U) ms = 1000U;
            nv_delay_ms(ms);
            ptr += 1U;
            break;
        }
        case GSP_SEQ_BUF_OPCODE_REG_STORE:
            if (ptr + 2U > seq->cmd_index) return;
            if (seq->command_buffer[ptr + 1U] < 8U)
                seq->reg_save_area[seq->command_buffer[ptr + 1U]] = nv_rd32(seq->command_buffer[ptr]);
            ptr += 2U;
            break;
        case GSP_SEQ_BUF_OPCODE_CORE_RESET:
            nv_flcn_reset(NV_PGSP_BASE);
            nv_wr32(NV_PGSP_BASE + 0x624U, nv_rd32(NV_PGSP_BASE + 0x624U) | 0x80U);
            nv_wr32(NV_PGSP_BASE + 0x10CU, 0U);
            break;
        case GSP_SEQ_BUF_OPCODE_CORE_START:
            if (nv_rd32(NV_PGSP_BASE + 0x100U) & 0x40U)
                nv_wr32(NV_PGSP_BASE + 0x130U, 0x02U);
            else
                nv_wr32(NV_PGSP_BASE + 0x100U, 0x02U);
            break;
        case GSP_SEQ_BUF_OPCODE_CORE_WAIT_FOR_HALT: {
            bool halted = false;
            for (int t = 0; t < 2000; t++) {
                if (nv_rd32(NV_PGSP_BASE + 0x100U) & 0x10U) { halted = true; break; }
                nv_delay_ms(1);
            }
            if (!halted) nv_seq_timeouts++;
            break;
        }
        case GSP_SEQ_BUF_OPCODE_CORE_RESUME: {
            nv_flcn_reset(NV_PGSP_BASE);
            nv_wr32(NV_PGSP_BASE + NV_FLCN_MAILBOX0, (uint32_t)(nv_libos_pa & 0xFFFFFFFFULL));
            nv_wr32(NV_PGSP_BASE + NV_FLCN_MAILBOX1, (uint32_t)(nv_libos_pa >> 32));
            nv_flcn_start(NV_PSEC_BASE);
            bool resumed = false;
            for (int t = 0; t < 2000; t++) {
                if (nv_rd32(0x1180F8U) & 0x04000000U) { resumed = true; break; }
                nv_delay_ms(1);
            }
            if (!resumed) nv_seq_timeouts++;
            nv_seq_sec2_mb0 = nv_rd32(NV_PSEC_BASE + NV_FLCN_MAILBOX0);
            nv_wr32(NV_PGSP_BASE + 0x080U, nv_bl_app_version);
            break;
        }
        default:
            return;
        }
    }
}

/* Poll GSP msgq for RPC replies (e.g. GSP_INIT_DONE = 0x1001, RUN_CPU_SEQUENCER = 0x1002) */
static uint32_t nv_gsp_poll_msgq(void)
{
    if (!nv_msgq_va || !nv_cmdq_va)
        return 0;
    struct gsp_queue_tx_hdr *gsp_tx = (struct gsp_queue_tx_hdr *)nv_msgq_va;
    struct gsp_queue_rx_hdr *cpu_rx = (struct gsp_queue_rx_hdr *)(nv_cmdq_va + 32);
    struct gsp_queue_rx_hdr *msg_rx = (struct gsp_queue_rx_hdr *)(nv_msgq_va + 32);
    __asm__ volatile("lfence" ::: "memory");
    uint32_t wp = gsp_tx->write_ptr % (GSP_QUEUE_PAGES - 1U);
    uint32_t rp = cpu_rx->read_ptr % (GSP_QUEUE_PAGES - 1U);
    if (wp == rp)
        return 0;
    uint8_t *slot = nv_msgq_va + (1U + rp) * GSP_PAGE_SIZE;
    struct gsp_msg_header *mh = (struct gsp_msg_header *)slot;
    struct gsp_rpc_header *rh = (struct gsp_rpc_header *)(slot + sizeof(*mh));
    uint32_t fn = (rh->signature == GSP_MSG_HDR_MAGIC) ? rh->function : 0xFFFFFFFFU;
    if (fn == NV_VGPU_MSG_EVENT_GSP_INIT_DONE)
        nv_init_done_res = rh->rpc_result;
    if (fn == NV_VGPU_MSG_EVENT_GSP_RUN_CPU_SEQUENCER) {
        struct gsp_run_cpu_seq_req *seq = (struct gsp_run_cpu_seq_req *)(slot + sizeof(*mh) + sizeof(*rh));
        nv_gsp_run_cpu_sequencer(seq);
    }
    uint32_t step = mh->elem_count ? mh->elem_count : 1U;
    uint32_t nrp = (rp + step) % (GSP_QUEUE_PAGES - 1U);
    __asm__ volatile("sfence" ::: "memory");
    cpu_rx->read_ptr = nrp;
    __asm__ volatile("clflush (%0); sfence" :: "r"(cpu_rx) : "memory");
    (void)msg_rx;
    return fn;
}

static void nv_irq_handler(struct regs *r)
{
    (void)r;
    nv_poll_irq_ack();
}

/* Exact r535_gr_oneinit() + r535_gr_promote_ctx(): query PGRAPH context buffer sizes,
 * allocate VRAM + map privileged GPU VA, and promote to GSP-RM before allocating 3D class (0xC597). */
static uint32_t nv_gr_ctx_sz[9];
static uint16_t nv_gr_ctx_id[9];
static uint8_t  nv_gr_ctx_flags[9]; /* bit0=global, bit1=init, bit2=ro, bit3=nonmapped */
static uint64_t nv_gr_global_vram[9];
static uint64_t nv_gr_global_gva[9];
static int      nv_gr_ctx_nr;
static uint64_t nv_gr_gva_cursor = 0x10000000ULL; /* Privileged GR ctx VA range (0x10000000..0x1FFFFFFF) */

static void nv_gr_init_ctx_info(void)
{
    if (nv_gr_ctx_nr > 0 || nv_sim_mode)
        return;
    static struct gsp_gr_ctx_buf_info_params info;
    memset(&info, 0, sizeof(info));
    if (nv_gsp_rm_control_sync(nv_h_client, nv_h_subdevice,
                               NV2080_CTRL_CMD_INTERNAL_STATIC_KGR_GET_CONTEXT_BUFFERS_INFO,
                               &info, sizeof(info)) != 0U)
        return;
    static const struct { uint8_t id0; uint16_t id1; uint8_t fl; } map[8] = {
        { 0x00,  0, 0x02 }, /* GRAPHICS -> MAIN (init) */
        { 0x10,  2, 0x02 }, /* PATCH -> PATCH (init) */
        { 0x11,  3, 0x01 }, /* BUNDLE_CB -> BUFFER_BUNDLE_CB (global) */
        { 0x0D,  4, 0x01 }, /* PAGEPOOL -> PAGEPOOL (global) */
        { 0x13,  5, 0x01 }, /* ATTRIBUTE_CB -> ATTRIBUTE_CB (global) */
        { 0x14,  6, 0x01 }, /* RTV_CB_GLOBAL -> RTV_CB_GLOBAL (global) */
        { 0x17,  9, 0x03 }, /* FECS_EVENT -> FECS_EVENT (global|init) */
        { 0x18, 10, 0x0F }, /* PRIV_ACCESS_MAP -> PRIV_ACCESS_MAP (global|init|ro|nonmapped) */
    };
    for (int m = 0; m < 8 && nv_gr_ctx_nr < 9; m++) {
        uint32_t sz = info.engine_ctx_bufs[0].engine[map[m].id0].size;
        if (!sz)
            continue;
        if (map[m].id1 == 0U)
            sz = ALIGN_UP(sz, 0x1000U) + 64U * 0x1000U; /* per-subctx headers */
        else
            sz = ALIGN_UP(sz, 0x1000U);
        nv_gr_ctx_id[nv_gr_ctx_nr]    = map[m].id1;
        nv_gr_ctx_sz[nv_gr_ctx_nr]    = sz;
        nv_gr_ctx_flags[nv_gr_ctx_nr] = map[m].fl;
        nv_gr_ctx_nr++;
        if (map[m].id1 == 10U && nv_gr_ctx_nr < 9) {
            nv_gr_ctx_id[nv_gr_ctx_nr]    = 11U; /* UNRESTRICTED_PRIV_ACCESS_MAP */
            nv_gr_ctx_sz[nv_gr_ctx_nr]    = sz;
            nv_gr_ctx_flags[nv_gr_ctx_nr] = 0x07; /* global|init|ro (mapped!) */
            nv_gr_ctx_nr++;
        }
    }
}

static uint32_t nv_gr_promote_channel(uint32_t h_ch, bool golden)
{
    nv_gr_init_ctx_info();
    if (nv_gr_ctx_nr <= 0)
        return 0xFFFFFFFDU;
    static struct gsp_promote_ctx_params pc;
    memset(&pc, 0, sizeof(pc));
    pc.engine_type   = 1U; /* NV2080_ENGINE_TYPE_GRAPHICS */
    pc.h_chan_client = nv_h_client;
    pc.h_object      = h_ch;
    static uint8_t zpg[4096];
    struct nv_grctx_rec *grr = &nv_grctx[nv_grctx_n++ % 8U];
    memset(grr, 0, sizeof(*grr));
    grr->h_ch = h_ch;
    grr->golden = golden ? 1U : 0U;
    for (int i = 0; i < nv_gr_ctx_nr && pc.entry_count < 16U; i++) {
        bool is_global    = (nv_gr_ctx_flags[i] & 1U) != 0;
        bool is_init      = (nv_gr_ctx_flags[i] & 2U) != 0;
        bool is_ro        = (nv_gr_ctx_flags[i] & 4U) != 0;
        if (!golden && nv_gr_ctx_id[i] == 11U)
            continue;
        bool do_alloc     = golden || !is_global || !nv_gr_global_vram[i];
        /* Exact r535_gr_promote_ctx(): PRIV_ACCESS_MAP (10) is bNonmapped ONLY when alloc==true (golden)!
         * On non-golden channels it MUST be mapped (PRIV|RO) with bNonmapped=0 and valid gpuVirtAddr! */
        bool is_nonmapped = (nv_gr_ctx_id[i] == 10U) && do_alloc;
        uint32_t sz = nv_gr_ctx_sz[i];
        uint64_t align = (sz >= (1U << 21)) ? (1ULL << 21) : ((sz >= (1U << 16)) ? (1ULL << 16) : 0x1000ULL);
        if (nv_gr_ctx_id[i] == 5U) { /* ATTRIBUTE_CB requires power-of-2 alignment >= size */
            align = 0x1000ULL;
            while (align < (uint64_t)sz) align <<= 1;
        }
        uint64_t vram = 0, gva = 0;
        if (do_alloc) {
            vram = nv_vram_alloc(sz, align);
            if (!vram)
                return 0xFFFFFFFBU;
            /* Zero ALL newly allocated GR context buffers (including BUNDLE_CB/PAGEPOOL/ATTR_CB)
             * so PGRAPH FE never reads stale VRAM garbage during golden context init! */
            for (uint32_t off = 0; off < sz; off += 4096U)
                nv_pramin_write(vram + off, zpg, (sz - off) < 4096U ? (sz - off) : 4096U);
            if (!is_nonmapped) {
                gva = ALIGN_UP(nv_gr_gva_cursor, align);
                nv_gr_gva_cursor = gva + ALIGN_UP(sz, 0x1000ULL);
                uint64_t pte_fl = (1ULL << 5) | (is_ro ? (1ULL << 6) : 0ULL); /* PRIV | optional RO */
                uint64_t np = (sz + 4095ULL) / 4096ULL;
                for (uint64_t pg = 0; pg < np; pg++)
                    nv_vmm_map_4k_flags(gva + pg * 4096ULL, vram + pg * 4096ULL, false, pte_fl);
            }
            if (is_global) {
                nv_gr_global_vram[i] = vram;
                nv_gr_global_gva[i]  = gva;
            }
        } else {
            vram = nv_gr_global_vram[i];
            gva  = nv_gr_global_gva[i];
            if (!is_nonmapped && !gva && vram) {
                gva = ALIGN_UP(nv_gr_gva_cursor, align);
                nv_gr_gva_cursor = gva + ALIGN_UP(sz, 0x1000ULL);
                uint64_t pte_fl = (1ULL << 5) | (is_ro ? (1ULL << 6) : 0ULL);
                uint64_t np = (sz + 4095ULL) / 4096ULL;
                for (uint64_t pg = 0; pg < np; pg++)
                    nv_vmm_map_4k_flags(gva + pg * 4096ULL, vram + pg * 4096ULL, false, pte_fl);
                nv_gr_global_gva[i] = gva;
            }
        }
        struct gsp_promote_ctx_entry *e = &pc.entries[pc.entry_count++];
        e->buffer_id    = nv_gr_ctx_id[i];
        e->b_initialize = (is_init && do_alloc) ? 1U : 0U;
        e->b_nonmapped  = is_nonmapped ? 1U : 0U;
        if (!is_nonmapped)
            e->gpu_virt_addr = gva;
        if (grr->n < 12U) {
            grr->e[grr->n].id = (uint16_t)nv_gr_ctx_id[i];
            grr->e[grr->n].nonmapped = is_nonmapped ? 1U : 0U;
            grr->e[grr->n].va = is_nonmapped ? 0ULL : gva;
            grr->e[grr->n].size = sz;
            grr->n++;
        }
        if (e->b_initialize) {
            e->gpu_phys_addr = vram;
            e->size          = sz;
            e->phys_attr     = 4U; /* VRAM */
        }
    }
    nv_vmm_flush_tlb();
    return nv_gsp_rm_control_sync(nv_h_client, nv_h_subdevice,
                                  NV2080_CTRL_CMD_GPU_PROMOTE_CTX, &pc, sizeof(pc));
}

void nvidia_turing_post_payload_init(void);
int nvidia_turing_kthread(void *arg)
{
    (void)arg;
    /* Let the boot splash settle briefly, then bring GSP-RM online before the user opens Minecraft */
    if (!nv_sim_mode)
        sleep_ms(1500);
    nv_in_kthread = true;
    nvidia_turing_post_payload_init();
    nv_in_kthread = false;
    return 0;
}

void nvidia_turing_post_payload_init(void)
{
    if (!nv_present || (!nv_bar0 && !nv_sim_mode))
        return;

    const char *booter_dir = "tu102";
    const char *bl_dir     = "tu102";
    const char *gsp_dir    = "tu102";
    const char *sig_sec    = ".fwsignature_tu10x";
    if (nv_gpu_info) {
        if (nv_gpu_info->fw_group == 1) {
            booter_dir = "tu116"; bl_dir = "tu102"; gsp_dir = "tu102"; sig_sec = ".fwsignature_tu11x";
        } else if (nv_gpu_info->fw_group == 2) {
            booter_dir = "ga102"; bl_dir = "ga102"; gsp_dir = "ga102"; sig_sec = ".fwsignature_ga10x";
        } else if (nv_gpu_info->fw_group == 3) {
            booter_dir = "ad102"; bl_dir = "ga102"; gsp_dir = "ga102"; sig_sec = ".fwsignature_ad10x";
        } else if (nv_gpu_info->fw_group == 4) {
            /* Blackwell (GB202-GB207) uses GSP-RM 570+ FMC boot flow */
            ksnprintf(nv_status_msg, sizeof(nv_status_msg),
                      "Blackwell (%s) detected; requires GSP-RM 570+ FMC firmware (/linux/lib/firmware/nvidia/gb202/gsp/)",
                      nv_chip_name);
            boot_warn("NVIDIA: %s", nv_status_msg);
            nv_publish_proc();
            return;
        }
    }

    char p_booter[128], p_unload[128], p_bl[128], p_gsp[128];
    ksnprintf(p_booter, sizeof(p_booter), "/linux/lib/firmware/nvidia/%s/gsp/booter_load-535.113.01.bin", booter_dir);
    ksnprintf(p_unload, sizeof(p_unload), "/linux/lib/firmware/nvidia/%s/gsp/booter_unload-535.113.01.bin", booter_dir);
    ksnprintf(p_bl, sizeof(p_bl), "/linux/lib/firmware/nvidia/%s/gsp/bootloader-535.113.01.bin", bl_dir);
    ksnprintf(p_gsp, sizeof(p_gsp), "/linux/lib/firmware/nvidia/%s/gsp/gsp-535.113.01.bin", gsp_dir);

    size_t booter_sz = 0, bl_sz = 0;
    uint8_t *booter = nv_read_fw_file(p_booter, &booter_sz);
    nv_booter_unload = nv_read_fw_file(p_unload, &nv_booter_unload_sz);
    uint8_t *bl     = nv_read_fw_file(p_bl, &bl_sz);
    uint64_t r3_pa = 0, r3_total_sz = 0, fw_img_sz = 0, sig_pa = 0;
    size_t fw_sig_sz = 0;
    bool gsp_ok = nv_radix3_stream_elf(p_gsp, sig_sec, &r3_pa, &r3_total_sz, &fw_img_sz, &sig_pa, &fw_sig_sz);
    if (!booter || !bl || !gsp_ok) {
        ksnprintf(nv_status_msg, sizeof(nv_status_msg),
                  "GSP firmware load failed (%s: booter=%d bl=%d gsp=%d)", booter_dir, !!booter, !!bl, gsp_ok ? 1 : 0);
        boot_warn("NVIDIA: %s", nv_status_msg);
        if (booter) kfree(booter);
        if (bl) kfree(bl);
        nv_publish_proc();
        return;
    }
    nv_gsp_fw_loaded = true;
    (void)nv_radix3_build;
    (void)nv_elf_find_sec;

    uint64_t bl_pa  = pmm_alloc_contig((bl_sz + 4095U) / 4096U);
    nv_wpr_meta_pa  = pmm_alloc_zero();
    nv_libos_pa     = pmm_alloc_zero();
    /* Exact 535.113.01 shared message queue layout: Page 0 = PTE table, then CMDQ (64p), then MSGQ (64p) */
    const uint32_t shared_pages = 1U + GSP_QUEUE_PAGES * 2U;
    uint64_t nv_sharedq_pa = pmm_alloc_contig(shared_pages);
    nv_cmdq_pa      = nv_sharedq_pa ? (nv_sharedq_pa + GSP_PAGE_SIZE) : 0;
    nv_msgq_pa      = nv_sharedq_pa ? (nv_cmdq_pa + (uint64_t)GSP_QUEUE_PAGES * GSP_PAGE_SIZE) : 0;
    nv_loginit_pa   = pmm_alloc_contig(16); /* 64 KiB LOGINIT */
    nv_logintr_pa   = pmm_alloc_contig(16); /* 64 KiB LOGINTR */
    nv_logrm_pa     = pmm_alloc_contig(64); /* 256 KiB LOGRM (matches .section_log_rm_buffer_instance 0x40000) */
    nv_fence_pa     = pmm_alloc_zero();
    if (nv_fence_pa)
        nv_fence_va = (volatile uint32_t *)P2V(nv_fence_pa);

    if (!r3_pa || !sig_pa || !bl_pa || !nv_wpr_meta_pa || !nv_libos_pa || !nv_sharedq_pa ||
        !nv_loginit_pa || !nv_logintr_pa || !nv_logrm_pa) {
        ksnprintf(nv_status_msg, sizeof(nv_status_msg), "GSP DMA allocation failed (OOM)");
        boot_warn("NVIDIA: %s", nv_status_msg);
        kfree(booter); kfree(bl);
        nv_publish_proc();
        return;
    }
    memset(P2V(nv_loginit_pa), 0, 65536);
    memset(P2V(nv_logintr_pa), 0, 65536);
    memset(P2V(nv_logrm_pa), 0, 262144);

    const struct nvfw_bin_hdr *bl_bh = (const struct nvfw_bin_hdr *)bl;
    if (bl_bh->bin_magic != NVFW_BIN_MAGIC || bl_bh->header_offset + 60U > bl_sz ||
        bl_bh->data_offset + bl_bh->data_size > bl_sz) {
        ksnprintf(nv_status_msg, sizeof(nv_status_msg), "Invalid GSP bootloader-535.113.01.bin header");
        kfree(booter); kfree(bl);
        nv_publish_proc();
        return;
    }
    const struct rm_riscv_ucode_desc *bl_desc = (const struct rm_riscv_ucode_desc *)(bl + bl_bh->header_offset);
    nv_bl_app_version = bl_desc->app_version;
    memcpy(P2V(bl_pa), bl + bl_bh->data_offset, bl_bh->data_size);

    memset(P2V(nv_sharedq_pa), 0, (size_t)shared_pages * GSP_PAGE_SIZE);
    uint64_t *q_pte = (uint64_t *)P2V(nv_sharedq_pa);
    for (uint32_t i = 0; i < shared_pages; i++)
        q_pte[i] = nv_sharedq_pa + (uint64_t)i * GSP_PAGE_SIZE;
    nv_cmdq_va = (uint8_t *)P2V(nv_cmdq_pa);
    nv_msgq_va = (uint8_t *)P2V(nv_msgq_pa);
    struct gsp_queue_tx_hdr *cmd_tx = (struct gsp_queue_tx_hdr *)nv_cmdq_va;
    cmd_tx->version    = 0;
    cmd_tx->size       = GSP_QUEUE_PAGES * GSP_PAGE_SIZE;
    cmd_tx->msg_size   = GSP_PAGE_SIZE;
    cmd_tx->msg_count  = GSP_QUEUE_PAGES - 1U;
    cmd_tx->write_ptr  = 0;
    cmd_tx->flags      = GSP_MSGQ_FLAGS_SWAP_RX;
    cmd_tx->rx_hdr_off = 32;
    cmd_tx->entry_off  = GSP_PAGE_SIZE;

    /* Exact tu102_gsp_vga_workspace_addr() + r535_gsp_oneinit() FB WPR2 layout */
    uint64_t fb_top = nv_vram_bytes;
    uint64_t vga_ws_addr = fb_top - 0x100000ULL;
    if (!nv_sim_mode && nv_bar0) {
        uint32_t vga_reg = nv_rd32(0x625F04U);
        if (vga_reg & 0x00000008U) {
            uint64_t reg_addr = (uint64_t)(vga_reg & 0xFFFFFF00U) << 8;
            vga_ws_addr = (reg_addr < vga_ws_addr) ? (fb_top - 0x20000ULL) : reg_addr;
        }
    }
    uint64_t vga_ws_sz   = fb_top - vga_ws_addr;
    uint64_t frts_sz     = 0x100000ULL;
    uint64_t gsp_heap_sz = 128ULL << 20;
    uint64_t non_wpr_sz  = 0x100000ULL;

    nv_wpr_meta_va = (struct gsp_fw_wpr_meta *)P2V(nv_wpr_meta_pa);
    memset(nv_wpr_meta_va, 0, sizeof(*nv_wpr_meta_va));
    nv_wpr_meta_va->magic = GSP_FW_WPR_META_MAGIC;
    nv_wpr_meta_va->revision = GSP_FW_WPR_META_REVISION;
    nv_wpr_meta_va->sysmem_addr_of_radix3_elf = r3_pa;
    nv_wpr_meta_va->size_of_radix3_elf = fw_img_sz; /* Exact .fwimage size, NOT radix3 table size */
    (void)r3_total_sz;
    nv_wpr_meta_va->sysmem_addr_of_boot_loader = bl_pa;
    nv_wpr_meta_va->size_of_boot_loader = bl_bh->data_size;
    nv_wpr_meta_va->boot_loader_code_offset = bl_desc->monitor_code_offset;
    nv_wpr_meta_va->boot_loader_data_offset = bl_desc->monitor_data_offset;
    nv_wpr_meta_va->boot_loader_manifest_offset = bl_desc->manifest_offset;
    nv_wpr_meta_va->sysmem_addr_of_signature = sig_pa;
    nv_wpr_meta_va->size_of_signature = ALIGN_UP((uint64_t)fw_sig_sz, 256ULL);
    nv_wpr_meta_va->fb_size = fb_top;
    nv_wpr_meta_va->vga_workspace_offset = vga_ws_addr;
    nv_wpr_meta_va->vga_workspace_size = vga_ws_sz;
    nv_wpr_meta_va->gsp_firmware_wpr_end = ALIGN_DOWN(vga_ws_addr, 0x20000ULL);
    nv_wpr_meta_va->frts_size = frts_sz;
    nv_wpr_meta_va->frts_offset = nv_wpr_meta_va->gsp_firmware_wpr_end - frts_sz;
    nv_wpr_meta_va->boot_bin_offset = ALIGN_DOWN(nv_wpr_meta_va->frts_offset - bl_bh->data_size, 0x1000ULL);
    nv_wpr_meta_va->gsp_firmware_offset = ALIGN_DOWN(nv_wpr_meta_va->boot_bin_offset - fw_img_sz, 0x10000ULL);
    nv_wpr_meta_va->gsp_firmware_heap_offset = ALIGN_DOWN(nv_wpr_meta_va->gsp_firmware_offset - gsp_heap_sz, 0x100000ULL);
    nv_wpr_meta_va->gsp_firmware_heap_size = ALIGN_DOWN(nv_wpr_meta_va->gsp_firmware_offset - nv_wpr_meta_va->gsp_firmware_heap_offset, 0x100000ULL);
    nv_wpr_meta_va->gsp_fw_wpr_start = ALIGN_DOWN(nv_wpr_meta_va->gsp_firmware_heap_offset - sizeof(*nv_wpr_meta_va), 0x100000ULL);
    nv_wpr_meta_va->non_wpr_heap_size = non_wpr_sz;
    nv_wpr_meta_va->non_wpr_heap_offset = nv_wpr_meta_va->gsp_fw_wpr_start - non_wpr_sz;
    nv_wpr_meta_va->gsp_fw_rsvd_start = nv_wpr_meta_va->non_wpr_heap_offset;
    nv_vram_usable_top = nv_wpr_meta_va->gsp_fw_rsvd_start;

    /* Exact r535_gsp_libos_init(): 3 log buffers (each with 4K PTE array at +8) + RMARGS at index 3 */
    nv_libos_va = (struct libos_mem_region_arg *)P2V(nv_libos_pa);
    nv_libos_va[0].id8  = nv_libos_id8("LOGINIT");
    nv_libos_va[0].pa   = nv_loginit_pa;
    nv_libos_va[0].size = 65536ULL;
    nv_libos_va[0].kind = LIBOS_MEMORY_REGION_CONTIGUOUS;
    nv_libos_va[0].loc  = LIBOS_MEMORY_REGION_LOC_SYSMEM;
    nv_create_pte_array((uint64_t *)((uint8_t *)P2V(nv_loginit_pa) + 8), nv_loginit_pa, 65536U);

    nv_libos_va[1].id8  = nv_libos_id8("LOGINTR");
    nv_libos_va[1].pa   = nv_logintr_pa;
    nv_libos_va[1].size = 65536ULL;
    nv_libos_va[1].kind = LIBOS_MEMORY_REGION_CONTIGUOUS;
    nv_libos_va[1].loc  = LIBOS_MEMORY_REGION_LOC_SYSMEM;
    nv_create_pte_array((uint64_t *)((uint8_t *)P2V(nv_logintr_pa) + 8), nv_logintr_pa, 65536U);

    nv_libos_va[2].id8  = nv_libos_id8("LOGRM");
    nv_libos_va[2].pa   = nv_logrm_pa;
    nv_libos_va[2].size = 262144ULL;
    nv_libos_va[2].kind = LIBOS_MEMORY_REGION_CONTIGUOUS;
    nv_libos_va[2].loc  = LIBOS_MEMORY_REGION_LOC_SYSMEM;
    nv_create_pte_array((uint64_t *)((uint8_t *)P2V(nv_logrm_pa) + 8), nv_logrm_pa, 262144U);

    uint64_t rmargs_pa = pmm_alloc_zero();
    if (rmargs_pa) {
        struct gsp_arguments_cached *ra = (struct gsp_arguments_cached *)P2V(rmargs_pa);
        ra->msgq_init.shared_mem_phys_addr = nv_sharedq_pa;
        ra->msgq_init.page_table_entry_count = shared_pages;
        ra->msgq_init.cmd_queue_offset = GSP_PAGE_SIZE;
        ra->msgq_init.stat_queue_offset = GSP_PAGE_SIZE + (uint64_t)GSP_QUEUE_PAGES * GSP_PAGE_SIZE;
        nv_libos_va[3].id8  = nv_libos_id8("RMARGS");
        nv_libos_va[3].pa   = rmargs_pa;
        nv_libos_va[3].size = 4096ULL;
        nv_libos_va[3].kind = LIBOS_MEMORY_REGION_CONTIGUOUS;
        nv_libos_va[3].loc  = LIBOS_MEMORY_REGION_LOC_SYSMEM;
    }

    /* Exact r535_gsp_oneinit() boot order:
     * 1. Pre-queue GSP_SET_SYSTEM_INFO (72) + SET_REGISTRY (73) into cmdq BEFORE booting GSP
     * 2. Reset GSP + write libos_pa into GSP MAILBOX0/1 BEFORE running SEC2 booter_load
     * 3. Run SEC2 booter_load (locks WPR2, copies GSP-RM + bootloader into WPR2, AND boots GSP RISC-V!)
     * 4. Write NV_PGSP_FALCON_OS (0x080) = bl_desc->app_version (DO NOT reset GSP afterwards!)
     * 5. Poll msgq for GSP_INIT_DONE (0x1001) while servicing RUN_CPU_SEQUENCER (0x1002) */
    struct gsp_system_info si;
    memset(&si, 0, sizeof(si));
    si.gpu_phys_addr = nv_bar0_pa;
    si.gpu_phys_fb_addr = nv_bar1_pa;
    si.gpu_phys_inst_addr = nv_bar2_pa;
    si.nv_domain_bus_device_func = ((uint64_t)nv_pdev.bus << 8) | ((uint64_t)nv_pdev.slot << 3) | nv_pdev.func;
    si.max_user_va = 0x00007FFFFFFFF000ULL; /* Exact Linux x86-64 TASK_SIZE */
    si.pci_config_mirror_base = 0x88000U;
    si.pci_config_mirror_size = 0x1000U;
    si.acpi_method_data.b_valid = 1U;
    si.acpi_method_data.dod_method_data.status = 0xFFFFU;
    si.acpi_method_data.jt_method_data.status = 0xFFFFU;
    si.acpi_method_data.caps_method_data.status = 0xFFFFU;
    nv_gsp_send_rpc(NV_VGPU_MSG_FUNCTION_GSP_SET_SYSTEM_INFO, &si, sizeof(si));

    /* Exact Nouveau r535_registry_entries (gsp/r535.c) */
    static const char *const reg_names[2] = {
        "RMSecBusResetEnable", "RMForcePcieConfigSave"
    };
    uint8_t reg_buf[256];
    memset(reg_buf, 0, sizeof(reg_buf));
    struct gsp_packed_registry_table *rt = (struct gsp_packed_registry_table *)reg_buf;
    struct gsp_packed_registry_entry *re = (struct gsp_packed_registry_entry *)(reg_buf + sizeof(*rt));
    uint32_t str_off = (uint32_t)(sizeof(*rt) + 2U * sizeof(*re));
    rt->num_entries = 2U;
    for (uint32_t i = 0; i < 2U; i++) {
        uint32_t nlen = (uint32_t)strlen(reg_names[i]) + 1U;
        re[i].name_offset = str_off;
        re[i].type = 1U; /* REGISTRY_TABLE_ENTRY_TYPE_DWORD */
        re[i].data = 1U;
        re[i].length = 0U;
        memcpy(reg_buf + str_off, reg_names[i], nlen);
        str_off += nlen;
    }
    rt->size = str_off;
    nv_gsp_send_rpc(NV_VGPU_MSG_FUNCTION_SET_REGISTRY, reg_buf, str_off);

    /* Ensure libos args, rmargs, and sharedq PTE page are flushed to DRAM before GSP boot */
    for (size_t off = 0; off < 4096U; off += 64U) {
        __asm__ volatile("clflush (%0)" :: "r"((uint8_t *)P2V(nv_libos_pa) + off) : "memory");
        if (rmargs_pa)
            __asm__ volatile("clflush (%0)" :: "r"((uint8_t *)P2V(rmargs_pa) + off) : "memory");
        __asm__ volatile("clflush (%0)" :: "r"((uint8_t *)P2V(nv_sharedq_pa) + off) : "memory");
        __asm__ volatile("clflush (%0)" :: "r"(nv_cmdq_va + off) : "memory");
    }
    __asm__ volatile("sfence" ::: "memory");

    if (!nv_sim_mode && nv_bar0)
        nv_bar1_blk_pre = nv_rd32(0xB80F40U);

    nv_pre_wpr2_lo = nv_rd32(NV_PFB_PRI_MMU_WPR2_ADDR_LO);
    nv_pre_wpr2_hi = nv_rd32(NV_PFB_PRI_MMU_WPR2_ADDR_HI);
    if (!nv_sim_mode && nv_pre_wpr2_hi == 0)
        nv_fwsec_ok = nv_gsp_fwsec_frts(nv_wpr_meta_va->frts_offset, nv_wpr_meta_va->frts_size);
    else
        nv_fwsec_ok = (nv_pre_wpr2_hi > nv_pre_wpr2_lo);

    nv_flcn_reset(NV_PGSP_BASE);
    if (nv_sim_mode)
        nv_flcn_init_fbif(NV_PGSP_BASE);
    if (nv_gen >= NV_GEN_AMPERE)
        nv_wr32(NV_PGSP_BASE + 0x1668U, nv_rd32(NV_PGSP_BASE + 0x1668U) | 0x111U);
    nv_wr32(NV_PGSP_BASE + NV_FLCN_MAILBOX0, (uint32_t)(nv_libos_pa & 0xFFFFFFFFULL));
    nv_wr32(NV_PGSP_BASE + NV_FLCN_MAILBOX1, (uint32_t)(nv_libos_pa >> 32));

    nv_sec2_wpr2_ok = nv_sec2_run_booter(booter, booter_sz, nv_wpr_meta_pa);
    if (nv_sim_mode)
        nv_wpr2_verified = nv_wpr_meta_va->verified;
    else if (nv_sec2_wpr2_ok)
        nv_wpr2_verified = GSP_FW_WPR_META_VERIFIED; /* Do NOT PRAMIN-read inside locked WPR2 while GSP is booting! */
    if (!nv_sec2_wpr2_ok) {
        ksnprintf(nv_status_msg, sizeof(nv_status_msg),
                  "SEC2 booter_load failed (mbox0=0x%08x wpr2=%08x..%08x fwsec=%d s=%u src=%u pmu=0x%x desc=0x%x err=0x%x)",
                  nv_sec2_mbox0, nv_wpr2_lo, nv_wpr2_hi,
                  nv_fwsec_ok ? 1 : 0, nv_fwsec_step, nv_fwsec_src, nv_fwsec_pmu, nv_fwsec_desc, nv_fwsec_err);
        boot_warn("NVIDIA: %s", nv_status_msg);
        kfree(booter); kfree(bl);
        nv_publish_proc();
        return;
    }

    nv_wr32(NV_PGSP_BASE + 0x080U, nv_bl_app_version);
    nv_wr32(NV_PGSP_QUEUE_HEAD(0), 0U);

    uint32_t last_fn = 0;
    for (int i = 0; i < 1000; i++) {
        uint32_t fn = nv_gsp_poll_msgq();
        if (fn != 0)
            last_fn = fn;
        if (fn == NV_VGPU_MSG_EVENT_GSP_INIT_DONE) {
            nv_gsp_init_done = (nv_init_done_res == 0U);
            break;
        }
        if (nv_sim_mode && nv_rd32(NV_PGSP_QUEUE_TAIL(0)) != 0) {
            nv_init_done_res = 0U;
            nv_gsp_init_done = true;
            break;
        }
        nv_delay_ms(5);
    }
    if (nv_gen < NV_GEN_AMPERE) {
        nv_riscv_cpuctl = nv_rd32(NV_PGSP_BASE + 0x1240U); /* TU102 RISCV_ACTIVE */
        uint32_t cmd_rp = ((struct gsp_queue_rx_hdr *)(nv_msgq_va + 32))->read_ptr & 0xFFU;
        uint32_t msg_wp = ((struct gsp_queue_tx_hdr *)nv_msgq_va)->write_ptr & 0xFFU;
        uint32_t mb0    = nv_rd32(NV_PGSP_BASE + NV_FLCN_MAILBOX0) & 0xFFFFU;
        nv_riscv_br_ret = (cmd_rp << 24) | (msg_wp << 16) | (last_fn ? (last_fn & 0xFFFFU) : mb0);
    } else {
        nv_riscv_cpuctl = nv_rd32(NV_PRISCV_RISCV_CPUCTL);
        nv_riscv_br_ret = nv_rd32(NV_PRISCV_RISCV_BR_RETCODE);
    }
    nv_riscv_bcr = nv_rd32(NV_PRISCV_RISCV_BCR_CTRL);
    nv_dump_gsp_logs();

    if (nv_gsp_init_done) {
        /* Immediately restore BAR1 physical linear mapping so UEFI GOP framebuffer at BAR1 stays live! */
        nv_bar1_restore_physical();
        nv_gsp_init_rm_hierarchy();
        nv_bar1_restore_physical();
        if (nv_fence_pa)
            nv_vmm_map_4k(0x0F000000ULL, nv_fence_pa, true);
        /* Bisect-mode fence pushbuffer page (see nv_bisect_push); real hardware only */
        if (nv_fence_pa && !nv_sim_mode && nv_vmm_pd3_pa && !nv_bis_pb_pa) {
            uint64_t bpa = pmm_alloc_zero();
            if (bpa) {
                nv_vmm_map_4k(NV_BIS_PB_GVA, bpa, true);
                nv_vmm_flush_tlb();
                nv_bis_pb_pa = bpa;
                nv_bis_pb_va = (uint32_t *)P2V(bpa);
            }
        }
        /* Boot-time r535_gr_oneinit() golden channel + fresh work channel SEMAPHORE fence test */
        if (nv_rm_objects_ready && !nv_sim_mode && nv_vmm_pd3_pa && nv_fence_pa) {
            /* Phase A: Exact r535_gr_oneinit() dedicated throwaway golden channel (gpFifoOffset=0, VRAM mthdbuf) */
            uint64_t golden_inst = nv_vram_alloc(0x12000ULL, 4096ULL);
            if (golden_inst) {
                static uint8_t gzpg[4096];
                for (uint32_t off = 0; off < 0x12000U; off += 4096U)
                    nv_pramin_write(golden_inst + off, gzpg, 4096U);
                uint64_t gtmp = pmm_alloc_zero();
                if (gtmp) {
                    nv_vmm_join_inst(gtmp);
                    nv_pramin_write(golden_inst, P2V(gtmp), 4096U);
                    pmm_free(gtmp);
                }
                uint32_t h_gch = nv_next_obj_h++;
                uint32_t h_g3d = nv_next_obj_h++;
                struct gsp_channel_alloc_params gcp;
                memset(&gcp, 0, sizeof(gcp));
                gcp.gp_fifo_offset = 0ULL;
                gcp.gp_fifo_entries = NV_GPFIFO_ENTS;
                gcp.flags = (1U << 21) | (1U << 5); /* USERD_INDEX_PAGE_FIXED | PRIVILEGED */
                gcp.h_va_space = nv_h_vaspace;
                gcp.engine_type = 1U;
                gcp.subdevice_id = 0U;
                gcp.instance_mem.base = golden_inst;
                gcp.instance_mem.size = 0x1000ULL;
                gcp.instance_mem.address_space = 2U;
                gcp.instance_mem.cache_attrib = 1U;
                gcp.ramfc_mem.base = golden_inst;
                gcp.ramfc_mem.size = 0x200ULL;
                gcp.ramfc_mem.address_space = 2U;
                gcp.ramfc_mem.cache_attrib = 1U;
                gcp.userd_mem.base = golden_inst + 0x1000ULL;
                gcp.userd_mem.size = 0x200ULL;
                gcp.userd_mem.address_space = 2U;
                gcp.userd_mem.cache_attrib = 1U;
                gcp.mthdbuf_mem.base = golden_inst + 0x2000ULL;
                gcp.mthdbuf_mem.size = 0x5000ULL;
                gcp.mthdbuf_mem.address_space = 2U; /* ADDR_FBMEM (exact r535_gr_oneinit) */
                gcp.mthdbuf_mem.cache_attrib = 1U;
                gcp.internal_flags = 1U | (1U << 2) | (1U << 4);
                nv_rm_st_gch = nv_gsp_rm_alloc_sync(nv_h_client, nv_h_device, h_gch, nv_gpfifo_class, &gcp, sizeof(gcp));
                if (nv_rm_st_gch == 0U) {
                    /* Restore our client PDB into golden_inst BEFORE promote + 3D so FECS sees our GR ctx buffers! */
                    nv_vmm_join_inst_vram(golden_inst);
                    nv_vmm_flush_tlb();
                    nv_rm_st_gprom = nv_gr_promote_channel(h_gch, true);
                    nv_rm_st_g3d = nv_gsp_rm_alloc_sync(nv_h_client, h_gch, h_g3d, nv_3d_class, NULL, 0);
                    (void)nv_gsp_rm_free_sync(nv_h_client, h_g3d);
                    (void)nv_gsp_rm_free_sync(nv_h_client, h_gch);
                }
                nv_vram_free(golden_inst, 0x12000ULL);
            }

            /* Phase B: Real work channel matching r535_chan_ramfc_write() -> BIND -> SCHEDULE -> promote(false) -> 3D -> fence */
            struct { uint32_t size; } fmbs = { 0 };
            uint32_t mthdbuf_sz = 5U * 4096U;
            if (nv_gsp_rm_control_sync(nv_h_client, nv_h_subdevice, 0x20802A08U, &fmbs, sizeof(fmbs)) == 0U &&
                fmbs.size >= 4096U && fmbs.size <= (1U << 20))
                mthdbuf_sz = fmbs.size;
            nv_mthdbuf_sz = mthdbuf_sz;
            uint32_t mthdbuf_pages = (mthdbuf_sz + 4095U) / 4096U;
            uint64_t inst_vram  = nv_vram_alloc(4096ULL, 4096ULL);
            uint64_t userd_vram = nv_vram_alloc(4096ULL, 4096ULL);
            uint64_t inst_tmp   = pmm_alloc_zero();
            uint64_t gpfifo     = pmm_alloc_zero();
            uint64_t mthdbuf    = pmm_alloc_contig(mthdbuf_pages);
            uint64_t pb_pa      = pmm_alloc_zero();
            if (inst_vram && userd_vram && inst_tmp && gpfifo && mthdbuf && pb_pa) {
                memset(P2V(mthdbuf), 0, (size_t)mthdbuf_pages * 4096U);
                nv_vmm_join_inst(inst_tmp);
                nv_pramin_write(inst_vram, P2V(inst_tmp), 4096U);
                memset(P2V(inst_tmp), 0, 4096U);
                nv_pramin_write(userd_vram, P2V(inst_tmp), 4096U);
                pmm_free(inst_tmp);
                uint64_t gpfifo_gva = 0x0DF00000ULL;
                uint64_t pb_gva     = 0x0DF10000ULL;
                nv_vmm_map_4k(gpfifo_gva, gpfifo, true);
                nv_vmm_map_4k(pb_gva, pb_pa, true);
                nv_vmm_flush_tlb();
                uint32_t h_ch = nv_next_obj_h++;
                uint32_t h_3d = nv_next_obj_h++;
                struct gsp_channel_alloc_params cp;
                memset(&cp, 0, sizeof(cp));
                cp.gp_fifo_offset = gpfifo_gva;
                cp.gp_fifo_entries = NV_GPFIFO_ENTS;
                cp.flags = (1U << 21); /* USERD_INDEX_PAGE_FIXED (user work channel) */
                cp.h_va_space = nv_h_vaspace;
                cp.engine_type = 1U;  /* NV2080_ENGINE_TYPE_GRAPHICS */
                cp.subdevice_id = 0U;
                cp.instance_mem.base = inst_vram;
                cp.instance_mem.size = 4096ULL;
                cp.instance_mem.address_space = 2U; /* ADDR_FBMEM */
                cp.instance_mem.cache_attrib = 1U;  /* UNCACHED */
                cp.userd_mem.base = userd_vram;
                cp.userd_mem.size = 0x200ULL;
                cp.userd_mem.address_space = 2U;    /* ADDR_FBMEM */
                cp.userd_mem.cache_attrib = 1U;     /* UNCACHED */
                cp.ramfc_mem.base = inst_vram;
                cp.ramfc_mem.size = 0x200ULL;
                cp.ramfc_mem.address_space = 2U;    /* ADDR_FBMEM */
                cp.ramfc_mem.cache_attrib = 1U;     /* UNCACHED */
                cp.mthdbuf_mem.base = mthdbuf;
                cp.mthdbuf_mem.size = mthdbuf_sz;
                cp.mthdbuf_mem.address_space = 1U;  /* ADDR_SYSMEM */
                cp.mthdbuf_mem.cache_attrib = 0U;   /* CACHED */
                cp.internal_flags = (1U << 2) | (1U << 4); /* USER | ERR_NONE | ECC_NONE */
                nv_rm_st_ch = nv_gsp_rm_alloc_sync(nv_h_client, nv_h_device, h_ch, nv_gpfifo_class, &cp, sizeof(cp));
                if (nv_rm_st_ch == 0U) {
                    /* 1. Exact r535_chan_ramfc_write(): BIND + SCHEDULE immediately after channel alloc */
                    struct { uint32_t engine_type; } bind_p = { 1U };
                    nv_rm_st_bind = nv_gsp_rm_control_sync(nv_h_client, h_ch, NVA06F_CTRL_CMD_BIND, &bind_p, sizeof(bind_p));
                    struct { uint8_t bEnable; uint8_t bSkipSubmit; } sched = { 1, 0 };
                    nv_rm_st_sched = nv_gsp_rm_control_sync(nv_h_client, h_ch, NVA06F_CTRL_CMD_GPFIFO_SCHEDULE, &sched, sizeof(sched));
                    /* 2. Restore client PDB BEFORE promote + 3D so FECS/PGRAPH use our VMM page tables! */
                    nv_vmm_join_inst_vram(inst_vram);
                    nv_vmm_flush_tlb();
                    nv_rm_st_prom = nv_gr_promote_channel(h_ch, false);
                    nv_rm_st_gr = nv_gsp_rm_alloc_sync(nv_h_client, h_ch, h_3d, nv_3d_class, NULL, 0);
                    struct { uint32_t token; } tok = { 0 };
                    nv_rm_st_tok = nv_gsp_rm_control_sync(nv_h_client, h_ch, NVC36F_CTRL_CMD_GPFIFO_GET_WORK_SUBMIT_TOKEN, &tok, sizeof(tok));
                    if (nv_rm_st_tok == 0U)
                        nv_last_work_token = tok.token;
                    /* 2b. Ensure inst+0x200 still points to our client PDB after 3D alloc */
                    uint64_t pdb_chk = 0;
                    nv_pramin_read(inst_vram + 0x200U, &pdb_chk, 8U);
                    if ((pdb_chk & ~0xFFFULL) != nv_vmm_pd3_pa) {
                        nv_vmm_join_inst_vram(inst_vram);
                        nv_vmm_flush_tlb();
                    }
                    /* 3. Enable Turing doorbell (0xB65000 bit 31) and submit NVC46F SEMAPHORE RELEASE */
                    if (nv_gen == NV_GEN_TURING)
                        nv_wr32(0xB65000U, nv_rd32(0xB65000U) | 0x80000000U);
                    nv_diag_db_en = nv_rd32(0xB65000U);
                    uint32_t *pb = (uint32_t *)P2V(pb_pa);
                    uint64_t fva = 0x0F000000ULL;
                    *nv_fence_va = 0U;
                    pb[0] = 0x20040004U; /* NVC46F_SEMAPHOREA..D (0x0010..0x001C) */
                    pb[1] = (uint32_t)(fva >> 32);
                    pb[2] = (uint32_t)(fva & 0xFFFFFFFFU);
                    pb[3] = 0x1337C0DEU;
                    pb[4] = 0x01100002U; /* OPERATION_RELEASE(2) | RELEASE_WFI_DIS(1<<20) | RELEASE_SIZE_4BYTE(1<<24) */
                    __asm__ volatile("clflush (%0)" :: "r"(pb) : "memory");
                    volatile uint64_t *gp = (volatile uint64_t *)P2V(gpfifo);
                    gp[0] = (pb_gva & ~3ULL) | (5ULL << 42);
                    __asm__ volatile("clflush (%0)" :: "r"((void *)gp) : "memory");
                    uint32_t gp_put_val = 1U;
                    nv_pramin_write(userd_vram + 0x8CU, &gp_put_val, 4U);
                    (void)nv_rd32(NV_PBUS_BAR0_WINDOW);
                    nv_pramin_read(userd_vram + 0x8CU, &nv_diag_userd_put_rb, 4U);
                    nv_last_gp_put = 1U;
                    __asm__ volatile("sfence" ::: "memory");
                    nv_wr32(nv_gen >= NV_GEN_AMPERE ? 0xB90090U : NV_USERMODE_NOTIFY_CHANNEL, nv_last_work_token);
                    for (int w = 0; w < 250; w++) {
                        __asm__ volatile("lfence" ::: "memory");
                        if (*nv_fence_va == 0x1337C0DEU)
                            break;
                        if (w == 100 && nv_gen == NV_GEN_TURING)
                            nv_wr32(0xB82200U, nv_last_work_token); /* NV_VIRTUAL_FUNCTION_PRIV_DOORBELL fallback */
                        nv_delay_ms(1);
                    }
                    uint32_t gp_get_val = 0U;
                    nv_pramin_read(userd_vram + 0x88U, &gp_get_val, 4U);
                    nv_pramin_read(inst_vram + 0x200U, &nv_diag_inst_pdb, 8U);
                    nv_last_gp_get = gp_get_val;
                    nv_hw_fence_val = *nv_fence_va;
                    nv_diag_pgraph_st  = nv_rd32(0x400700U);
                    nv_diag_fe_esr     = nv_rd32(0x404000U);
                    nv_diag_fault_addr = ((uint64_t)nv_rd32(0x100E64U) << 32) | nv_rd32(0x100E60U);
                    nv_diag_fault_info = nv_rd32(0x100E70U);
                    nv_diag_fault_st   = nv_rd32(0x100E74U);
                    /* Free boot fence channel so USERD page 0 is cleanly released before Mesa channels allocate */
                    (void)nv_gsp_rm_free_sync(nv_h_client, h_3d);
                    (void)nv_gsp_rm_free_sync(nv_h_client, h_ch);
                }
            }
            nv_bar1_restore_physical();
            nv_dump_gsp_logs();
        }
    }

    ksnprintf(nv_status_msg, sizeof(nv_status_msg),
              nv_rm_objects_ready ? "GSP-RM 535.113.01 ONLINE (WPR2 + VMM + 3D RM ready)"
                                  : "WPR2 LOCKED (waiting for GSP RISC-V RPC handshake)");
    boot_ok("NVIDIA: %s (%s %s)", nv_status_msg, nv_gpu_name, nv_chip_name);
    kfree(booter); kfree(bl);
    nv_publish_proc();
}

static void nv_bo_sync_to_vram(uint32_t handle)
{
    if (nv_sim_mode || !nv_bar0)
        return;
    struct nv_bo *bo = nv_bo_find(handle);
    if (!bo || bo->is_gart)
        return; /* Zero-copy coherent sysmem DMA mapped directly in GPU VMM */
    if (!bo->cpu_dirty && !bo->cpu_mapped)
        return; /* Pure-VRAM GPU render target/depth buffer: never overwrite GPU VRAM with stale shm! */
    if (nv_bar1_va && bo->vram_off + bo->size <= nv_bar1_map_sz) {
        drm_gem_copy_out(handle, (void *)(uintptr_t)(nv_bar1_va + bo->vram_off), (size_t)bo->size);
    } else {
        static uint8_t tmp[4096];
        for (uint64_t off = 0; off < bo->size; off += sizeof(tmp)) {
            size_t chunk = (bo->size - off) < sizeof(tmp) ? (size_t)(bo->size - off) : sizeof(tmp);
            if (drm_gem_copy_out_off(handle, off, tmp, chunk) == 0)
                nv_pramin_write(bo->vram_off + off, tmp, chunk);
        }
    }
    bo->cpu_dirty = false;
}

static void nv_bo_sync_from_vram(uint32_t handle)
{
    if (nv_sim_mode || !nv_bar0)
        return;
    struct nv_bo *bo = nv_bo_find(handle);
    if (!bo || bo->is_gart)
        return; /* Zero-copy coherent sysmem DMA mapped directly in GPU VMM */
    if (nv_bar1_va && bo->vram_off + bo->size <= nv_bar1_map_sz) {
        drm_gem_copy_in(handle, (const void *)(uintptr_t)(nv_bar1_va + bo->vram_off), (size_t)bo->size);
    } else {
        static uint8_t tmp[4096];
        for (uint64_t off = 0; off < bo->size; off += sizeof(tmp)) {
            size_t chunk = (bo->size - off) < sizeof(tmp) ? (size_t)(bo->size - off) : sizeof(tmp);
            nv_pramin_read(bo->vram_off + off, tmp, chunk);
            drm_gem_copy_in_off(handle, off, tmp, chunk);
        }
    }
}

void nvidia_gem_mark_mapped(uint32_t handle)
{
    struct nv_bo *bo = nv_bo_find(handle);
    if (bo) {
        bo->cpu_mapped = true;
        bo->cpu_dirty = true;
    }
}

/* DMA_BUF_IOCTL_SYNC(START|READ) from the Wayland compositor: finish every Wayland-presenting submit
 * (one wait per commit instead of one per client submit), then refresh any VRAM-backed exported BOs. */
void nvidia_dmabuf_read_begin(void)
{
    nv_dmabuf_sync_seen = true;
    nv_pf_syncs++;
    for (uint32_t i = 0; i < NV_MAX_CHANNELS; i++) {
        uint32_t seq = nv_pf_last_present[i];
        if (!nv_channels[i].used || !seq || nv_pf_reached(i, seq))
            continue;
        nv_pf_sync_waits++;
        if (!nv_pf_wait(i, seq, 100U))
            nv_pf_sync_to++;
    }
    int left = nv_exported_cnt;
    for (int bi = 0; bi < NV_MAX_BOS && left > 0; bi++) {
        if (nv_bos[bi].used && nv_bos[bi].exported) {
            nv_bo_sync_from_vram(nv_bos[bi].handle);
            left--;
        }
    }
}

void nvidia_gem_mark_exported(uint32_t handle)
{
    struct nv_bo *bo = nv_bo_find(handle);
    if (!bo)
        return;
    if (!bo->exported) {
        bo->exported = true;
        nv_exported_cnt++;
    }
    nv_bo_sync_from_vram(handle);
}

void nvidia_gem_import_notify(uint32_t handle, uint64_t size)
{
    if (!nv_present || !handle || nv_bo_find(handle))
        return;
    int slot = -1;
    for (int i = 0; i < NV_MAX_BOS; i++) {
        if (!nv_bos[i].used) { slot = i; break; }
    }
    if (slot < 0)
        return;
    uint64_t sz = ALIGN_UP(size ? size : 4096ULL, 4096ULL);
    uint64_t gva = ALIGN_UP(nv_gpu_va_cursor, 65536ULL);
    nv_gpu_va_cursor = gva + sz;
    if (nv_vmm_pd3_pa) {
        uint64_t np = sz >> 12;
        for (uint64_t pg = 0; pg < np; pg++) {
            uint64_t pa = drm_gem_page_pa(handle, pg);
            if (pa) nv_vmm_map_4k(gva + pg * 4096ULL, pa, true);
        }
        nv_vmm_flush_tlb();
        nv_vm_bindings++;
    }
    nv_bos[slot].used = true;
    nv_bos[slot].exported = true;
    nv_bos[slot].is_gart = true;
    nv_bos[slot].busy_seq = 0;
    nv_bos[slot].handle = handle;
    nv_bos[slot].size = sz;
    nv_bos[slot].vram_off = 0;
    nv_bos[slot].gpu_va = gva;
    nv_bos[slot].map_handle = (uint64_t)handle << 12;
    nv_bos[slot].domain = 4U; /* NOUVEAU_GEM_DOMAIN_GART (zero-copy coherent sysmem) */
    nv_bo_idx[handle & 16383U] = (uint16_t)(slot + 1);
    nv_exported_cnt++;
}

void nvidia_gem_close_notify(uint32_t handle)
{
    struct nv_bo *bo = nv_bo_find(handle);
    if (!bo)
        return;
    if (bo->exported && nv_exported_cnt > 0)
        nv_exported_cnt--;
    if (bo->gpu_va && bo->size)
        nv_vmm_unmap_range(bo->gpu_va, bo->size);
    if (bo->vram_off && bo->size)
        nv_vram_free(bo->vram_off, bo->size);
    bo->used = false;
    bo->exported = false;
    if (nv_bo_idx[handle & 16383U] == (uint16_t)((bo - nv_bos) + 1))
        nv_bo_idx[handle & 16383U] = 0;
}

/* ---- Full Nouveau DRM IOCTL Surface (Classic + Modern Mesa 25 VM_BIND/EXEC) ---- */
static int64_t nv_drm_ioctl(uint32_t nr, uint64_t arg)
{
    if (nv_sim_mode)
        kprintf("[nv-sim] drm_ioctl nr=0x%02x\n", nr);
    switch (nr) {
    case 0x00: { /* NOUVEAU_GETPARAM (exact Linux nouveau_drm.h ABI) */
        struct { uint64_t param, value; } p;
        if (!arg || !lx_ok(arg, sizeof(p), true)) return -14;
        memcpy(&p, (const void *)arg, sizeof(p));
        if (p.param == 3) p.value = nv_pdev.vendor ? nv_pdev.vendor : 0x10DEULL; /* PCI_VENDOR */
        else if (p.param == 4) p.value = nv_pdev.device;     /* PCI_DEVICE */
        else if (p.param == 5) p.value = 2;                  /* BUS_TYPE = PCIE */
        else if (p.param == 8) p.value = nv_vram_usable_top; /* FB_SIZE */
        else if (p.param == 9) p.value = 256ULL << 20;       /* AGP_SIZE */
        else if (p.param == 11) p.value = nv_chipset_id;     /* CHIPSET_ID */
        else if (p.param == 12) p.value = 0;                 /* VM_VRAM_BASE */
        else if (p.param == 13) p.value = 0x00000101ULL;     /* GRAPH_UNITS */
        else if (p.param == 14) p.value = nv_read_ptimer();  /* PTIMER_TIME */
        else if (p.param == 15) p.value = 1;                 /* HAS_BO_USAGE */
        else if (p.param == 16) p.value = 1;                 /* HAS_PAGEFLIP */
        else if (p.param == 17) p.value = 64;                /* EXEC_PUSH_MAX */
        else if (p.param == 18) p.value = nv_bar1_map_sz ? nv_bar1_map_sz : (256ULL << 20); /* VRAM_BAR_SIZE */
        else if (p.param == 19) p.value = nv_vram_in_use;    /* VRAM_USED */
        else if (p.param == 20) p.value = 1;                 /* HAS_VMA_TILEMODE */
        else p.value = 1;
        memcpy((void *)arg, &p, sizeof(p));
        return 0;
    }
    case 0x07: { /* DRM_NOUVEAU_NVIF (exact Linux MIT nvif/ioctl.h + cl0080.h ABI) */
        struct {
            uint8_t  version, type, pad[4], owner, route;
            uint64_t token, object;
        } hdr;
        if (!arg || !lx_ok(arg, sizeof(hdr), true)) return -14;
        memcpy(&hdr, (const void *)arg, sizeof(hdr));
        uint64_t pay = arg + sizeof(hdr);
        if (nv_sim_mode)
            kprintf("[nv-sim] nvif type=0x%02x obj=0x%llx\n", hdr.type, (unsigned long long)hdr.object);
        switch (hdr.type) {
        case 0x00: /* NVIF_IOCTL_V0_NOP */
            return 0;
        case 0x01: { /* NVIF_IOCTL_V0_SCLASS */
            struct { uint8_t version, count, pad[6]; } sc;
            if (!lx_ok(pay, sizeof(sc), true)) return -14;
            memcpy(&sc, (const void *)pay, sizeof(sc));
            static const int32_t classes[] = {
                0x0080, 0x2080, 0x902D, 0xA140,
                (int32_t)TURING_CHANNEL_GPFIFO_A,
                (int32_t)TURING_A_3D,
                0xC5C0, /* TURING_COMPUTE_A */
                (int32_t)TURING_DMA_COPY_A,
            };
            uint8_t total = (uint8_t)(sizeof(classes) / sizeof(classes[0]));
            uint8_t n = sc.count < total ? sc.count : total;
            struct { int32_t oclass; int16_t minver, maxver; } ent;
            for (uint8_t i = 0; i < n; i++) {
                ent.oclass = classes[i]; ent.minver = 0; ent.maxver = 0;
                if (lx_ok(pay + sizeof(sc) + (uint64_t)i * sizeof(ent), sizeof(ent), true))
                    memcpy((void *)(pay + sizeof(sc) + (uint64_t)i * sizeof(ent)), &ent, sizeof(ent));
            }
            sc.count = total;
            memcpy((void *)pay, &sc, sizeof(sc));
            return 0;
        }
        case 0x02: { /* NVIF_IOCTL_V0_NEW */
            /* Engine classes are already allocated on the channel in NOUVEAU_CHANNEL_ALLOC;
             * do not send unawaited async RPCs here that can race or stall CMDQ/MSGQ. */
            return 0;
        }
        case 0x03: /* NVIF_IOCTL_V0_DEL */
            return 0;
        case 0x04: { /* NVIF_IOCTL_V0_MTHD */
            struct { uint8_t version, method, pad[6]; } mt;
            if (!lx_ok(pay, sizeof(mt), false)) return -14;
            memcpy(&mt, (const void *)pay, sizeof(mt));
            uint64_t dptr = pay + sizeof(mt);
            if (nv_sim_mode)
                kprintf("[nv-sim] nvif MTHD mthd=0x%02x\n", mt.method);
            if (mt.method == 0x00) { /* NV_DEVICE_V0_INFO */
                uint8_t ver = 0;
                if (lx_ok(dptr, 1, false))
                    memcpy(&ver, (const void *)dptr, 1);
                if (nv_sim_mode)
                    kprintf("[nv-sim] nvif DEVICE_INFO ver=%u ok=%d chip=0x%x vram=%llu\n",
                            ver, lx_ok(dptr, 104, true) ? 1 : 0, nv_chipset_id, (unsigned long long)nv_vram_usable_top);
                if (ver == 0) {
                    struct {
                        uint8_t  version, platform;
                        uint16_t chipset;
                        uint8_t  revision, family, pad[2];
                        uint64_t ram_size, ram_user;
                        char     chip[16];
                        char     name[64];
                    } inf;
                    if (lx_ok(dptr, sizeof(inf), true)) {
                        memset(&inf, 0, sizeof(inf));
                        inf.version = 0;
                        inf.platform = 0x03; /* NV_DEVICE_INFO_V0_PCIE */
                        inf.chipset = (uint16_t)nv_chipset_id;
                        inf.revision = 0xA1;
                        inf.family = (nv_gen == NV_GEN_AMPERE) ? 0x0d :
                                     (nv_gen == NV_GEN_ADA) ? 0x0e :
                                     (nv_gen == NV_GEN_BLACKWELL) ? 0x10 : 0x0c; /* NV_DEVICE_INFO_V0_TURING */
                        inf.ram_size = nv_vram_bytes;
                        inf.ram_user = nv_vram_usable_top;
                        strlcpy(inf.chip, nv_chip_name, sizeof(inf.chip));
                        strlcpy(inf.name, nv_gpu_name, sizeof(inf.name));
                        memcpy((void *)dptr, &inf, sizeof(inf));
                    }
                } else if (ver == 1) {
                    struct { uint8_t version, count, pad[6]; } v1;
                    if (lx_ok(dptr, sizeof(v1), false)) {
                        memcpy(&v1, (const void *)dptr, sizeof(v1));
                        uint8_t n = v1.count > 16 ? 16 : v1.count;
                        for (uint8_t i = 0; i < n; i++) {
                            struct { uint64_t mthd, data; } q;
                            uint64_t qp = dptr + sizeof(v1) + (uint64_t)i * sizeof(q);
                            if (!lx_ok(qp, sizeof(q), true)) break;
                            memcpy(&q, (const void *)qp, sizeof(q));
                            if (q.mthd == ((1ULL << 32) | 0x00000000ULL)) q.data = 1;           /* RUNLISTS */
                            else if (q.mthd == ((1ULL << 32) | 0x00000001ULL)) q.data = 16;     /* CHANNELS */
                            else if (q.mthd == ((1ULL << 32) | 0x00000100ULL)) q.data = 0x83;   /* SW|GR|CE */
                            else if (q.mthd == ((1ULL << 32) | 0x00000101ULL)) q.data = 16;     /* RUNLIST_CHANNELS */
                            else q.mthd = ~0ULL;                                                /* INVALID */
                            memcpy((void *)qp, &q, sizeof(q));
                        }
                    }
                }
            } else if (mt.method == 0x01) { /* NV_DEVICE_V0_TIME */
                struct { uint8_t version, pad[7]; uint64_t time; } tm;
                if (lx_ok(dptr, sizeof(tm), true)) {
                    memset(&tm, 0, sizeof(tm));
                    tm.time = nv_read_ptimer();
                    memcpy((void *)dptr, &tm, sizeof(tm));
                }
            }
            return 0;
        }
        default:
            return 0;
        }
    }
    case 0x10: { /* DRM_NOUVEAU_VM_INIT (Mesa 25 modern VM_BIND) */
        nv_vmm_init();
        return 0;
    }
    case 0x11: { /* DRM_NOUVEAU_VM_BIND (exact Linux drm_nouveau_vm_bind / _op ABI) */
        struct {
            uint32_t op_count, flags, wait_count, sig_count;
            uint64_t wait_ptr, sig_ptr, op_ptr;
        } req;
        struct {
            uint32_t op, flags, handle, pad;
            uint64_t addr, bo_offset, range;
        } op;
        if (!arg || !lx_ok(arg, sizeof(req), false)) return -14;
        memcpy(&req, (const void *)arg, sizeof(req));
        nv_vmm_init();
        uint32_t n = req.op_count > 512 ? 512 : req.op_count;
        for (uint32_t k = 0; k < n; k++) {
            if (!req.op_ptr || !lx_ok(req.op_ptr + (uint64_t)k * sizeof(op), sizeof(op), false))
                break;
            memcpy(&op, (const void *)(req.op_ptr + (uint64_t)k * sizeof(op)), sizeof(op));
            if (op.op == 0) { /* DRM_NOUVEAU_VM_BIND_OP_MAP */
                struct nv_bo *vbo = nv_bo_find(op.handle);
                if (vbo) {
                    uint64_t sz = op.range ? op.range : vbo->size;
                    if (vbo->is_gart) {
                        uint64_t np = (sz + 4095ULL) / 4096ULL;
                        uint64_t p0 = op.bo_offset >> 12;
                        for (uint64_t pg = 0; pg < np; pg++) {
                            uint64_t pa = drm_gem_page_pa(op.handle, p0 + pg);
                            if (pa) nv_vmm_map_4k(op.addr + pg * 4096ULL, pa, true);
                        }
                        nv_vmm_flush_tlb();
                        nv_vm_bindings++;
                    } else {
                        uint64_t pte_kind = nv_turing_pte_kind(vbo->tile_flags, false);
                        uint64_t np = (sz + 4095ULL) / 4096ULL;
                        for (uint64_t pg = 0; pg < np; pg++)
                            nv_vmm_map_4k_flags(op.addr + pg * 4096ULL, vbo->vram_off + op.bo_offset + pg * 4096ULL, false, pte_kind);
                        nv_vmm_flush_tlb();
                        nv_vm_bindings++;
                    }
                }
            } else if (op.op == 1 && op.range) { /* DRM_NOUVEAU_VM_BIND_OP_UNMAP */
                nv_vmm_unmap_range(op.addr, op.range);
            }
        }
        return 0;
    }
    case 0x12: { /* DRM_NOUVEAU_EXEC (exact Linux drm_nouveau_exec / _push ABI) */
        struct {
            uint32_t channel, push_count, wait_count, sig_count;
            uint64_t wait_ptr, sig_ptr, push_ptr;
        } ex;
        struct {
            uint64_t va;
            uint32_t va_len, flags;
        } ep;
        if (!arg || !lx_ok(arg, sizeof(ex), false)) return -14;
        memcpy(&ex, (const void *)arg, sizeof(ex));
        for (int i = 0; i < NV_MAX_CHANNELS; i++) {
            if (nv_channels[i].used && nv_channels[i].id == ex.channel) {
                struct nv_channel *ch = &nv_channels[i];
                if (ch->gpfifo_entries && ch->gpfifo_vram_off) {
                    volatile uint64_t *gp = (volatile uint64_t *)P2V(ch->gpfifo_vram_off);
                    uint32_t np = ex.push_count > 512 ? 512 : ex.push_count;
                    for (uint32_t k = 0; k < np; k++) {
                        uint64_t gva = 0, len_dw = 0;
                        if (ex.push_ptr && lx_ok(ex.push_ptr + (uint64_t)k * sizeof(ep), sizeof(ep), false)) {
                            memcpy(&ep, (const void *)(ex.push_ptr + (uint64_t)k * sizeof(ep)), sizeof(ep));
                            gva = ep.va;
                            len_dw = ep.va_len >> 2;
                        }
                        uint32_t put = ch->gpfifo_put % ch->gpfifo_entries;
                        gp[put] = (gva & ~3ULL) | ((len_dw & 0x1FFFFFULL) << 42);
                        __asm__ volatile("clflush (%0)" :: "r"((void *)&gp[put]) : "memory");
                        {
                            struct nv_bo *xb = NULL;
                            for (int bi = 0; bi < NV_MAX_BOS; bi++) {
                                if (nv_bos[bi].used && gva >= nv_bos[bi].gpu_va &&
                                    gva < nv_bos[bi].gpu_va + nv_bos[bi].size) { xb = &nv_bos[bi]; break; }
                            }
                            nv_gp_ovf_check(ch, put);
                            nv_push_record(ch, put, gp[put], gva, len_dw, xb, xb ? gva - xb->gpu_va : 0,
                                           (uint64_t)ep.va_len, false);
                        }
                        ch->gpfifo_put = (put + 1U) % ch->gpfifo_entries;
                    }
                    if (ch->userd_vram_off) {
                        uint32_t gput = ch->gpfifo_put;
                        nv_pramin_write(ch->userd_vram_off + 0x8CU, &gput, 4U);
                        (void)nv_rd32(NV_PBUS_BAR0_WINDOW);
                    }
                    if (nv_rm_objects_ready) {
                        __asm__ volatile("sfence" ::: "memory");
                        nv_wr32(nv_gen >= NV_GEN_AMPERE ? 0xB90090U : NV_USERMODE_NOTIFY_CHANNEL, ch->work_submit_token);
                    }
                }
                nv_fence_seq++;
                nv_exec_submits++;
                break;
            }
        }
        return 0;
    }
    case 0x40: { /* DRM_NOUVEAU_GEM_NEW (exact 48-byte Linux drm_nouveau_gem_new ABI) */
        struct {
            uint32_t handle, domain;
            uint64_t size, offset, map_handle;
            uint32_t tile_mode, tile_flags;
            uint32_t channel_hint, align;
        } req;
        if (!arg || !lx_ok(arg, sizeof(req), true)) return -14;
        memcpy(&req, (const void *)arg, sizeof(req));
        uint64_t sz = ALIGN_UP(req.size ? req.size : 4096, 4096);
        int slot = -1;
        for (int i = 0; i < NV_MAX_BOS; i++) {
            if (!nv_bos[i].used) { slot = i; break; }
        }
        if (slot < 0) return -28;
        /* Tiled VRAM BOs (depth/Z and block-linear 3D render targets) MUST live in real VRAM:
         * Turing 3D-Z ROP rejects kind=0x06 in SYSMEM (XID 13: 3D-Z SYSMEM KIND Violation)!
         * Keep linear/GART/Wayland dmabuf BOs in zero-copy coherent SYSMEM. */
        bool is_gart = !((req.domain & 2U) && (req.tile_flags != 0U || req.tile_mode != 0U));
        uint64_t off = is_gart ? 0ULL : nv_vram_alloc(sz, req.align ? req.align : 4096);
        if (!is_gart && !off) {
            if (req.domain & 4U) is_gart = true; /* Graceful GART fallback if VRAM is full */
            else return -12;
        }
        uint32_t gem_h = 0;
        if (drm_alloc_gem(sz, &gem_h) != 0 || !gem_h) {
            if (off) nv_vram_free(off, sz);
            return -12;
        }
        uint64_t gva_align = (req.align > 65536ULL) ? req.align : 65536ULL;
        uint64_t gva = ALIGN_UP(nv_gpu_va_cursor, gva_align);
        nv_gpu_va_cursor = gva + sz;
        if (nv_vmm_pd3_pa) {
            uint64_t pte_kind = nv_turing_pte_kind(req.tile_flags, is_gart);
            if (is_gart) {
                uint64_t np = sz >> 12;
                for (uint64_t pg = 0; pg < np; pg++) {
                    uint64_t pa = drm_gem_page_pa(gem_h, pg);
                    if (pa) nv_vmm_map_4k_flags(gva + pg * 4096ULL, pa, true, pte_kind);
                }
                nv_vmm_flush_tlb();
                nv_vm_bindings++;
            } else {
                uint64_t np = sz >> 12;
                for (uint64_t pg = 0; pg < np; pg++)
                    nv_vmm_map_4k_flags(gva + pg * 4096ULL, off + pg * 4096ULL, false, pte_kind);
                nv_vmm_flush_tlb();
                nv_vm_bindings++;
            }
        }
        nv_bos[slot].used = true;
        nv_bos[slot].exported = false;
        nv_bos[slot].is_gart = is_gart;
        nv_bos[slot].busy_seq = 0;
        nv_bos[slot].cpu_mapped = false;
        nv_bos[slot].cpu_dirty = false;
        nv_bos[slot].handle = gem_h;
        nv_bo_idx[gem_h & 16383U] = (uint16_t)(slot + 1);
        nv_bos[slot].size = sz;
        nv_bos[slot].vram_off = off;
        nv_bos[slot].gpu_va = gva;
        nv_bos[slot].map_handle = (uint64_t)gem_h << 12;
        nv_bos[slot].domain = (req.domain & 2U) ? 2U : 4U; /* Report requested placement domain while backing with coherent sysmem */
        nv_bos[slot].tile_mode = req.tile_mode;
        nv_bos[slot].tile_flags = req.tile_flags;
        req.handle = nv_bos[slot].handle;
        req.domain = nv_bos[slot].domain;
        req.size = nv_bos[slot].size;
        req.offset = gva;
        req.map_handle = nv_bos[slot].map_handle;
        memcpy((void *)arg, &req, sizeof(req));
        return 0;
    }
    case 0x42: { /* DRM_NOUVEAU_GEM_CPU_PREP: wait for GPU idle + sync GPU VRAM writes back to CPU shm */
        struct { uint32_t handle, flags; } prep;
        if (arg && lx_ok(arg, sizeof(prep), false)) {
            memcpy(&prep, (const void *)arg, sizeof(prep));
            struct nv_bo *pbo = nv_bo_find(prep.handle);
            /* uapi: NOUVEAU_GEM_CPU_PREP_NOWAIT = 1, NOUVEAU_GEM_CPU_PREP_WRITE = 4 */
            if (!nv_sim_mode && nv_rm_objects_ready) {
                if (pbo && pbo->busy_seq) {
                    if (!nv_pf_reached(pbo->busy_slot, pbo->busy_seq)) {
                        if (prep.flags & 1U) {
                            nv_pf_prep_busy++;
                            return -16; /* -EBUSY */
                        }
                        nv_pf_prep_waits++;
                        (void)nv_pf_wait(pbo->busy_slot, pbo->busy_seq, 500U);
                    }
                    if (nv_pf_reached(pbo->busy_slot, pbo->busy_seq))
                        pbo->busy_seq = 0;
                } else if (!(prep.flags & 1U)) {
                    for (int w = 0; w < 2 && nv_rd32(0x00400700U) != 0; w++)
                        nv_delay_ms(1);
                }
            }
            nv_bo_sync_from_vram(prep.handle);
            if (pbo && (prep.flags & 4U)) /* NOUVEAU_GEM_CPU_PREP_WRITE */
                pbo->cpu_dirty = true;
        }
        return 0;
    }
    case 0x43: { /* DRM_NOUVEAU_GEM_CPU_FINI: flush CPU shm writes into BAR1 VRAM */
        struct { uint32_t handle; } fini;
        if (arg && lx_ok(arg, sizeof(fini), false)) {
            memcpy(&fini, (const void *)arg, sizeof(fini));
            struct nv_bo *fbo = nv_bo_find(fini.handle);
            if (fbo) fbo->cpu_dirty = true;
            nv_bo_sync_to_vram(fini.handle);
        }
        return 0;
    }
    case 0x44: { /* DRM_NOUVEAU_GEM_INFO (exact 40-byte Linux drm_nouveau_gem_info ABI) */
        struct {
            uint32_t handle, domain;
            uint64_t size, offset, map_handle;
            uint32_t tile_mode, tile_flags;
        } info;
        if (!arg || !lx_ok(arg, sizeof(info), true)) return -14;
        memcpy(&info, (const void *)arg, sizeof(info));
        struct nv_bo *ibo = nv_bo_find(info.handle);
        if (ibo) {
            info.domain = ibo->domain;
            info.size = ibo->size;
            info.offset = ibo->gpu_va;
            info.map_handle = ibo->map_handle;
            info.tile_mode = ibo->tile_mode;
            info.tile_flags = ibo->tile_flags;
            memcpy((void *)arg, &info, sizeof(info));
            return 0;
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
        struct {
            uint64_t user_priv;
            uint32_t handle, read_domains, write_domains, valid_domains;
            uint32_t presumed_valid, presumed_domain;
            uint64_t presumed_offset;
        } bo_ent;
        /* Apply pushbuf relocs (NOUVEAU_GEM_RELOC_LOW / HIGH / OR) before BAR1 sync */
        if (pb.nr_relocs && pb.relocs && pb.buffers) {
            struct { uint32_t reloc_bo_index, reloc_bo_offset, bo_index, flags, data, vor, tor; } rl;
            uint32_t nrel = pb.nr_relocs > 4096 ? 4096 : pb.nr_relocs;
            for (uint32_t r = 0; r < nrel; r++) {
                uint64_t rp = pb.relocs + (uint64_t)r * sizeof(rl);
                if (!lx_ok(rp, sizeof(rl), false)) break;
                memcpy(&rl, (const void *)rp, sizeof(rl));
                if (rl.reloc_bo_index >= pb.nr_buffers || rl.bo_index >= pb.nr_buffers) continue;
                uint64_t rbp = pb.buffers + (uint64_t)rl.reloc_bo_index * sizeof(bo_ent);
                uint64_t tbp = pb.buffers + (uint64_t)rl.bo_index * sizeof(bo_ent);
                if (!lx_ok(rbp, sizeof(bo_ent), false) || !lx_ok(tbp, sizeof(bo_ent), false)) continue;
                typeof(bo_ent) rbo, tbo;
                memcpy(&rbo, (const void *)rbp, sizeof(rbo));
                memcpy(&tbo, (const void *)tbp, sizeof(tbo));
                uint64_t tgva = 0; uint32_t tdom = 2;
                struct nv_bo *tbo_ptr = nv_bo_find(tbo.handle);
                if (tbo_ptr) { tgva = tbo_ptr->gpu_va; tdom = tbo_ptr->domain; }
                uint64_t addr = tgva + rl.data;
                uint32_t val = 0;
                if (rl.flags & 1U) val = (uint32_t)addr;             /* LOW */
                else if (rl.flags & 2U) val = (uint32_t)(addr >> 32);/* HIGH */
                if (rl.flags & 4U) val |= (tdom & 2U) ? rl.vor : rl.tor; /* OR */
                drm_gem_write32(rbo.handle, rl.reloc_bo_offset, val);
                struct nv_bo *rbo_ptr = nv_bo_find(rbo.handle);
                if (rbo_ptr) rbo_ptr->cpu_dirty = true;
            }
        }
        /* Linear-RT + zeta workaround: patch the pushbuffers in place (after relocs, before BO sync/GP write) */
        if (nv_linear_rt_zeta_workaround && ch && !nv_sim_mode && pb.push && pb.buffers && pb.nr_buffers &&
            ch->gpfifo_entries && !__sync_lock_test_and_set(&nv_zp_busy, 1)) {
            struct { uint32_t bo_index, pad; uint64_t offset, length; } zpe;
            struct { uint64_t user_priv; uint32_t handle, rd, wd, vd, pv, pdm; uint64_t po; } zbe;
            uint32_t zslot = (uint32_t)(ch - nv_channels);
            uint32_t znp = pb.nr_push > 512 ? 512 : pb.nr_push;
            for (uint32_t k = 0; k < znp && zslot < NV_MAX_CHANNELS; k++) {
                uint64_t pp = pb.push + (uint64_t)k * sizeof(zpe);
                if (!lx_ok(pp, sizeof(zpe), false)) break;
                memcpy(&zpe, (const void *)pp, sizeof(zpe));
                uint64_t zn = (zpe.length & 0x7FFFFFULL) >> 2;
                uint64_t zbp = pb.buffers + (uint64_t)zpe.bo_index * sizeof(zbe);
                if (zn == 0 || zpe.bo_index >= pb.nr_buffers || !lx_ok(zbp, sizeof(zbe), false)) continue;
                if (zn > NV_ZP_MAXDW) { nv_zp_oversize++; continue; }
                memcpy(&zbe, (const void *)zbp, sizeof(zbe));
                struct nv_bo *zbo = nv_bo_find(zbe.handle);
                if (!zbo || zpe.offset + zn * 4U > zbo->size) continue;
                if (drm_gem_copy_out_off(zbo->handle, zpe.offset, nv_zp_buf, (size_t)zn * 4U) != 0) continue;
                struct nv_zp_state *zs = &nv_zp[zslot];
                uint32_t z0 = zs->zeta_off, c0 = zs->clear_masked, l0 = zs->rt0_linear_seen;
                uint32_t zp = nv_zpatch_walk(nv_zp_buf, (uint32_t)zn, zs);
                nv_zp_zeta_off += zs->zeta_off - z0;
                nv_zp_clear_masked += zs->clear_masked - c0;
                nv_zp_linear_seen += zs->rt0_linear_seen - l0;
                if (zp) {
                    if (drm_gem_copy_in_off(zbo->handle, zpe.offset, nv_zp_buf, (size_t)zn * 4U) == 0)
                        zbo->cpu_dirty = true;
                    nv_zp_last_gp = (ch->gpfifo_put + k) % ch->gpfifo_entries;
                }
            }
            __sync_lock_release(&nv_zp_busy);
        }
        /* Sync all referenced BOs (shm -> BAR1 VRAM) and validate presumed GPU VAs (O(1) lookup) */
        uint32_t nbufs = pb.nr_buffers > 1024 ? 1024 : pb.nr_buffers;
        bool present_hit = false; /* references an exported (Wayland/PRIME) BO */
        for (uint32_t b = 0; b < nbufs; b++) {
            uint64_t bp = pb.buffers + (uint64_t)b * sizeof(bo_ent);
            if (!pb.buffers || !lx_ok(bp, sizeof(bo_ent), true))
                break;
            memcpy(&bo_ent, (const void *)bp, sizeof(bo_ent));
            struct nv_bo *pbo = nv_bo_find(bo_ent.handle);
            if (pbo) {
                if (pbo->exported)
                    present_hit = true;
                if (pbo->cpu_dirty || (pbo->cpu_mapped && !(bo_ent.write_domains & 2U)))
                    nv_bo_sync_to_vram(bo_ent.handle);
                if (!bo_ent.presumed_valid || bo_ent.presumed_offset != pbo->gpu_va) {
                    bo_ent.presumed_valid = 1;
                    bo_ent.presumed_domain = pbo->domain;
                    bo_ent.presumed_offset = pbo->gpu_va;
                    memcpy((void *)bp, &bo_ent, sizeof(bo_ent));
                }
            }
        }
        if (ch && ch->gpfifo_entries && ch->gpfifo_vram_off) {
            struct { uint32_t bo_index, pad; uint64_t offset, length; } push_ent;
            volatile uint64_t *gp = (volatile uint64_t *)P2V(ch->gpfifo_vram_off);
            uint32_t npush = pb.nr_push > 512 ? 512 : pb.nr_push;
            for (uint32_t k = 0; k < npush; k++) {
                uint64_t gva = 0, len_dw = 0;
                struct nv_bo *rec_bo = NULL;
                uint64_t rec_off = 0, rec_len = 0;
                if (pb.push && lx_ok(pb.push + (uint64_t)k * sizeof(push_ent), sizeof(push_ent), false)) {
                    memcpy(&push_ent, (const void *)(pb.push + (uint64_t)k * sizeof(push_ent)), sizeof(push_ent));
                    len_dw = (push_ent.length & 0x7FFFFFULL) >> 2;
                    rec_off = push_ent.offset;
                    rec_len = push_ent.length;
                    if (pb.buffers && push_ent.bo_index < pb.nr_buffers &&
                        lx_ok(pb.buffers + (uint64_t)push_ent.bo_index * sizeof(bo_ent), sizeof(bo_ent), false)) {
                        memcpy(&bo_ent, (const void *)(pb.buffers + (uint64_t)push_ent.bo_index * sizeof(bo_ent)), sizeof(bo_ent));
                        struct nv_bo *pbo = nv_bo_find(bo_ent.handle);
                        if (pbo) {
                            gva = pbo->gpu_va + push_ent.offset;
                            rec_bo = pbo;
                        }
                    }
                }
                /* Bisect mode: split + fence the first pushes of this channel; remainder (if any) goes normally */
                {
                    uint32_t bpidx = 0;
                    uint32_t bdone = nv_bisect_push(ch, rec_bo, rec_off, gva, len_dw, &bpidx);
                    if (bdone) {
                        if (bdone >= len_dw) {
                            /* logical push index as ring slot so the PBDEC first-16 capture keeps working */
                            nv_push_record(ch, bpidx, (gva & ~3ULL) | ((len_dw & 0x1FFFFFULL) << 42), gva,
                                           len_dw, rec_bo, rec_off, rec_len, true);
                            continue;
                        }
                        gva += (uint64_t)bdone * 4U;
                        rec_off += (uint64_t)bdone * 4U;
                        rec_len -= (uint64_t)bdone * 4U;
                        len_dw -= bdone;
                    }
                }
                nv_gp_wait_ring(ch); /* GPFIFO overflow fix: bounded wait only when the ring is full */
                uint32_t put = ch->gpfifo_put % ch->gpfifo_entries;
                uint64_t sync_bit = (push_ent.length & 0x00800000U) ? (1ULL << 63) : 0ULL;
                gp[put] = (gva & ~3ULL) | ((len_dw & 0x1FFFFFULL) << 42) | sync_bit;
                __asm__ volatile("clflush (%0)" :: "r"((void *)&gp[put]) : "memory");
                nv_gp_ovf_check(ch, put);
                nv_push_record(ch, put, gp[put], gva, len_dw, rec_bo, rec_off, rec_len, true);
                ch->gpfifo_put = (put + 1U) % ch->gpfifo_entries;
            }
            /* Completion fence for this whole submission (queued behind it, WFI) */
            uint32_t pf_seq = nv_rm_objects_ready ? nv_pf_emit(ch, present_hit) : 0U;
            if (ch->userd_vram_off) {
                uint32_t gput = ch->gpfifo_put;
                nv_pramin_write(ch->userd_vram_off + 0x8CU, &gput, 4U);
                (void)nv_rd32(NV_PBUS_BAR0_WINDOW);
                nv_last_gp_put = ch->gpfifo_put;
            }
            if (nv_rm_objects_ready) {
                __asm__ volatile("sfence" ::: "memory");
                nv_wr32(nv_gen >= NV_GEN_AMPERE ? 0xB90090U : NV_USERMODE_NOTIFY_CHANNEL, ch->work_submit_token);
            }
            if (ch->userd_vram_off) {
                uint32_t gget = 0;
                nv_pramin_read(ch->userd_vram_off + 0x88U, &gget, 4U);
                nv_last_gp_get = gget;
                nv_ch_gget[ch - nv_channels] = gget;
            }
            nv_fence_seq++;
            nv_exec_submits++;
            /* Remember which submission last used each BO (CPU_PREP waits for exactly that) */
            if (pf_seq) {
                uint8_t pslot = (uint8_t)(ch - nv_channels);
                for (uint32_t b = 0; b < nbufs; b++) {
                    uint64_t bp = pb.buffers + (uint64_t)b * sizeof(bo_ent);
                    if (!lx_ok(bp, sizeof(bo_ent), false))
                        break;
                    memcpy(&bo_ent, (const void *)bp, sizeof(bo_ent));
                    struct nv_bo *pbo = nv_bo_find(bo_ent.handle);
                    if (pbo) {
                        pbo->busy_seq = pf_seq;
                        pbo->busy_slot = pslot;
                    }
                }
            }
            /* Wayland PRIME swapchain BO: until the compositor starts calling DMA_BUF_IOCTL_SYNC, it reads the BO right after this ioctl returns, so the
             * frame must be finished first (Linux gets this from implicit dma-buf fences).  Bounded. */
            if (present_hit && pf_seq)
                nv_pf_last_present[ch - nv_channels] = pf_seq;
            if (present_hit && nv_exported_cnt > 0 && !(nv_dmabuf_sync_seen && pf_seq)) {
                if (pf_seq) {
                    nv_pf_present_waits++;
                    if (!nv_pf_wait((uint32_t)(ch - nv_channels), pf_seq, 100U))
                        nv_pf_present_to++;
                } else if (!nv_sim_mode && nv_rm_objects_ready && ch->userd_vram_off) {
                    /* no fence available: old bounded 2 ms idle poll */
                    for (int w = 0; w < 2; w++) {
                        uint32_t gget = 0;
                        nv_pramin_read(ch->userd_vram_off + 0x88U, &gget, 4U);
                        nv_ch_gget[ch - nv_channels] = gget;
                        if (gget == ch->gpfifo_put && nv_rd32(0x00400700U) == 0)
                            break;
                        nv_delay_ms(1);
                    }
                }
                int left = nv_exported_cnt;
                for (int bi = 0; bi < NV_MAX_BOS && left > 0; bi++) {
                    if (nv_bos[bi].used && nv_bos[bi].exported) {
                        nv_bo_sync_from_vram(nv_bos[bi].handle);
                        left--;
                    }
                }
            }
        }
        pb.vram_available = nv_vram_usable_top - nv_vram_cursor;
        pb.gart_available = 256ULL << 20;
        memcpy((void *)arg, &pb, sizeof(pb));
        return 0;
    }
    case 0x02: { /* NOUVEAU_CHANNEL_ALLOC */
        struct { uint32_t fb_ctxdma_handle, tt_ctxdma_handle, channel, pushbuf_domains; } ch;
        if (!arg || !lx_ok(arg, sizeof(ch), true)) return -14;
        memcpy(&ch, (const void *)arg, sizeof(ch));
        for (int i = 0; i < NV_MAX_CHANNELS; i++) {
            if (!nv_channels[i].used) {
                uint64_t userd = nv_vram_alloc(4096ULL, 4096ULL);
                uint64_t gpfifo = pmm_alloc_zero();
                if (!userd || !gpfifo) return -12;
                nv_channels[i].used = true;
                nv_channels[i].id = nv_next_chan++;
                nv_channels[i].h_channel = nv_next_obj_h++;
                nv_channels[i].h_3d      = nv_next_obj_h++;
                nv_channels[i].h_copy    = nv_next_obj_h++;
                nv_channels[i].h_2d      = nv_next_obj_h++;
                nv_channels[i].h_i2m     = nv_next_obj_h++;
                nv_channels[i].h_compute = nv_next_obj_h++;
                nv_channels[i].userd_vram_off = userd;
                nv_channels[i].gpfifo_vram_off = gpfifo;
                nv_channels[i].gpfifo_put = 0;
                nv_channels[i].gpfifo_entries = NV_GPFIFO_ENTS;
                nv_channels[i].work_submit_token = nv_channels[i].id;
                nv_bis_open((uint32_t)i, nv_channels[i].id);
                nv_pf_open((uint32_t)i);
                if (nv_rm_objects_ready) {
                    uint32_t mb_pages  = (nv_mthdbuf_sz + 4095U) / 4096U;
                    uint64_t inst_vram = nv_vram_alloc(4096ULL, 4096ULL);
                    uint64_t inst_tmp  = pmm_alloc_zero();
                    uint64_t mthdbuf   = pmm_alloc_contig(mb_pages);
                    if (inst_vram && inst_tmp) {
                        nv_vmm_join_inst(inst_tmp);
                        nv_pramin_write(inst_vram, P2V(inst_tmp), 4096U);
                        memset(P2V(inst_tmp), 0, 4096U);
                        nv_pramin_write(userd, P2V(inst_tmp), 4096U);
                        pmm_free(inst_tmp);
                    }
                    if (mthdbuf) memset(P2V(mthdbuf), 0, (size_t)mb_pages * 4096U);
                    uint64_t gpfifo_gva = 0x0E000000ULL + (uint64_t)i * 0x10000ULL;
                    if (nv_vmm_pd3_pa) {
                        nv_vmm_map_4k(gpfifo_gva, gpfifo, true);
                        nv_vmm_flush_tlb();
                    }
                    struct gsp_channel_alloc_params cp;
                    memset(&cp, 0, sizeof(cp));
                    cp.gp_fifo_offset = gpfifo_gva;
                    cp.gp_fifo_entries = NV_GPFIFO_ENTS;
                    /* Unique USERD page per channel (bits 20:12 = page, bit 21 = PAGE_FIXED) so channels never collide! */
                    cp.flags = (1U << 21) | (((uint32_t)(i + 1) & 0x1FFU) << 12);
                    cp.h_va_space = nv_h_vaspace;
                    cp.engine_type = 1U;  /* NV2080_ENGINE_TYPE_GRAPHICS */
                    cp.subdevice_id = 0U;
                    cp.instance_mem.base = inst_vram;
                    cp.instance_mem.size = 4096ULL;
                    cp.instance_mem.address_space = 2U; /* ADDR_FBMEM */
                    cp.instance_mem.cache_attrib = 1U;  /* UNCACHED */
                    cp.userd_mem.base = userd;
                    cp.userd_mem.size = 0x200ULL;
                    cp.userd_mem.address_space = 2U;
                    cp.userd_mem.cache_attrib = 1U;
                    cp.ramfc_mem.base = inst_vram;
                    cp.ramfc_mem.size = 0x200ULL;
                    cp.ramfc_mem.address_space = 2U;
                    cp.ramfc_mem.cache_attrib = 1U;
                    cp.mthdbuf_mem.base = mthdbuf;
                    cp.mthdbuf_mem.size = nv_mthdbuf_sz;
                    cp.mthdbuf_mem.address_space = 1U;
                    cp.mthdbuf_mem.cache_attrib = 0U;
                    cp.internal_flags = (1U << 2) | (1U << 4); /* USER | ERR_NONE | ECC_NONE */
                    if (nv_gsp_rm_alloc_sync(nv_h_client, nv_h_device, nv_channels[i].h_channel,
                                             nv_gpfifo_class, &cp, sizeof(cp)) == 0U) {
                        struct { uint32_t engine_type; } bind_p = { 1U };
                        (void)nv_gsp_rm_control_sync(nv_h_client, nv_channels[i].h_channel,
                                                     NVA06F_CTRL_CMD_BIND, &bind_p, sizeof(bind_p));
                        struct { uint8_t bEnable; uint8_t bSkipSubmit; } sched = { 1, 0 };
                        (void)nv_gsp_rm_control_sync(nv_h_client, nv_channels[i].h_channel,
                                                     NVA06F_CTRL_CMD_GPFIFO_SCHEDULE, &sched, sizeof(sched));
                        nv_vmm_join_inst_vram(inst_vram);
                        nv_vmm_flush_tlb();
                        (void)nv_gr_promote_channel(nv_channels[i].h_channel, false);
                        nv_diag_st_3d = nv_gsp_rm_alloc_sync(nv_h_client, nv_channels[i].h_channel, nv_channels[i].h_3d,
                                                             nv_3d_class, NULL, 0);
                        /* TURING_DMA_COPY_A (0xC5B5) requires NVB0B5_ALLOCATION_PARAMETERS (version=0: CE instance).
                         * Try GRCE instances (3, 4, 2, 1, 0) until GSP-RM binds the copy engine sharing our GR runlist. */
                        static const uint32_t ce_try[5] = { 3U, 4U, 2U, 1U, 0U };
                        nv_diag_st_copy = 0xFFFFFFFFU;
                        nv_diag_ce_inst = 0xFFFFFFFFU;
                        for (int ci = 0; ci < 5; ci++) {
                            struct { uint32_t version, engine_type; } ce_p = { 0U, ce_try[ci] };
                            uint32_t st = nv_gsp_rm_alloc_sync(nv_h_client, nv_channels[i].h_channel,
                                                               nv_channels[i].h_copy, nv_copy_class, &ce_p, sizeof(ce_p));
                            nv_diag_st_copy = st;
                            if (st == 0U) {
                                nv_diag_ce_inst = ce_try[ci];
                                break;
                            }
                        }
                        nv_diag_st_2d = nv_gsp_rm_alloc_sync(nv_h_client, nv_channels[i].h_channel, nv_channels[i].h_2d,
                                                             0x902DU /* FERMI_TWOD_A */, NULL, 0);
                        nv_diag_st_i2m = nv_gsp_rm_alloc_sync(nv_h_client, nv_channels[i].h_channel, nv_channels[i].h_i2m,
                                                              0xA140U /* KEPLER_INLINE_TO_MEMORY_B */, NULL, 0);
                        nv_diag_st_comp = nv_gsp_rm_alloc_sync(nv_h_client, nv_channels[i].h_channel, nv_channels[i].h_compute,
                                                               0xC5C0U /* TURING_COMPUTE_A */, NULL, 0);
                        uint64_t pdb_chk = 0;
                        nv_pramin_read(inst_vram + 0x200U, &pdb_chk, 8U);
                        if ((pdb_chk & ~0xFFFULL) != nv_vmm_pd3_pa) {
                            nv_vmm_join_inst_vram(inst_vram);
                            nv_vmm_flush_tlb();
                        }
                    }
                    struct { uint32_t token; } tok = { 0 };
                    if (nv_gsp_rm_control_sync(nv_h_client, nv_channels[i].h_channel,
                                               NVC36F_CTRL_CMD_GPFIFO_GET_WORK_SUBMIT_TOKEN, &tok, sizeof(tok)) == 0U)
                        nv_channels[i].work_submit_token = tok.token;
                    nv_last_work_token = nv_channels[i].work_submit_token;
                    nv_publish_proc();
                }
                ch.channel = nv_channels[i].id;
                ch.pushbuf_domains = 6; /* VRAM | GART */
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
                    nv_chan_snapshot((uint32_t)i);
                    if (nv_rm_objects_ready) {
                        (void)nv_gsp_rm_free_sync(nv_h_client, nv_channels[i].h_compute);
                        (void)nv_gsp_rm_free_sync(nv_h_client, nv_channels[i].h_i2m);
                        (void)nv_gsp_rm_free_sync(nv_h_client, nv_channels[i].h_2d);
                        (void)nv_gsp_rm_free_sync(nv_h_client, nv_channels[i].h_copy);
                        (void)nv_gsp_rm_free_sync(nv_h_client, nv_channels[i].h_3d);
                        (void)nv_gsp_rm_free_sync(nv_h_client, nv_channels[i].h_channel);
                    }
                    if (nv_channels[i].userd_vram_off)
                        nv_vram_free(nv_channels[i].userd_vram_off, 4096);
                    if (nv_channels[i].gpfifo_vram_off)
                        nv_vram_free(nv_channels[i].gpfifo_vram_off, NV_GPFIFO_ENTS * 8ULL);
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

void nvidia_turing_shutdown(void)
{
    if (!nv_present || nv_sim_mode || !nv_bar0 || !nv_gsp_init_done)
        return;
    /* Clean GSP-RM unload (UNLOADING_GUEST_DRIVER=47) so warm reboot back to Windows never hits Error 43 */
    uint32_t unload_req[3] = { 0, 0, 0 }; /* bInPMTransition=0, bGc6Entering=0, newLevel=0 */
    nv_gsp_send_rpc(NV_VGPU_MSG_FUNCTION_UNLOADING_GUEST_DRIVER, unload_req, sizeof(unload_req));
    for (int i = 0; i < 250; i++) {
        if (nv_rd32(NV_PGSP_BASE + NV_FLCN_MAILBOX0) & 0x80000000U)
            break;
        nv_delay_ms(2);
    }
    nv_flcn_reset(NV_PGSP_BASE);
    if (nv_booter_unload && nv_booter_unload_sz > 0 && nv_rd32(NV_PFB_PRI_MMU_WPR2_ADDR_HI) != 0)
        (void)nv_sec2_run_booter(nv_booter_unload, nv_booter_unload_sz, 0x000000FF000000FFULL);
    nv_gsp_init_done = false;
    nv_rm_objects_ready = false;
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
    if (!pi) {
#ifndef NV_SIM_DEFAULT
        if (!cmdline_has("nvsim"))
            return -1;
#endif
        nv_sim_mode = true;
        memset(&nv_pdev, 0, sizeof(nv_pdev));
        nv_pdev.bus = 1; nv_pdev.slot = 0; nv_pdev.func = 0;
        nv_pdev.vendor = 0x10DE; nv_pdev.device = 0x1F15; /* Tulpar RTX 2060 Mobile (TU106) */
        nv_pdev.class_code = 0x03; nv_pdev.subclass = 0x00;
        nv_bar0_pa = 0xA3000000ULL; nv_bar0_sz = 16ULL << 20;
        nv_bar1_pa = 0x90000000ULL; nv_bar1_sz = 256ULL << 20;
        nv_bar2_pa = 0xA0000000ULL; nv_bar2_sz = 32ULL << 20;
        nv_gpu_info = nv_lookup_gpu(nv_pdev.device);
    } else {
        nv_pdev = pi->dev;
        nv_gpu_info = nv_lookup_gpu(nv_pdev.device);
#ifdef MONIS_PUBLIC_BETA
        /* Public beta: keep experimental GSP-RM off by default so every NVIDIA PC boots cleanly on the universal framebuffer */
        if (!cmdline_has("nvgsp"))
            return -1;
#endif
        /* Enable GSP-RM 535.113.01 across Turing (RTX 20 / GTX 16), Ampere (RTX 30), and Ada Lovelace (RTX 40);
         * keep Blackwell (570+ FMC) and unknown NVIDIA GPUs opt-in via nvgsp */
        if ((!nv_gpu_info || (nv_gpu_info->gen != NV_GEN_TURING &&
                              nv_gpu_info->gen != NV_GEN_AMPERE &&
                              nv_gpu_info->gen != NV_GEN_ADA)) && !cmdline_has("nvgsp"))
            return -1;
        nv_bar0_pa = pci_bar(&nv_pdev, 0);
        nv_bar0_sz = pci_bar_size(&nv_pdev, 0);
        nv_bar1_pa = pci_bar(&nv_pdev, 1);
        nv_bar1_sz = pci_bar_size(&nv_pdev, 1);
        nv_bar2_pa = pci_bar(&nv_pdev, 3);
        nv_bar2_sz = pci_bar_size(&nv_pdev, 3);
        if (!nv_bar0_pa)
            return -1;
        pci_claim(&nv_pdev, "nvidia-gsp");
        nv_pci_wake_d0(&nv_pdev);
        nv_bar0 = (volatile uint32_t *)mmio_map(nv_bar0_pa, nv_bar0_sz ? MIN(nv_bar0_sz, 0x1000000ULL) : 0x1000000ULL);
        if (!nv_bar0)
            return -1;
    }
    const struct pci_dev *d = &nv_pdev;

    nv_boot0 = nv_rd32(NV_PMC_BOOT_0);
    nv_chipset_id = (nv_boot0 >> 20) & 0x1FFU;
    uint32_t arch = (nv_boot0 >> 24) & 0x1FU;
    nv_gen = nv_gpu_info ? nv_gpu_info->gen : (uint8_t)arch;
    if (nv_gpu_info) {
        nv_gpu_name = nv_gpu_info->name;
        nv_chip_name = nv_gpu_info->chip;
    }
    if (nv_gen == NV_GEN_TURING) {
        nv_arch_name = "Turing";
        nv_gpfifo_class = TURING_CHANNEL_GPFIFO_A;
        nv_3d_class = TURING_A_3D;
        nv_copy_class = TURING_DMA_COPY_A;
    } else if (nv_gen == NV_GEN_AMPERE) {
        nv_arch_name = "Ampere";
        nv_gpfifo_class = AMPERE_CHANNEL_GPFIFO_A;
        nv_3d_class = AMPERE_B_3D;
        nv_copy_class = AMPERE_DMA_COPY_B;
    } else if (nv_gen == NV_GEN_ADA) {
        nv_arch_name = "Ada Lovelace";
        nv_gpfifo_class = AMPERE_CHANNEL_GPFIFO_A;
        nv_3d_class = ADA_A_3D;
        nv_copy_class = ADA_DMA_COPY_A;
    } else if (nv_gen == NV_GEN_BLACKWELL) {
        nv_arch_name = "Blackwell";
        nv_gpfifo_class = BLACKWELL_CHANNEL_GPFIFO_A;
        nv_3d_class = BLACKWELL_A_3D;
        nv_copy_class = BLACKWELL_DMA_COPY_A;
    } else {
        nv_arch_name = "NVIDIA";
    }

    uint32_t mmu_range = nv_rd32(NV_PFB_PRI_MMU_LOCAL_MEM_RANGE);
    nv_wpr2_lo = nv_rd32(NV_PFB_PRI_MMU_WPR2_ADDR_LO);
    nv_wpr2_hi = nv_rd32(NV_PFB_PRI_MMU_WPR2_ADDR_HI);

    if (!nv_sim_mode && nv_bar1_pa && nv_bar1_sz) {
        nv_bar1_map_sz = MIN(nv_bar1_sz, 64ULL << 20);
        nv_bar1_va = (volatile uint8_t *)mmio_map_wc(nv_bar1_pa, nv_bar1_map_sz);
    }
    if (!nv_sim_mode && nv_bar2_pa && nv_bar2_sz) {
        nv_bar2_map_sz = MIN(nv_bar2_sz, 32ULL << 20);
        nv_bar2_va = (volatile uint8_t *)mmio_map(nv_bar2_pa, nv_bar2_map_sz);
    }

    if (!nv_sim_mode) {
        /* Program NV_PFB_NISO_FLUSH_SYSMEM_ADDR (0x100C10/14) so GPU L2 sysmem flushes never hit phys 0x0 */
        uint64_t flush_pa = pmm_alloc_zero();
        if (flush_pa) {
            nv_wr32(0x100C14U, (uint32_t)(flush_pa >> 40));
            nv_wr32(0x100C10U, (uint32_t)(flush_pa >> 8));
        }
    }

    if (mmu_range != 0 && mmu_range != 0xFFFFFFFFU) {
        uint32_t mag = (mmu_range >> 4) & 0x3FU;
        uint32_t exp = mmu_range & 0xFU;
        uint64_t calc = ((uint64_t)mag << exp) << 20;
        if (mmu_range & 0x40000000U)
            calc = (calc / 16ULL) * 15ULL; /* ECC 15/16 usable VRAM */
        if (calc >= (256ULL << 20) && calc <= (32ULL << 30))
            nv_vram_bytes = calc;
    } else if (nv_bar1_sz >= (256ULL << 20)) {
        nv_vram_bytes = nv_bar1_sz;
    }
    nv_vram_usable_top = nv_vram_bytes;
    nv_present = true;
    if (!nv_sim_mode) {
        uint8_t irq_line = (uint8_t)(pci_read32(&nv_pdev, 0x3C) & 0xFFU);
        if (irq_line > 0 && irq_line < 16) {
            irq_register((int)irq_line, nv_irq_handler);
            pic_unmask((int)irq_line);
        }
    }

    uint32_t w = (uint32_t)(fb_width() ? fb_width() : 1920);
    uint32_t h = (uint32_t)(fb_height() ? fb_height() : 1080);

    struct monis_drm_driver drv = {
        .name = "nouveau",
        .date = "20261121",
        .desc = "NVIDIA Universal GSP-RM DRM/KMS",
        .features = DRM_DRIVER_MODESET | DRM_DRIVER_GEM | DRM_DRIVER_RENDER,
        .pci_vendor = d->vendor,
        .pci_device = d->device,
        .pci_bus = d->bus,
        .pci_slot = d->slot,
        .pci_func = d->func,
        .width = w,
        .height = h,
        .refresh_hz = 144,
        .flush_fb = nv_flush_fb,
        .drv_ioctl = nv_drm_ioctl,
    };
    drm_register_driver(&drv);
    nv_publish_proc();
    boot_ok("DRM: %s (%s / %s %04x:%04x chip=0x%03x vram=%lu MiB) %ux%u@144Hz",
            nv_gpu_name, nv_chip_name, nv_arch_name, d->vendor, d->device, nv_chipset_id,
            (unsigned long)(nv_vram_bytes >> 20), w, h);
    return 0;
}

/* Raw GSP LibOS log buffers for persist (which: 0 = LOGRM 256 KiB, 1 = LOGINIT 64 KiB) */
size_t nvidia_gsp_log_raw(int which, const void **out)
{
    uint64_t pa = which ? nv_loginit_pa : nv_logrm_pa;
    if (!nv_present || nv_sim_mode || !pa)
        return 0;
    *out = P2V(pa);
    return which ? 65536U : 262144U;
}
