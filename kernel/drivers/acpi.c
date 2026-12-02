#include "types.h"
#include "arch.h"
#include "lib.h"
#include "acpi.h"
#include "mm.h"

/* Generic Address Structure (GAS) - 12 bytes */
struct PACKED acpi_gas {
    uint8_t address_space;    /* 0: Memory, 1: I/O, 2: PCI config */
    uint8_t bit_width;
    uint8_t bit_offset;
    uint8_t access_size;
    uint64_t address;
};

/* Root System Description Pointer (RSDP) - 20 bytes (rev 0) or 36 bytes (rev >= 2) */
struct PACKED acpi_rsdp {
    char signature[8];        /* "RSD PTR " */
    uint8_t checksum;         /* First 20 bytes checksum */
    char oem_id[6];
    uint8_t revision;         /* 0 for ACPI 1.0, 2 for ACPI 2.0+ */
    uint32_t rsdt_address;    /* 32-bit physical address of RSDT */
    /* ACPI 2.0+ extension fields: */
    uint32_t length;          /* Length of entire table */
    uint64_t xsdt_address;    /* 64-bit physical address of XSDT */
    uint8_t extended_checksum;
    uint8_t reserved[3];
};

/* Fixed ACPI Description Table (FADT / FACP) */
struct PACKED acpi_fadt {
    struct acpi_sdt_hdr header;    /* Offset 0..35 */
    uint32_t firmware_ctrl;        /* Offset 36 (FIRMWARE_CTRL@36) */
    uint32_t dsdt;                 /* Offset 40 (DSDT@40) */
    uint8_t reserved_44;           /* Offset 44 */
    uint8_t preferred_pm_profile;  /* Offset 45 */
    uint16_t sci_int;              /* Offset 46..47 */
    uint32_t smi_cmd;              /* Offset 48..51 (SMI_CMD@48) */
    uint8_t acpi_enable;           /* Offset 52 (ACPI_ENABLE@52) */
    uint8_t acpi_disable;          /* Offset 53 */
    uint8_t s4bios_req;            /* Offset 54 */
    uint8_t pstate_cnt;            /* Offset 55 */
    uint32_t pm1a_evt_blk;         /* Offset 56..59 */
    uint32_t pm1b_evt_blk;         /* Offset 60..63 */
    uint32_t pm1a_cnt_blk;         /* Offset 64..67 (PM1a_CNT_BLK@64) */
    uint32_t pm1b_cnt_blk;         /* Offset 68..71 (PM1b_CNT_BLK@68) */
    uint32_t pm2_cnt_blk;          /* Offset 72..75 */
    uint32_t pm_tmr_blk;           /* Offset 76..79 */
    uint32_t gpe0_blk;             /* Offset 80..83 */
    uint32_t gpe1_blk;             /* Offset 84..87 */
    uint8_t pm1_evt_len;           /* Offset 88 */
    uint8_t pm1_cnt_len;           /* Offset 89 (PM1_CNT_LEN@89) */
    uint8_t pm2_cnt_len;           /* Offset 90 */
    uint8_t pm_tmr_len;            /* Offset 91 */
    uint8_t gpe0_blk_len;          /* Offset 92 */
    uint8_t gpe1_blk_len;          /* Offset 93 */
    uint8_t gpe1_base;             /* Offset 94 */
    uint8_t cst_cnt;               /* Offset 95 */
    uint16_t p_lvl2_lat;           /* Offset 96..97 */
    uint16_t p_lvl3_lat;           /* Offset 98..99 */
    uint16_t flush_size;           /* Offset 100..101 */
    uint16_t flush_stride;         /* Offset 102..103 */
    uint8_t duty_offset;           /* Offset 104 */
    uint8_t duty_width;            /* Offset 105 */
    uint8_t day_alrm;              /* Offset 106 */
    uint8_t mon_alrm;              /* Offset 107 */
    uint8_t century;               /* Offset 108 */
    uint16_t iapc_boot_arch;       /* Offset 109..110 */
    uint8_t reserved_111;          /* Offset 111 */
    uint32_t flags;                /* Offset 112..115 (Flags@112) */
    struct acpi_gas reset_reg;     /* Offset 116..127 (RESET_REG@116) */
    uint8_t reset_value;           /* Offset 128 (RESET_VALUE@128) */
    uint8_t reserved_129[3];       /* Offset 129..131 */
    uint64_t x_firmware_ctrl;      /* Offset 132..139 */
    uint64_t x_dsdt;               /* Offset 140..147 (X_DSDT@140) */
};

/* Compile-time offset assertions for FADT per contract requirements */
_Static_assert(__builtin_offsetof(struct acpi_fadt, firmware_ctrl) == 36, "FIRMWARE_CTRL@36");
_Static_assert(__builtin_offsetof(struct acpi_fadt, dsdt) == 40, "DSDT@40");
_Static_assert(__builtin_offsetof(struct acpi_fadt, smi_cmd) == 48, "SMI_CMD@48");
_Static_assert(__builtin_offsetof(struct acpi_fadt, acpi_enable) == 52, "ACPI_ENABLE@52");
_Static_assert(__builtin_offsetof(struct acpi_fadt, pm1a_cnt_blk) == 64, "PM1a_CNT_BLK@64");
_Static_assert(__builtin_offsetof(struct acpi_fadt, pm1b_cnt_blk) == 68, "PM1b_CNT_BLK@68");
_Static_assert(__builtin_offsetof(struct acpi_fadt, pm1_cnt_len) == 89, "PM1_CNT_LEN@89");
_Static_assert(__builtin_offsetof(struct acpi_fadt, flags) == 112, "Flags@112");
_Static_assert(__builtin_offsetof(struct acpi_fadt, reset_reg) == 116, "RESET_REG@116");
_Static_assert(__builtin_offsetof(struct acpi_fadt, reset_value) == 128, "RESET_VALUE@128");
_Static_assert(__builtin_offsetof(struct acpi_fadt, x_dsdt) == 140, "X_DSDT@140");

/* Static ACPI state */
static bool s_acpi_available = false;
static uint8_t s_rsdp_rev = 0;
static char s_rsdp_oem[7] = {0};

/* Poweroff (S5) state */
static bool s_s5_supported = false;
static uint8_t s_s5_typa = 0;
static uint8_t s_s5_typb = 0;
static uint32_t s_smi_cmd = 0;
static uint8_t s_acpi_enable = 0;
static uint32_t s_pm1a_cnt_blk = 0;
static uint32_t s_pm1b_cnt_blk = 0;

/* Reset register state */
static bool s_reset_supported = false;
static struct acpi_gas s_reset_reg;
static uint8_t s_reset_val = 0;

/* CPU count from MADT */
static int s_cpu_count = 0;
static const struct acpi_sdt_hdr *s_madt;
static const struct acpi_sdt_hdr *s_mcfg;   /* WP-295: PCIe ECAM windows */
static const struct acpi_sdt_hdr *s_dsdt;
#define MAX_SSDTS 16
static const struct acpi_sdt_hdr *s_ssdts[MAX_SSDTS];
static int s_nssdt = 0;
static bool s_ecdt_ok = false;
static uint16_t s_ecdt_cmd = 0;
static uint16_t s_ecdt_dat = 0;

struct PACKED acpi_ecdt {
    struct acpi_sdt_hdr hdr;
    struct acpi_gas ec_control;
    struct acpi_gas ec_data;
    uint32_t uid;
    uint8_t gpe_bit;
    char ec_id[1];
};

/* Validate an ACPI checksum over len bytes */
static bool checksum_valid(const void *ptr, size_t len) {
    if (!ptr || len == 0) {
        return false;
    }
    const uint8_t *p = (const uint8_t *)ptr;
    uint8_t sum = 0;
    for (size_t i = 0; i < len; i++) {
        sum = (uint8_t)(sum + p[i]);
    }
    return sum == 0;
}

/* Validate RSDP: 20 bytes for rev 0, full extended checksum for rev >= 2 */
static bool validate_rsdp(const struct acpi_rsdp *rsdp) {
    if (!rsdp) {
        return false;
    }
    if (memcmp(rsdp->signature, "RSD PTR ", 8) != 0) {
        return false;
    }
    if (!checksum_valid(rsdp, 20)) {
        return false;
    }
    if (rsdp->revision >= 2) {
        if (rsdp->length > 1024)
            return false;               /* nonsense length: do not checksum wild memory */
        size_t ext_len = rsdp->length >= 36 ? rsdp->length : 36;
        if (!checksum_valid(rsdp, ext_len)) {
            return false;
        }
    }
    return true;
}

/* Decode one AML byte value: BytePrefix 0x0A+byte, ZeroOp 0x00, OneOp 0x01, or raw byte */
static bool decode_aml_byte(const uint8_t *aml, size_t aml_len, size_t *p, uint8_t *out) {
    if (*p >= aml_len) {
        return false;
    }
    uint8_t op = aml[*p];
    (*p)++;
    if (op == 0x0A) { /* BytePrefix */
        if (*p >= aml_len) {
            return false;
        }
        *out = aml[*p];
        (*p)++;
        return true;
    } else if (op == 0x00) { /* ZeroOp */
        *out = 0;
        return true;
    } else if (op == 0x01) { /* OneOp */
        *out = 1;
        return true;
    } else {
        /* Raw byte */
        *out = op;
        return true;
    }
}

/* Parse _S5_ package from DSDT AML bytecode */
static bool parse_s5(const struct acpi_sdt_hdr *dsdt, uint8_t *out_typa, uint8_t *out_typb) {
    if (!dsdt || dsdt->length < sizeof(struct acpi_sdt_hdr)) {
        return false;
    }

    const uint8_t *aml = (const uint8_t *)dsdt + sizeof(struct acpi_sdt_hdr);
    size_t aml_len = dsdt->length - sizeof(struct acpi_sdt_hdr);

    for (size_t i = 0; i + 4 <= aml_len; i++) {
        if (aml[i] == '_' && aml[i + 1] == 'S' && aml[i + 2] == '5' && aml[i + 3] == '_') {
            /* Verify preceding NameOp 0x08 (optionally with '\' 0x5C root prefix byte) */
            bool name_op_valid = false;
            if (i >= 1 && aml[i - 1] == 0x08) {
                name_op_valid = true;
            } else if (i >= 2 && aml[i - 1] == '\\' && aml[i - 2] == 0x08) {
                name_op_valid = true;
            }
            if (!name_op_valid) {
                continue;
            }

            /* Followed by PackageOp 0x12 */
            size_t p = i + 4;
            if (p >= aml_len || aml[p] != 0x12) {
                continue;
            }
            p++; /* consume 0x12 */

            /* Decode PkgLength (1-4 bytes) */
            if (p >= aml_len) {
                continue;
            }
            uint8_t lead = aml[p];
            uint8_t byte_count = (lead >> 6) & 0x03; /* 0..3 extra length bytes */
            size_t total_pkg_len_bytes = (size_t)byte_count + 1;
            if (p + total_pkg_len_bytes > aml_len) {
                continue;
            }
            p += total_pkg_len_bytes;

            /* NumElements (1 byte) */
            if (p >= aml_len) {
                continue;
            }
            uint8_t num_elements = aml[p++];
            if (num_elements < 1) {
                continue;
            }

            /* Decode SLP_TYPa */
            uint8_t typa = 0;
            if (!decode_aml_byte(aml, aml_len, &p, &typa)) {
                continue;
            }

            /* Decode SLP_TYPb */
            uint8_t typb = 0;
            if (num_elements >= 2) {
                if (!decode_aml_byte(aml, aml_len, &p, &typb)) {
                    continue;
                }
            }

            *out_typa = typa;
            *out_typb = typb;
            return true;
        }
    }
    return false;
}

/* Process Fixed ACPI Description Table (FADT) */
static void process_fadt(const struct acpi_fadt *fadt) {
    if (fadt->header.length < sizeof(struct acpi_sdt_hdr)) {
        return;
    }

    if (fadt->header.length >= 53) {
        s_smi_cmd = fadt->smi_cmd;
        s_acpi_enable = fadt->acpi_enable;
    }

    if (fadt->header.length >= 72) {
        s_pm1a_cnt_blk = fadt->pm1a_cnt_blk;
        s_pm1b_cnt_blk = fadt->pm1b_cnt_blk;
    }

    /* Reset register support check */
    if (fadt->header.length >= 129 && (fadt->flags & (1U << 10)) != 0) {
        if (fadt->reset_reg.address_space <= 2) {
            s_reset_supported = true;
            s_reset_reg = fadt->reset_reg;
            s_reset_val = fadt->reset_value;
        }
    }

    /* Locate DSDT physical address */
    uint64_t dsdt_phys = 0;
    uint64_t hhdm_size = vmm_hhdm_size();
    if (!hhdm_size)
        hhdm_size = 0x100000000ULL;

    if (fadt->header.length >= 148 && fadt->x_dsdt != 0) {
        if (fadt->x_dsdt >= hhdm_size) {
            boot_warn("ACPI: X_DSDT physical address 0x%lx exceeds HHDM limit, falling back to DSDT",
                      (unsigned long)fadt->x_dsdt);
            if (fadt->header.length >= 44) {
                dsdt_phys = fadt->dsdt;
            }
        } else {
            dsdt_phys = fadt->x_dsdt;
        }
    } else if (fadt->header.length >= 44) {
        dsdt_phys = fadt->dsdt;
    }

    if (dsdt_phys != 0) {
        if (dsdt_phys >= hhdm_size) {
            boot_warn("ACPI: DSDT physical address 0x%lx exceeds HHDM limit, skipping",
                      (unsigned long)dsdt_phys);
        } else {
            const struct acpi_sdt_hdr *dsdt = (const struct acpi_sdt_hdr *)P2V((uintptr_t)dsdt_phys);
            if (dsdt->length < sizeof(struct acpi_sdt_hdr) || !checksum_valid(dsdt, dsdt->length)) {
                char sig[5];
                memcpy(sig, dsdt->signature, 4);
                sig[4] = '\0';
                boot_warn("ACPI: DSDT '%s' has invalid checksum or length, skipping", sig);
            } else {
                s_dsdt = dsdt;
                uint8_t typa = 0;
                uint8_t typb = 0;
                if (parse_s5(dsdt, &typa, &typb)) {
                    s_s5_supported = true;
                    s_s5_typa = typa;
                    s_s5_typb = typb;
                }
            }
        }
    }
}

/* Process Multiple APIC Description Table (MADT) */
static void process_madt(const struct acpi_sdt_hdr *madt) {
    if (madt->length < 44) {
        return;
    }
    int count = 0;
    const uint8_t *p = (const uint8_t *)madt + 44;
    const uint8_t *end = (const uint8_t *)madt + madt->length;
    while (p + 2 <= end) {
        uint8_t type = p[0];
        uint8_t len = p[1];
        if (len < 2 || p + len > end) {
            break;
        }
        if (type == 0 && len >= 8) {
            uint32_t flags = (uint32_t)p[4] | ((uint32_t)p[5] << 8) |
                             ((uint32_t)p[6] << 16) | ((uint32_t)p[7] << 24);
            if ((flags & 1) != 0) {
                count++;
            }
        }
        p += len;
    }
    s_cpu_count = count;
    s_madt = madt;                    /* WP-244: kept for the SMP code (kernel/arch/smp.c) */
}

/* Process a discovered SDT table */
static void process_table(const struct acpi_sdt_hdr *table) {
    if (memcmp(table->signature, "FACP", 4) == 0) {
        process_fadt((const struct acpi_fadt *)table);
    } else if (memcmp(table->signature, "APIC", 4) == 0) {
        process_madt(table);
    } else if (memcmp(table->signature, "MCFG", 4) == 0) {
        s_mcfg = table;
    } else if (memcmp(table->signature, "SSDT", 4) == 0) {
        if (s_nssdt < MAX_SSDTS) {
            s_ssdts[s_nssdt++] = table;
        }
    } else if (memcmp(table->signature, "ECDT", 4) == 0) {
        if (table->length >= sizeof(struct acpi_ecdt)) {
            const struct acpi_ecdt *e = (const struct acpi_ecdt *)table;
            if (e->ec_control.address_space == 1 && e->ec_data.address_space == 1 &&
                e->ec_control.address != 0 && e->ec_data.address != 0) {
                s_ecdt_cmd = (uint16_t)e->ec_control.address;
                s_ecdt_dat = (uint16_t)e->ec_data.address;
                s_ecdt_ok = true;
            }
        }
    }
}

/* Scan EBDA and BIOS area 0xE0000-0xFFFFF for RSDP */
static const struct acpi_rsdp *scan_for_rsdp(void) {
    /* 1. Scan EBDA: read segment from physical 0x40E */
    uint16_t ebda_seg = *(const volatile uint16_t *)P2V(0x40E);
    uint32_t ebda_base = ((uint32_t)ebda_seg) << 4;
    if (ebda_base != 0 && ebda_base <= 0x100000 - 1024) {
        for (uint32_t addr = ebda_base; addr + 20 <= ebda_base + 1024; addr += 16) {
            const struct acpi_rsdp *cand = (const struct acpi_rsdp *)P2V(addr);
            if (memcmp(cand->signature, "RSD PTR ", 8) == 0 && validate_rsdp(cand)) {
                return cand;
            }
        }
    }

    /* 2. Scan BIOS area 0xE0000-0xFFFFF */
    for (uint32_t addr = 0xE0000; addr + 20 <= 0x100000; addr += 16) {
        const struct acpi_rsdp *cand = (const struct acpi_rsdp *)P2V(addr);
        if (memcmp(cand->signature, "RSD PTR ", 8) == 0 && validate_rsdp(cand)) {
            return cand;
        }
    }

    return NULL;
}

void acpi_init(const void *rsdp) {
    const struct acpi_rsdp *chosen_rsdp = NULL;

    /* Initialize all ACPI driver state */
    s_acpi_available = false;
    s_rsdp_rev = 0;
    memset(s_rsdp_oem, 0, sizeof(s_rsdp_oem));
    s_s5_supported = false;
    s_s5_typa = 0;
    s_s5_typb = 0;
    s_smi_cmd = 0;
    s_acpi_enable = 0;
    s_pm1a_cnt_blk = 0;
    s_pm1b_cnt_blk = 0;
    s_reset_supported = false;
    memset(&s_reset_reg, 0, sizeof(s_reset_reg));
    s_reset_val = 0;
    s_cpu_count = 0;
    s_dsdt = NULL;
    s_nssdt = 0;
    s_ecdt_ok = false;
    s_ecdt_cmd = 0;
    s_ecdt_dat = 0;

    if (rsdp != NULL) {
        const struct acpi_rsdp *r = (const struct acpi_rsdp *)rsdp;
        if (validate_rsdp(r)) {
            chosen_rsdp = r;
        }
    }

    if (!chosen_rsdp) {
        chosen_rsdp = scan_for_rsdp();
    }

    if (!chosen_rsdp) {
        boot_warn("ACPI: table discovery failed or RSDP not found");
        return;
    }

    s_rsdp_rev = chosen_rsdp->revision;
    memcpy(s_rsdp_oem, chosen_rsdp->oem_id, 6);
    s_rsdp_oem[6] = '\0';

    uint64_t hhdm_size = vmm_hhdm_size();
    if (!hhdm_size)
        hhdm_size = 0x100000000ULL;

    bool use_xsdt = false;
    if (chosen_rsdp->revision >= 2 && chosen_rsdp->xsdt_address != 0) {
        if (chosen_rsdp->xsdt_address >= hhdm_size) {
            boot_warn("ACPI: XSDT physical address 0x%lx exceeds HHDM limit, falling back to RSDT",
                      (unsigned long)chosen_rsdp->xsdt_address);
        } else {
            const struct acpi_sdt_hdr *xsdt = (const struct acpi_sdt_hdr *)P2V((uintptr_t)chosen_rsdp->xsdt_address);
            if (xsdt->length < sizeof(struct acpi_sdt_hdr) || !checksum_valid(xsdt, xsdt->length)) {
                boot_warn("ACPI: XSDT checksum invalid or corrupted, falling back to RSDT");
            } else {
                use_xsdt = true;
            }
        }
    }

    if (use_xsdt) {
        const struct acpi_sdt_hdr *xsdt = (const struct acpi_sdt_hdr *)P2V((uintptr_t)chosen_rsdp->xsdt_address);
        size_t num_tables = (xsdt->length - sizeof(struct acpi_sdt_hdr)) / sizeof(uint64_t);
        const uint64_t *table_ptrs = (const uint64_t *)((const uint8_t *)xsdt + sizeof(struct acpi_sdt_hdr));
        for (size_t i = 0; i < num_tables; i++) {
            uint64_t phys = table_ptrs[i];
            if (phys == 0) {
                continue;
            }
            if (phys >= hhdm_size) {
                boot_warn("ACPI: table physical address 0x%lx exceeds HHDM limit, skipping",
                          (unsigned long)phys);
                continue;
            }
            const struct acpi_sdt_hdr *table = (const struct acpi_sdt_hdr *)P2V((uintptr_t)phys);
            if (table->length < sizeof(struct acpi_sdt_hdr) || !checksum_valid(table, table->length)) {
                char sig[5];
                memcpy(sig, table->signature, 4);
                sig[4] = '\0';
                boot_warn("ACPI: table '%s' has invalid checksum or length, skipping", sig);
                continue;
            }
            process_table(table);
        }
        s_acpi_available = true;
    } else {
        if (chosen_rsdp->rsdt_address == 0) {
            boot_warn("ACPI: RSDT address is NULL");
            return;
        }
        const struct acpi_sdt_hdr *rsdt = (const struct acpi_sdt_hdr *)P2V(chosen_rsdp->rsdt_address);
        if (rsdt->length < sizeof(struct acpi_sdt_hdr) || !checksum_valid(rsdt, rsdt->length)) {
            boot_warn("ACPI: RSDT checksum invalid or corrupted");
            return;
        }

        size_t num_tables = (rsdt->length - sizeof(struct acpi_sdt_hdr)) / sizeof(uint32_t);
        const uint32_t *table_ptrs = (const uint32_t *)((const uint8_t *)rsdt + sizeof(struct acpi_sdt_hdr));
        for (size_t i = 0; i < num_tables; i++) {
            uint32_t phys = table_ptrs[i];
            if (phys == 0) {
                continue;
            }
            const struct acpi_sdt_hdr *table = (const struct acpi_sdt_hdr *)P2V(phys);
            if (table->length < sizeof(struct acpi_sdt_hdr) || !checksum_valid(table, table->length)) {
                char sig[5];
                memcpy(sig, table->signature, 4);
                sig[4] = '\0';
                boot_warn("ACPI: table '%s' has invalid checksum or length, skipping", sig);
                continue;
            }
            process_table(table);
        }
        s_acpi_available = true;
    }

    if (s_acpi_available) {
        acpi_enable_mode();
    }

    boot_ok("ACPI rev %d (%s): %d CPU(s), S5 %s, reset reg %s",
            (int)s_rsdp_rev, s_rsdp_oem, s_cpu_count,
            s_s5_supported ? "ok" : "missing",
            s_reset_supported ? "yes" : "no");
}

bool acpi_available(void) {
    return s_acpi_available;
}

bool acpi_enable_mode(void) {
    if (!s_acpi_available || s_pm1a_cnt_blk == 0) {
        return false;
    }
    uint16_t pm1a = inw((uint16_t)s_pm1a_cnt_blk);
    if ((pm1a & 1) == 0) {
        if (s_smi_cmd != 0 && s_acpi_enable != 0) {
            outb((uint16_t)s_smi_cmd, s_acpi_enable);
            int timeout = 30000;
            while ((inw((uint16_t)s_pm1a_cnt_blk) & 1) == 0 && timeout > 0) {
                io_wait();
                timeout--;
            }
            if ((inw((uint16_t)s_pm1a_cnt_blk) & 1) == 0) {
                boot_warn("ACPI: failed to switch into ACPI mode (SCI_EN clear)");
                return false;
            }
            boot_ok("ACPI: transitioned hardware to ACPI mode (SCI_EN active)");
            return true;
        }
        return false;
    }
    return true;
}

bool acpi_poweroff(void) {
    if (!s_acpi_available || !s_s5_supported || s_pm1a_cnt_blk == 0) {
        return false;
    }

    /* Ensure ACPI mode is enabled */
    if (!acpi_enable_mode()) {
        return false;
    }

    /* Like Linux: keep the other PM1 control bits (SCI_EN etc.), program SLP_TYP
     * first, then set SLP_EN in a second write. */
    const uint16_t slp_mask = (uint16_t)((7U << 10) | (1U << 13));
    uint16_t val_a = (uint16_t)((inw((uint16_t)s_pm1a_cnt_blk) & ~slp_mask) | ((uint16_t)s_s5_typa << 10));
    uint16_t val_b = 0;
    if (s_pm1b_cnt_blk != 0)
        val_b = (uint16_t)((inw((uint16_t)s_pm1b_cnt_blk) & ~slp_mask) | ((uint16_t)s_s5_typb << 10));
    outw((uint16_t)s_pm1a_cnt_blk, val_a);
    if (s_pm1b_cnt_blk != 0)
        outw((uint16_t)s_pm1b_cnt_blk, val_b);
    outw((uint16_t)s_pm1a_cnt_blk, (uint16_t)(val_a | (1U << 13)));
    if (s_pm1b_cnt_blk != 0)
        outw((uint16_t)s_pm1b_cnt_blk, (uint16_t)(val_b | (1U << 13)));

    /* Spin a bounded delay; returns false if still running */
    for (int i = 0; i < 30000; i++) {
        io_wait();
    }

    return false;
}

bool acpi_reset(void) {
    if (!s_acpi_available || !s_reset_supported) {
        return false;
    }

    if (s_reset_reg.address_space == 0) {
        /* System Memory via P2V */
        uint64_t hhdm_size = vmm_hhdm_size();
        if (!hhdm_size)
            hhdm_size = 0x100000000ULL;
        if (s_reset_reg.address >= hhdm_size || s_reset_reg.address == 0) {
            return false;
        }
        volatile uint8_t *ptr = (volatile uint8_t *)P2V((uintptr_t)s_reset_reg.address);
        *ptr = s_reset_val;
    } else if (s_reset_reg.address_space == 1) {
        /* System I/O via outb */
        if (s_reset_reg.address > 0xFFFF) {
            return false;
        }
        outb((uint16_t)s_reset_reg.address, s_reset_val);
    } else if (s_reset_reg.address_space == 2) {
        /* PCI config via ports 0xCF8/0xCFC, bus 0, device = bits 32-47, function = bits 16-31, offset = bits 0-15 */
        uint64_t addr = s_reset_reg.address;
        uint32_t device = (uint32_t)((addr >> 32) & 0xFFFF);
        uint32_t function = (uint32_t)((addr >> 16) & 0xFFFF);
        uint32_t offset = (uint32_t)(addr & 0xFFFF);
        uint32_t bus = 0;

        uint32_t pci_addr = (1U << 31) |
                            ((bus & 0xFF) << 16) |
                            ((device & 0x1F) << 11) |
                            ((function & 0x07) << 8) |
                            (offset & 0xFC);
        outl(0xCF8, pci_addr);
        outb((uint16_t)(0xCFC + (offset & 3)), s_reset_val);
    } else {
        return false;
    }

    /* Spin a bounded delay; returns false if still running */
    for (int i = 0; i < 30000; i++) {
        io_wait();
    }

    return false;
}

int acpi_cpu_count(void) {
    return s_cpu_count;
}

/* The MADT ("APIC" table) as found by acpi_init, or NULL (WP-244). Layout: 36-byte header, u32 LAPIC
 * address, u32 flags, then variable-length interrupt controller structures. */
const void *acpi_madt_table(uint32_t *len) {
    if (s_madt && len) {
        *len = s_madt->length;
    }
    return s_madt;
}

/* WP-295: the MCFG table (PCI Express ECAM windows) or NULL. Layout: 36-byte header, 8 reserved bytes, then
 * 16-byte entries { u64 base, u16 segment, u8 start bus, u8 end bus, u32 reserved }. */
const void *acpi_mcfg_table(uint32_t *len) {
    if (s_mcfg && len) {
        *len = s_mcfg->length;
    }
    return s_mcfg;
}

const struct acpi_sdt_hdr *acpi_dsdt(uint32_t *len) {
    if (s_dsdt && len) {
        *len = s_dsdt->length;
    }
    return s_dsdt;
}

int acpi_ssdt_count(void) {
    return s_nssdt;
}

const struct acpi_sdt_hdr *acpi_ssdt(int idx, uint32_t *len) {
    if (idx < 0 || idx >= s_nssdt) {
        return NULL;
    }
    if (len) {
        *len = s_ssdts[idx]->length;
    }
    return s_ssdts[idx];
}

bool acpi_ecdt_ports(uint16_t *cmd_port, uint16_t *dat_port) {
    if (!s_ecdt_ok) {
        return false;
    }
    if (cmd_port) {
        *cmd_port = s_ecdt_cmd;
    }
    if (dat_port) {
        *dat_port = s_ecdt_dat;
    }
    return true;
}
