/* kernel/drivers/nvidia_gsp.h - Clean-room NVIDIA Turing/Ampere/Ada GSP-RM 535.113.01
 * register definitions, firmware headers, WPR2 metadata, and RPC queue ABI.
 * Based on NVIDIA's MIT-licensed open-gpu-kernel-modules 535.113.01 interface.
 */
#ifndef MONIS_NVIDIA_GSP_H
#define MONIS_NVIDIA_GSP_H

#include "types.h"

/* ---- Master / Bus / FB / MMU Registers ---- */
#define NV_PMC_BOOT_0                    0x000000U
#define NV_PMC_ENABLE                    0x000200U
#define NV_PBUS_BAR0_WINDOW              0x001700U
#define NV_PRAMIN_BASE                   0x700000U
#define NV_PRAMIN_SIZE                   0x100000U /* 1 MiB sliding VRAM window */

#define NV_PFB_CSTATUS                   0x10020CU
#define NV_PFB_PRI_MMU_LOCAL_MEM_RANGE   0x100CE0U
#define NV_PFB_PRI_MMU_WPR2_ADDR_LO      0x1FA824U
#define NV_PFB_PRI_MMU_WPR2_ADDR_HI      0x1FA828U

/* ---- Falcon Engine Base Addresses ---- */
#define NV_PGSP_BASE                     0x110000U
#define NV_PSEC_BASE                     0x840000U

/* Common Falcon register offsets from engine base */
#define NV_FLCN_IRQSSET                  0x0000U
#define NV_FLCN_IRQSCLR                  0x0004U
#define NV_FLCN_IRQSTAT                  0x0008U
#define NV_FLCN_MAILBOX0                 0x0040U
#define NV_FLCN_MAILBOX1                 0x0044U
#define NV_FLCN_IDLESTATE                0x004CU
#define NV_FLCN_CPUCTL                   0x0100U
#define NV_FLCN_BOOTVEC                  0x0104U
#define NV_FLCN_HWCFG                    0x0108U
#define NV_FLCN_DMACTL                   0x010CU
#define NV_FLCN_DMATRFBASE               0x0110U
#define NV_FLCN_DMATRFMOFFS              0x0114U
#define NV_FLCN_DMATRFCMD                0x0118U
#define NV_FLCN_DMATRFFBOFFS             0x011CU
#define NV_FLCN_DMATRFBASE1              0x0128U
#define NV_FLCN_IMEMC(i)                 (0x0180U + (i) * 16U)
#define NV_FLCN_IMEMD(i)                 (0x0184U + (i) * 16U)
#define NV_FLCN_IMEMT(i)                 (0x0188U + (i) * 16U)
#define NV_FLCN_DMEMC(i)                 (0x01C0U + (i) * 8U)
#define NV_FLCN_DMEMD(i)                 (0x01C4U + (i) * 8U)
#define NV_FLCN_ENGINE                   0x03C0U

/* Falcon CPUCTL bits */
#define NV_FLCN_CPUCTL_STARTCPU          (1U << 1)
#define NV_FLCN_CPUCTL_HALTED            (1U << 4)
#define NV_FLCN_CPUCTL_ALIAS_EN          (1U << 6)

/* Falcon DMACTL scrubbing bits */
#define NV_FLCN_DMACTL_DMEM_SCRUBBING    (1U << 1)
#define NV_FLCN_DMACTL_IMEM_SCRUBBING    (1U << 2)

/* Falcon IMEMC / DMEMC auto-increment & security bits */
#define NV_FLCN_IMEMC_AINCW              (1U << 24)
#define NV_FLCN_IMEMC_SECURE             (1U << 28)
#define NV_FLCN_DMEMC_AINCW              (1U << 24)

/* Falcon FBIF (Frame Buffer Interface — required for SEC2/GSP DMA to host sysmem!) */
#define NV_FLCN_FBIF_TRANSCFG(i)         (0x0600U + (i) * 4U)
#define NV_FLCN_FBIF_CTL                 0x0624U
#define NV_FLCN_FBIF_CTL_ENABLE          (1U << 0)
#define NV_FLCN_FBIF_CTL_ALLOW_PHYS      (1U << 7)
#define NV_FLCN_FBIF_TRANSCFG_PHYS_COH   ((1U << 0) | (1U << 2)) /* TARGET_COHERENT_SYSMEM (1) | MEM_TYPE_PHYSICAL (4) = 5 */

/* GSP RISC-V & Queue Doorbells */
#define NV_PGSP_QUEUE_HEAD(i)            (NV_PGSP_BASE + 0x0C00U + (i) * 8U)
#define NV_PGSP_QUEUE_TAIL(i)            (NV_PGSP_BASE + 0x0C04U + (i) * 8U)
#define NV_PGSP_FALCON_OS                (NV_PGSP_BASE + 0x0080U)
#define NV_PRISCV_RISCV_CPUCTL           (NV_PGSP_BASE + 0x1388U)
#define NV_PRISCV_RISCV_BCR_CTRL         (NV_PGSP_BASE + 0x1668U)
#define NV_PRISCV_RISCV_BR_RETCODE       (NV_PGSP_BASE + 0x165CU)

/* Usermode channel doorbell & PTIMER (Turing vfn 0xB80000 + user 0x030000 + 0x90 = 0xBB0090; Ampere+ = 0xB90090) */
#define NV_PTIMER_TIME_0                 0x009400U
#define NV_PTIMER_TIME_1                 0x009410U
#define NV_USERMODE_NOTIFY_CHANNEL       0xBB0090U

/* NVIDIA GPU Engine Object Classes (Turing -> Ampere -> Ada -> Blackwell) */
#define NV01_ROOT_CLIENT                 0x00000000U
#define NV01_DEVICE_0                    0x00000080U
#define NV20_SUBDEVICE_0                 0x00002080U
#define FERMI_VASPACE_A                  0x000090F1U

#define TURING_CHANNEL_GPFIFO_A          0x0000C46FU
#define AMPERE_CHANNEL_GPFIFO_A          0x0000C56FU
#define BLACKWELL_CHANNEL_GPFIFO_A       0x0000C96FU

#define TURING_A_3D                      0x0000C597U
#define AMPERE_B_3D                      0x0000C797U
#define ADA_A_3D                         0x0000C997U
#define BLACKWELL_A_3D                   0x0000CD97U

#define TURING_DMA_COPY_A                0x0000C5B5U
#define AMPERE_DMA_COPY_B                0x0000C7B5U
#define ADA_DMA_COPY_A                   0x0000C9B5U
#define BLACKWELL_DMA_COPY_A             0x0000CDB5U

/* Exact GSP-RM 535.113.01 RPC Function IDs (src/nvidia/kernel/inc/vgpu/rpc_global_enums.h) */
#define NV_VGPU_MSG_FUNCTION_FREE                   10U
#define NV_VGPU_MSG_FUNCTION_GSP_RM_CONTROL         76U
#define NV_VGPU_MSG_FUNCTION_GSP_RM_ALLOC           103U

struct gsp_rm_alloc_req {
    uint32_t h_root;
    uint32_t h_parent;
    uint32_t h_object_new;
    uint32_t h_class;
    uint32_t status;
    uint32_t params_size;
    uint32_t flags;
    uint32_t pad;
} __attribute__((packed));

struct gsp_rm_ctrl_req {
    uint32_t h_client;
    uint32_t h_object;
    uint32_t cmd;
    uint32_t status;
    uint32_t params_size;
    uint32_t flags;
} __attribute__((packed));

/* Exact 535.113.01 RM object allocation parameter structs (cl0000.h, cl0080.h, cl2080.h, nvos.h) */
struct gsp_root_alloc_params {
    uint32_t h_client;
    uint32_t process_id;
    char     process_name[100];
};
_Static_assert(sizeof(struct gsp_root_alloc_params) == 108, "NV0000_ALLOC_PARAMETERS must be 108 bytes");

struct gsp_device_alloc_params {
    uint32_t device_id;
    uint32_t h_client_share;
    uint32_t h_target_client;
    uint32_t h_target_device;
    uint32_t flags;
    uint32_t pad0;
    uint64_t va_space_size;
    uint64_t va_start_internal;
    uint64_t va_limit_internal;
    uint32_t va_mode;
    uint32_t pad1;
};
_Static_assert(sizeof(struct gsp_device_alloc_params) == 56, "NV0080_ALLOC_PARAMETERS must be 56 bytes");

struct gsp_subdevice_alloc_params {
    uint32_t subdevice_id;
};
_Static_assert(sizeof(struct gsp_subdevice_alloc_params) == 4, "NV2080_ALLOC_PARAMETERS must be 4 bytes");

struct gsp_vaspace_alloc_params {
    uint32_t index;
    uint32_t flags;
    uint64_t va_size;
    uint64_t va_start_internal;
    uint64_t va_limit_internal;
    uint32_t big_page_size;
    uint32_t pad0;
    uint64_t va_base;
};
_Static_assert(sizeof(struct gsp_vaspace_alloc_params) == 48, "NV_VASPACE_ALLOCATION_PARAMETERS must be 48 bytes");

#define NV90F1_CTRL_CMD_VASPACE_COPY_SERVER_RESERVED_PDES              0x90F10106U
#define NV2080_CTRL_CMD_GPU_PROMOTE_CTX                                0x2080012BU
#define NV2080_CTRL_CMD_INTERNAL_STATIC_KGR_GET_CONTEXT_BUFFERS_INFO   0x20800A32U
#define NVA06F_CTRL_CMD_GPFIFO_SCHEDULE                                0xA06F0103U
#define NVA06F_CTRL_CMD_BIND                                           0xA06F0104U
#define NVC36F_CTRL_CMD_GPFIFO_GET_WORK_SUBMIT_TOKEN                   0xC36F0108U

struct gsp_gr_ctx_buf_info_params {
    struct {
        struct {
            uint32_t size;
            uint32_t alignment;
        } engine[25];
    } engine_ctx_bufs[8];
};
_Static_assert(sizeof(struct gsp_gr_ctx_buf_info_params) == 1600, "KGR_GET_CONTEXT_BUFFERS_INFO must be 1600 bytes");

struct gsp_promote_ctx_entry {
    uint64_t gpu_phys_addr;
    uint64_t gpu_virt_addr;
    uint64_t size;
    uint32_t phys_attr;
    uint16_t buffer_id;
    uint8_t  b_initialize;
    uint8_t  b_nonmapped;
};
_Static_assert(sizeof(struct gsp_promote_ctx_entry) == 32, "PROMOTE_CTX_BUFFER_ENTRY must be 32 bytes");

struct gsp_promote_ctx_params {
    uint32_t engine_type;
    uint32_t h_client;
    uint32_t chid;
    uint32_t h_chan_client;
    uint32_t h_object;
    uint32_t h_virt_memory;
    uint64_t virt_address;
    uint64_t size;
    uint32_t entry_count;
    uint32_t pad0;
    struct gsp_promote_ctx_entry entries[16];
};
_Static_assert(sizeof(struct gsp_promote_ctx_params) == 560, "NV2080_CTRL_GPU_PROMOTE_CTX_PARAMS must be 560 bytes");

struct gsp_vaspace_copy_pdes_params {
    uint32_t h_subdevice;
    uint32_t subdevice_id;
    uint64_t page_size;
    uint64_t virt_addr_lo;
    uint64_t virt_addr_hi;
    uint32_t num_levels_to_copy;
    uint32_t pad0;
    struct {
        uint64_t phys_address;
        uint64_t size;
        uint32_t aperture;   /* 1 = VIDEO (VRAM), 2 = SYS_COH */
        uint8_t  page_shift;
        uint8_t  pad[3];
    } levels[6];
};
_Static_assert(sizeof(struct gsp_vaspace_copy_pdes_params) == 184, "NV90F1_CTRL_VASPACE_COPY_SERVER_RESERVED_PDES_PARAMS must be 184 bytes");

/* Exact 535.113.01 NV_MEMORY_DESC_PARAMS & NV_CHANNEL_ALLOC_PARAMS (alloc_channel.h) */
struct gsp_mem_desc_params {
    uint64_t base;
    uint64_t size;
    uint32_t address_space; /* 1 = ADDR_SYSMEM, 2 = ADDR_FBMEM */
    uint32_t cache_attrib;  /* 0 = CACHED, 1 = UNCACHED */
};

struct gsp_channel_alloc_params {
    uint32_t h_object_error;
    uint32_t h_object_buffer;
    uint64_t gp_fifo_offset;
    uint32_t gp_fifo_entries;
    uint32_t flags;
    uint32_t h_context_share;
    uint32_t h_va_space;
    uint32_t h_userd_memory[8];
    uint64_t userd_offset[8];
    uint32_t engine_type;   /* 1 = NV2080_ENGINE_TYPE_GRAPHICS */
    uint32_t cid;
    uint32_t subdevice_id;  /* 1 = subdevice 0 */
    uint32_t h_object_ecc_error;
    struct gsp_mem_desc_params instance_mem;
    struct gsp_mem_desc_params userd_mem;
    struct gsp_mem_desc_params ramfc_mem;
    struct gsp_mem_desc_params mthdbuf_mem;
    uint32_t h_phys_channel_group;
    uint32_t internal_flags;
    struct gsp_mem_desc_params error_notifier_mem;
    struct gsp_mem_desc_params ecc_error_notifier_mem;
    uint32_t process_id;
    uint32_t sub_process_id;
    uint32_t encrypt_iv[3];
    uint32_t decrypt_iv[3];
    uint32_t hmac_nonce[8];
};

/* Turing/Ampere/Ada/Blackwell VMM v2 Page Table Entry bits */
#define NV_VMM_PTE_VALID                 (1ULL << 0)
#define NV_VMM_PTE_APERTURE_VRAM         (0ULL << 1)
#define NV_VMM_PTE_APERTURE_SYS_COH      (2ULL << 1)
#define NV_VMM_PTE_VOLATILE              (1ULL << 3)
#define NV_VMM_PTE_ADDR_SHIFT            8U

/* ---- Firmware Container Binary Headers (linux-firmware nvidia/tu102/gsp) ---- */
#define NVFW_BIN_MAGIC                   0x000010DEU

struct nvfw_bin_hdr {
    uint32_t bin_magic;
    uint32_t bin_ver;
    uint32_t bin_size;
    uint32_t header_offset;
    uint32_t data_offset;
    uint32_t data_size;
} __attribute__((packed));

struct nvfw_hs_header_v2 {
    uint32_t sig_prod_offset;
    uint32_t sig_prod_size;
    uint32_t patch_loc;
    uint32_t patch_sig;
    uint32_t metadata_offset;
    uint32_t metadata_size;
    uint32_t num_sig;
    uint32_t header_offset;
    uint32_t header_size;
} __attribute__((packed));
_Static_assert(sizeof(struct nvfw_hs_header_v2) == 36, "nvfw_hs_header_v2 must be 36 bytes");

struct nvfw_hs_load_header_v2 {
    uint32_t non_sec_code_off;
    uint32_t non_sec_code_size;
    uint32_t data_dma_base;
    uint32_t data_size;
    uint32_t num_apps;
    struct {
        uint32_t sec_code_off;
        uint32_t sec_code_size;
        uint32_t sec_data_off;
        uint32_t sec_data_size;
    } apps[4];
} __attribute__((packed));

/* Exact 535.113.01 RM_RISCV_UCODE_DESC (rmRiscvUcode.h, v4=76B on TU102, v5=84B on GA102+) */
struct rm_riscv_ucode_desc {
    uint32_t version;
    uint32_t bootloader_offset;
    uint32_t bootloader_size;
    uint32_t bootloader_param_offset;
    uint32_t bootloader_param_size;
    uint32_t riscv_elf_offset;
    uint32_t riscv_elf_size;
    uint32_t app_version;
    uint32_t manifest_offset;
    uint32_t manifest_size;
    uint32_t monitor_data_offset;
    uint32_t monitor_data_size;
    uint32_t monitor_code_offset;
    uint32_t monitor_code_size;
    uint32_t b_is_monitor_enabled;
    uint32_t swbrom_code_offset;
    uint32_t swbrom_code_size;
    uint32_t swbrom_data_offset;
    uint32_t swbrom_data_size;
    uint32_t fb_reserved_size;
    uint32_t b_signed_as_code;
} __attribute__((packed));
_Static_assert(sizeof(struct rm_riscv_ucode_desc) == 84, "rm_riscv_ucode_desc must be 84 bytes");

/* ---- GSP-RM 535.113.01 WPR2 Metadata (exact 256-byte NVIDIA MIT ABI) ---- */
#define GSP_FW_WPR_META_MAGIC            0xDC3AAE21371A60B3ULL
#define GSP_FW_WPR_META_REVISION         1ULL
#define GSP_FW_WPR_META_VERIFIED         0xA0A0A0A0A0A0A0A0ULL

struct gsp_fw_wpr_meta {
    uint64_t magic;
    uint64_t revision;
    uint64_t sysmem_addr_of_radix3_elf;
    uint64_t size_of_radix3_elf;
    uint64_t sysmem_addr_of_boot_loader;
    uint64_t size_of_boot_loader;
    uint64_t boot_loader_code_offset;
    uint64_t boot_loader_data_offset;
    uint64_t boot_loader_manifest_offset;
    uint64_t sysmem_addr_of_signature;
    uint64_t size_of_signature;
    uint64_t gsp_fw_rsvd_start;
    uint64_t non_wpr_heap_offset;
    uint64_t non_wpr_heap_size;
    uint64_t gsp_fw_wpr_start;
    uint64_t gsp_firmware_heap_offset;
    uint64_t gsp_firmware_heap_size;
    uint64_t gsp_firmware_offset;
    uint64_t boot_bin_offset;
    uint64_t frts_offset;
    uint64_t frts_size;
    uint64_t gsp_firmware_wpr_end;
    uint64_t fb_size;
    uint64_t vga_workspace_offset;
    uint64_t vga_workspace_size;
    uint64_t boot_count;
    uint64_t partition_rpc_addr;
    uint16_t partition_rpc_request_offset;
    uint16_t partition_rpc_reply_offset;
    uint32_t elf_code_offset;
    uint32_t elf_data_offset;
    uint32_t elf_code_size;
    uint32_t elf_data_size;
    uint32_t ls_ucode_version;
    uint8_t  gsp_fw_heap_vf_partition_count;
    uint8_t  padding[7];
    uint64_t verified;
} __attribute__((packed));
_Static_assert(sizeof(struct gsp_fw_wpr_meta) == 256, "GspFwWprMeta must be exact 256 bytes (535.113.01 MIT ABI)");

/* ---- Libos Memory Region Init Argument (passed to GSP bootloader) ---- */
#define LIBOS_MEMORY_REGION_NONE         0
#define LIBOS_MEMORY_REGION_CONTIGUOUS   1
#define LIBOS_MEMORY_REGION_RADIX3       2

#define LIBOS_MEMORY_REGION_LOC_NONE     0
#define LIBOS_MEMORY_REGION_LOC_SYSMEM   1
#define LIBOS_MEMORY_REGION_LOC_FB       2

struct libos_mem_region_arg {
    uint64_t id8;
    uint64_t pa;
    uint64_t size;
    uint8_t  kind;
    uint8_t  loc;
    uint8_t  pad[6];
} __attribute__((packed));
_Static_assert(sizeof(struct libos_mem_region_arg) == 32, "libos_mem_region_arg must be 32 bytes");

/* Exact 535.113.01 GSP_ARGUMENTS_CACHED / MESSAGE_QUEUE_INIT_ARGUMENTS (gsp_init_args.h) */
struct gsp_msgq_init_args {
    uint64_t shared_mem_phys_addr;
    uint32_t page_table_entry_count;
    uint32_t pad0;
    uint64_t cmd_queue_offset;
    uint64_t stat_queue_offset;
    uint64_t lockless_cmd_queue_offset;
    uint64_t lockless_stat_queue_offset;
} __attribute__((packed));

struct gsp_arguments_cached {
    struct gsp_msgq_init_args msgq_init;
    uint32_t sr_old_level;
    uint32_t sr_flags;
    uint8_t  sr_in_pm_transition;
    uint8_t  pad1[3];
    uint32_t gpu_instance;
    uint64_t profiler_pa;
    uint64_t profiler_size;
} __attribute__((packed));

/* GSP-RM 535.113.01 PACKED_REGISTRY_TABLE (required right after GSP_SET_SYSTEM_INFO!) */
struct gsp_packed_registry_entry {
    uint32_t name_offset;
    uint8_t  type; /* 1 = DWORD */
    uint8_t  pad[3];
    uint32_t data;
    uint32_t length;
} __attribute__((packed));

struct gsp_packed_registry_table {
    uint32_t size;
    uint32_t num_entries;
} __attribute__((packed));

/* Exact 535.113.01 GSP_SET_SYSTEM_INFO payload (gsp_static_config.h, natural C alignment) */
struct gsp_bus_info {
    uint16_t device_id;
    uint16_t vendor_id;
    uint16_t subdevice_id;
    uint16_t subvendor_id;
    uint8_t  revision_id;
};

struct gsp_dod_method_data {
    uint32_t status;
    uint32_t acpi_id_list_len;
    uint32_t acpi_id_list[16];
};

struct gsp_jt_method_data {
    uint32_t status;
    uint32_t jt_caps;
    uint16_t jt_rev_id;
    uint8_t  b_sbios_caps;
};

struct gsp_mux_method_elem {
    uint32_t acpi_id;
    uint32_t mode;
    uint32_t status;
};

struct gsp_mux_method_data {
    uint32_t table_len;
    struct gsp_mux_method_elem acpi_id_mux_mode_table[16];
    struct gsp_mux_method_elem acpi_id_mux_part_table[16];
};

struct gsp_caps_method_data {
    uint32_t status;
    uint32_t optimus_caps;
};

struct gsp_acpi_method_data {
    uint8_t  b_valid;
    struct gsp_dod_method_data  dod_method_data;
    struct gsp_jt_method_data   jt_method_data;
    struct gsp_mux_method_data  mux_method_data;
    struct gsp_caps_method_data caps_method_data;
};

struct gsp_vf_info {
    uint32_t total_vfs;
    uint32_t first_vf_offset;
    uint64_t first_vf_bar0_addr;
    uint64_t first_vf_bar1_addr;
    uint64_t first_vf_bar2_addr;
    uint8_t  b_64bit_bar0;
    uint8_t  b_64bit_bar1;
    uint8_t  b_64bit_bar2;
};

struct gsp_system_info {
    uint64_t gpu_phys_addr;
    uint64_t gpu_phys_fb_addr;
    uint64_t gpu_phys_inst_addr;
    uint64_t nv_domain_bus_device_func;
    uint64_t sim_access_buf_phys_addr;
    uint64_t pcie_atomics_op_mask;
    uint64_t console_mem_size;
    uint64_t max_user_va;
    uint32_t pci_config_mirror_base;
    uint32_t pci_config_mirror_size;
    uint8_t  oor_arch;
    uint64_t cl_pdb_properties;
    uint32_t chipset;
    uint8_t  b_gpu_behind_bridge;
    uint8_t  b_mnoc_available;
    uint8_t  b_upstream_l0s_unsupported;
    uint8_t  b_upstream_l1_unsupported;
    uint8_t  b_upstream_l1_por_supported;
    uint8_t  b_upstream_l1_por_mobile_only;
    uint8_t  upstream_address_valid;
    struct gsp_bus_info fhb_bus_info;
    struct gsp_bus_info chipset_id_info;
    struct gsp_acpi_method_data acpi_method_data;
    uint32_t hypervisor_type;
    uint8_t  b_is_passthru;
    uint64_t sys_timer_offset_ns;
    struct gsp_vf_info gsp_vf_info;
};
_Static_assert(sizeof(struct gsp_system_info) == 664, "GspSystemInfo must be exact 664 bytes (535.113.01 MIT ABI)");

/* ---- GSP-RM 535.113.01 Lockless RPC Queue Structures ---- */
#define GSP_MSG_HDR_MAGIC                0x43505256U /* 'VRPC' */
#define GSP_PAGE_SIZE                    4096U
#define GSP_QUEUE_PAGES                  64U         /* 256 KiB per queue */

/* Exact 535.113.01 msgqTxHeader / msgqRxHeader (msgq_priv.h, cache-line padded to 64B) */
#define GSP_MSGQ_FLAGS_SWAP_RX           1U

struct gsp_queue_tx_hdr {
    uint32_t version;    /* 0 */
    uint32_t size;       /* bytes, page aligned (64 * 4096) */
    uint32_t msg_size;   /* 4096 */
    uint32_t msg_count;  /* 63 */
    uint32_t write_ptr;  /* offset 16 */
    uint32_t flags;      /* GSP_MSGQ_FLAGS_SWAP_RX */
    uint32_t rx_hdr_off; /* 64 */
    uint32_t entry_off;  /* 4096 */
    uint32_t reserved[8];
} __attribute__((packed));
_Static_assert(sizeof(struct gsp_queue_tx_hdr) == 64, "gsp_queue_tx_hdr must be 64 bytes");

struct gsp_queue_rx_hdr {
    uint32_t read_ptr;
    uint32_t reserved[15];
} __attribute__((packed));
_Static_assert(sizeof(struct gsp_queue_rx_hdr) == 64, "gsp_queue_rx_hdr must be 64 bytes");

struct gsp_msg_header {
    uint32_t auth_tag_buffer[4];
    uint32_t aad_buffer[4];
    uint32_t checksum;
    uint32_t sequence;
    uint32_t elem_count;
    uint32_t pad;
} __attribute__((packed));

struct gsp_rpc_header {
    uint32_t header_version; /* (3 << 24) | 0 */
    uint32_t signature;      /* GSP_MSG_HDR_MAGIC */
    uint32_t length;
    uint32_t function;
    uint32_t rpc_result;
    uint32_t rpc_result_private;
    uint32_t sequence;
    uint32_t cpu_rm_gfid;
} __attribute__((packed));

/* Exact GSP-RM 535.113.01 Boot RPC Function / Event IDs (rpc_global_enums.h) */
#define NV_VGPU_MSG_FUNCTION_UNLOADING_GUEST_DRIVER 47U
#define NV_VGPU_MSG_FUNCTION_GET_GSP_STATIC_INFO    65U
#define NV_VGPU_MSG_FUNCTION_GSP_SET_SYSTEM_INFO    72U
#define NV_VGPU_MSG_FUNCTION_SET_REGISTRY           73U
#define NV_VGPU_MSG_FUNCTION_GSP_INIT_POST_OBJGPU   74U
#define NV_VGPU_MSG_EVENT_GSP_INIT_DONE             0x1001U
#define NV_VGPU_MSG_EVENT_GSP_RUN_CPU_SEQUENCER     0x1002U

/* Exact GSP-RM 535.113.01 CPU Sequencer Opcodes (rmgspseq.h) */
#define GSP_SEQ_BUF_OPCODE_REG_WRITE                0U
#define GSP_SEQ_BUF_OPCODE_REG_MODIFY               1U
#define GSP_SEQ_BUF_OPCODE_REG_POLL                 2U
#define GSP_SEQ_BUF_OPCODE_DELAY_US                 3U
#define GSP_SEQ_BUF_OPCODE_REG_STORE                4U
#define GSP_SEQ_BUF_OPCODE_CORE_RESET               5U
#define GSP_SEQ_BUF_OPCODE_CORE_START               6U
#define GSP_SEQ_BUF_OPCODE_CORE_WAIT_FOR_HALT       7U
#define GSP_SEQ_BUF_OPCODE_CORE_RESUME              8U

struct gsp_run_cpu_seq_req {
    uint32_t buffer_size_dword;
    uint32_t cmd_index;
    uint32_t reg_save_area[8];
    uint32_t command_buffer[];
} __attribute__((packed));

#endif /* MONIS_NVIDIA_GSP_H */
