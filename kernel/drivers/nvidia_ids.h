/* kernel/drivers/nvidia_ids.h - Complete NVIDIA GeForce PCI Device ID & Chipset Table
 * Generated from d:\Monis\universal.txt (Turing -> Ampere -> Ada Lovelace -> Blackwell).
 * Vendor ID: 0x10DE (NVIDIA Corporation).
 */
#ifndef MONIS_NVIDIA_IDS_H
#define MONIS_NVIDIA_IDS_H

#include "types.h"

enum nv_gen {
    NV_GEN_TURING    = 0x16,
    NV_GEN_AMPERE    = 0x17,
    NV_GEN_ADA       = 0x19,
    NV_GEN_BLACKWELL = 0x1B,
};

struct nv_gpu_id {
    uint16_t    dev_id;
    uint8_t     gen;        /* enum nv_gen */
    uint8_t     fw_group;   /* 0=tu102, 1=tu116, 2=ga102, 3=ad102, 4=gb202 */
    const char *chip;
    const char *name;
};

static const struct nv_gpu_id nv_gpu_ids[] = {
    /* ---- TURING (GTX 16 & RTX 20 Series) ---- */
    { 0x1F83, NV_GEN_TURING, 1, "TU117", "GeForce GTX 1630" },
    { 0x1F82, NV_GEN_TURING, 1, "TU117", "GeForce GTX 1650" },
    { 0x2188, NV_GEN_TURING, 1, "TU116", "GeForce GTX 1650 (GDDR6)" },
    { 0x1F0A, NV_GEN_TURING, 0, "TU106", "GeForce GTX 1650 (GDDR6)" },
    { 0x1F91, NV_GEN_TURING, 1, "TU117", "GeForce GTX 1650 Mobile" },
    { 0x1F96, NV_GEN_TURING, 1, "TU117", "GeForce GTX 1650 Mobile" },
    { 0x1F99, NV_GEN_TURING, 1, "TU117", "GeForce GTX 1650 Mobile" },
    { 0x1F9D, NV_GEN_TURING, 1, "TU117", "GeForce GTX 1650 Mobile" },
    { 0x1FD9, NV_GEN_TURING, 1, "TU117", "GeForce GTX 1650 Mobile" },
    { 0x1FDD, NV_GEN_TURING, 1, "TU117", "GeForce GTX 1650 Mobile" },
    { 0x2187, NV_GEN_TURING, 1, "TU116", "GeForce GTX 1650 SUPER" },
    { 0x1F95, NV_GEN_TURING, 1, "TU117", "GeForce GTX 1650 Ti Mobile" },
    { 0x2192, NV_GEN_TURING, 1, "TU116", "GeForce GTX 1650 Ti Mobile" },
    { 0x2184, NV_GEN_TURING, 1, "TU116", "GeForce GTX 1660" },
    { 0x21C4, NV_GEN_TURING, 1, "TU116", "GeForce GTX 1660 SUPER" },
    { 0x2182, NV_GEN_TURING, 1, "TU116", "GeForce GTX 1660 Ti" },
    { 0x2191, NV_GEN_TURING, 1, "TU116", "GeForce GTX 1660 Ti Mobile" },
    { 0x1F08, NV_GEN_TURING, 0, "TU106", "GeForce RTX 2060" },
    { 0x1E89, NV_GEN_TURING, 0, "TU104", "GeForce RTX 2060" },
    { 0x1F03, NV_GEN_TURING, 0, "TU106", "GeForce RTX 2060 / 2070 SUPER" },
    { 0x1F11, NV_GEN_TURING, 0, "TU106", "GeForce RTX 2060 Mobile" },
    { 0x1F12, NV_GEN_TURING, 0, "TU106", "GeForce RTX 2060 Mobile" },
    { 0x1F15, NV_GEN_TURING, 0, "TU106", "GeForce RTX 2060 Mobile" },
    { 0x1F55, NV_GEN_TURING, 0, "TU106", "GeForce RTX 2060 Max-Q" },
    { 0x1F06, NV_GEN_TURING, 0, "TU106", "GeForce RTX 2060 SUPER" },
    { 0x1F42, NV_GEN_TURING, 0, "TU106", "GeForce RTX 2060 SUPER" },
    { 0x1F47, NV_GEN_TURING, 0, "TU106", "GeForce RTX 2060 SUPER" },
    { 0x1F02, NV_GEN_TURING, 0, "TU106", "GeForce RTX 2070" },
    { 0x1F07, NV_GEN_TURING, 0, "TU106", "GeForce RTX 2070" },
    { 0x1F10, NV_GEN_TURING, 0, "TU106", "GeForce RTX 2070 Mobile" },
    { 0x1F14, NV_GEN_TURING, 0, "TU106", "GeForce RTX 2070 Mobile" },
    { 0x1F50, NV_GEN_TURING, 0, "TU106", "GeForce RTX 2070 Mobile" },
    { 0x1F51, NV_GEN_TURING, 0, "TU106", "GeForce RTX 2070 Mobile" },
    { 0x1F54, NV_GEN_TURING, 0, "TU106", "GeForce RTX 2070 Max-Q" },
    { 0x1E84, NV_GEN_TURING, 0, "TU104", "GeForce RTX 2070 SUPER" },
    { 0x1EC2, NV_GEN_TURING, 0, "TU104", "GeForce RTX 2070 SUPER" },
    { 0x1EC7, NV_GEN_TURING, 0, "TU104", "GeForce RTX 2070 / 2080 SUPER" },
    { 0x1E91, NV_GEN_TURING, 0, "TU104", "GeForce RTX 2070 SUPER Mobile" },
    { 0x1ED1, NV_GEN_TURING, 0, "TU104", "GeForce RTX 2070 SUPER Mobile" },
    { 0x1E82, NV_GEN_TURING, 0, "TU104", "GeForce RTX 2080" },
    { 0x1E87, NV_GEN_TURING, 0, "TU104", "GeForce RTX 2080" },
    { 0x1E90, NV_GEN_TURING, 0, "TU104", "GeForce RTX 2080 Mobile" },
    { 0x1ED0, NV_GEN_TURING, 0, "TU104", "GeForce RTX 2080 Mobile" },
    { 0x1E81, NV_GEN_TURING, 0, "TU104", "GeForce RTX 2080 SUPER" },
    { 0x1E93, NV_GEN_TURING, 0, "TU104", "GeForce RTX 2080 SUPER Mobile" },
    { 0x1ED3, NV_GEN_TURING, 0, "TU104", "GeForce RTX 2080 SUPER Mobile" },
    { 0x1E04, NV_GEN_TURING, 0, "TU102", "GeForce RTX 2080 Ti" },
    { 0x1E07, NV_GEN_TURING, 0, "TU102", "GeForce RTX 2080 Ti" },
    { 0x1E02, NV_GEN_TURING, 0, "TU102", "NVIDIA TITAN RTX" },

    /* ---- AMPERE (RTX 30 Series) ---- */
    { 0x2507, NV_GEN_AMPERE, 2, "GA106", "GeForce RTX 3050" },
    { 0x2508, NV_GEN_AMPERE, 2, "GA106", "GeForce RTX 3050" },
    { 0x2582, NV_GEN_AMPERE, 2, "GA107", "GeForce RTX 3050" },
    { 0x2584, NV_GEN_AMPERE, 2, "GA107", "GeForce RTX 3050" },
    { 0x25A2, NV_GEN_AMPERE, 2, "GA107", "GeForce RTX 3050 Laptop" },
    { 0x25A5, NV_GEN_AMPERE, 2, "GA107", "GeForce RTX 3050 Laptop" },
    { 0x25AB, NV_GEN_AMPERE, 2, "GA107", "GeForce RTX 3050 Laptop" },
    { 0x25AC, NV_GEN_AMPERE, 2, "GA107", "GeForce RTX 3050 Laptop" },
    { 0x25E2, NV_GEN_AMPERE, 2, "GA107", "GeForce RTX 3050 Laptop" },
    { 0x25E5, NV_GEN_AMPERE, 2, "GA107", "GeForce RTX 3050 Laptop" },
    { 0x25A0, NV_GEN_AMPERE, 2, "GA107", "GeForce RTX 3050 Ti Laptop" },
    { 0x25E0, NV_GEN_AMPERE, 2, "GA107", "GeForce RTX 3050 Ti Laptop" },
    { 0x2523, NV_GEN_AMPERE, 2, "GA106", "GeForce RTX 3050 Ti Laptop" },
    { 0x2503, NV_GEN_AMPERE, 2, "GA106", "GeForce RTX 3060" },
    { 0x2504, NV_GEN_AMPERE, 2, "GA106", "GeForce RTX 3060" },
    { 0x2487, NV_GEN_AMPERE, 2, "GA104", "GeForce RTX 3060" },
    { 0x2520, NV_GEN_AMPERE, 2, "GA106", "GeForce RTX 3060 Laptop" },
    { 0x2560, NV_GEN_AMPERE, 2, "GA106", "GeForce RTX 3060 Laptop" },
    { 0x2486, NV_GEN_AMPERE, 2, "GA104", "GeForce RTX 3060 Ti" },
    { 0x2489, NV_GEN_AMPERE, 2, "GA104", "GeForce RTX 3060 Ti" },
    { 0x24C9, NV_GEN_AMPERE, 2, "GA104", "GeForce RTX 3060 Ti" },
    { 0x2414, NV_GEN_AMPERE, 2, "GA103", "GeForce RTX 3060 Ti" },
    { 0x2484, NV_GEN_AMPERE, 2, "GA104", "GeForce RTX 3070" },
    { 0x2488, NV_GEN_AMPERE, 2, "GA104", "GeForce RTX 3070" },
    { 0x249D, NV_GEN_AMPERE, 2, "GA104", "GeForce RTX 3070 Laptop" },
    { 0x24DD, NV_GEN_AMPERE, 2, "GA104", "GeForce RTX 3070 Laptop" },
    { 0x2482, NV_GEN_AMPERE, 2, "GA104", "GeForce RTX 3070 Ti" },
    { 0x2207, NV_GEN_AMPERE, 2, "GA102", "GeForce RTX 3070 Ti" },
    { 0x24A0, NV_GEN_AMPERE, 2, "GA104", "GeForce RTX 3070 Ti Laptop" },
    { 0x24E0, NV_GEN_AMPERE, 2, "GA104", "GeForce RTX 3070 Ti Laptop" },
    { 0x2206, NV_GEN_AMPERE, 2, "GA102", "GeForce RTX 3080" },
    { 0x2216, NV_GEN_AMPERE, 2, "GA102", "GeForce RTX 3080" },
    { 0x220A, NV_GEN_AMPERE, 2, "GA102", "GeForce RTX 3080 12GB" },
    { 0x249C, NV_GEN_AMPERE, 2, "GA104", "GeForce RTX 3080 Laptop" },
    { 0x24DC, NV_GEN_AMPERE, 2, "GA104", "GeForce RTX 3080 Laptop" },
    { 0x2208, NV_GEN_AMPERE, 2, "GA102", "GeForce RTX 3080 Ti" },
    { 0x2205, NV_GEN_AMPERE, 2, "GA102", "GeForce RTX 3080 Ti" },
    { 0x2420, NV_GEN_AMPERE, 2, "GA103", "GeForce RTX 3080 Ti Laptop" },
    { 0x2460, NV_GEN_AMPERE, 2, "GA103", "GeForce RTX 3080 Ti Laptop" },
    { 0x2204, NV_GEN_AMPERE, 2, "GA102", "GeForce RTX 3090" },
    { 0x2203, NV_GEN_AMPERE, 2, "GA102", "GeForce RTX 3090 Ti" },

    /* ---- ADA LOVELACE (RTX 40 Series) ---- */
    { 0x28A1, NV_GEN_ADA, 3, "AD107", "GeForce RTX 4050 Laptop" },
    { 0x28E1, NV_GEN_ADA, 3, "AD107", "GeForce RTX 4050 Laptop" },
    { 0x2882, NV_GEN_ADA, 3, "AD107", "GeForce RTX 4060" },
    { 0x2808, NV_GEN_ADA, 3, "AD106", "GeForce RTX 4060" },
    { 0x28A0, NV_GEN_ADA, 3, "AD107", "GeForce RTX 4060 Laptop" },
    { 0x28E0, NV_GEN_ADA, 3, "AD107", "GeForce RTX 4060 Laptop" },
    { 0x2803, NV_GEN_ADA, 3, "AD106", "GeForce RTX 4060 Ti" },
    { 0x2805, NV_GEN_ADA, 3, "AD106", "GeForce RTX 4060 Ti" },
    { 0x2788, NV_GEN_ADA, 3, "AD104", "GeForce RTX 4060 Ti" },
    { 0x2786, NV_GEN_ADA, 3, "AD104", "GeForce RTX 4070" },
    { 0x2709, NV_GEN_ADA, 3, "AD103", "GeForce RTX 4070" },
    { 0x2820, NV_GEN_ADA, 3, "AD106", "GeForce RTX 4070 Laptop" },
    { 0x2860, NV_GEN_ADA, 3, "AD106", "GeForce RTX 4070 Laptop" },
    { 0x2783, NV_GEN_ADA, 3, "AD104", "GeForce RTX 4070 SUPER" },
    { 0x2782, NV_GEN_ADA, 3, "AD104", "GeForce RTX 4070 Ti" },
    { 0x2705, NV_GEN_ADA, 3, "AD103", "GeForce RTX 4070 Ti SUPER" },
    { 0x2689, NV_GEN_ADA, 3, "AD102", "GeForce RTX 4070 Ti SUPER" },
    { 0x2704, NV_GEN_ADA, 3, "AD103", "GeForce RTX 4080" },
    { 0x27A0, NV_GEN_ADA, 3, "AD104", "GeForce RTX 4080 Laptop" },
    { 0x27E0, NV_GEN_ADA, 3, "AD104", "GeForce RTX 4080 Laptop" },
    { 0x2702, NV_GEN_ADA, 3, "AD103", "GeForce RTX 4080 SUPER" },
    { 0x2684, NV_GEN_ADA, 3, "AD102", "GeForce RTX 4090" },
    { 0x2717, NV_GEN_ADA, 3, "AD103", "GeForce RTX 4090 Laptop" },
    { 0x2757, NV_GEN_ADA, 3, "AD103", "GeForce RTX 4090 Laptop" },
    { 0x2685, NV_GEN_ADA, 3, "AD102", "GeForce RTX 4090 D" },

    /* ---- BLACKWELL (RTX 50 Series) ---- */
    { 0x2D83, NV_GEN_BLACKWELL, 4, "GB207", "GeForce RTX 5050" },
    { 0x2D98, NV_GEN_BLACKWELL, 4, "GB207", "GeForce RTX 5050 Laptop" },
    { 0x2DD8, NV_GEN_BLACKWELL, 4, "GB207", "GeForce RTX 5050 Laptop" },
    { 0x2D05, NV_GEN_BLACKWELL, 4, "GB206", "GeForce RTX 5060" },
    { 0x2F06, NV_GEN_BLACKWELL, 4, "GB205", "GeForce RTX 5060" },
    { 0x2D19, NV_GEN_BLACKWELL, 4, "GB206", "GeForce RTX 5060 Laptop" },
    { 0x2D59, NV_GEN_BLACKWELL, 4, "GB206", "GeForce RTX 5060 Laptop" },
    { 0x2D04, NV_GEN_BLACKWELL, 4, "GB206", "GeForce RTX 5060 Ti" },
    { 0x2F04, NV_GEN_BLACKWELL, 4, "GB205", "GeForce RTX 5070" },
    { 0x2D18, NV_GEN_BLACKWELL, 4, "GB206", "GeForce RTX 5070 Laptop" },
    { 0x2D58, NV_GEN_BLACKWELL, 4, "GB206", "GeForce RTX 5070 Laptop" },
    { 0x2C05, NV_GEN_BLACKWELL, 4, "GB203", "GeForce RTX 5070 Ti" },
    { 0x2F18, NV_GEN_BLACKWELL, 4, "GB205", "GeForce RTX 5070 Ti Laptop" },
    { 0x2F58, NV_GEN_BLACKWELL, 4, "GB205", "GeForce RTX 5070 Ti Laptop" },
    { 0x2C02, NV_GEN_BLACKWELL, 4, "GB203", "GeForce RTX 5080" },
    { 0x2C19, NV_GEN_BLACKWELL, 4, "GB203", "GeForce RTX 5080 Laptop" },
    { 0x2C59, NV_GEN_BLACKWELL, 4, "GB203", "GeForce RTX 5080 Laptop" },
    { 0x2B85, NV_GEN_BLACKWELL, 4, "GB202", "GeForce RTX 5090" },
    { 0x2C18, NV_GEN_BLACKWELL, 4, "GB203", "GeForce RTX 5090 Laptop" },
    { 0x2C58, NV_GEN_BLACKWELL, 4, "GB203", "GeForce RTX 5090 Laptop" },
    { 0x2B87, NV_GEN_BLACKWELL, 4, "GB202", "GeForce RTX 5090 D" },
    { 0x2B8C, NV_GEN_BLACKWELL, 4, "GB202", "GeForce RTX 5090 D" },
};

static inline const struct nv_gpu_id *nv_lookup_gpu(uint16_t dev_id)
{
    for (size_t i = 0; i < sizeof(nv_gpu_ids) / sizeof(nv_gpu_ids[0]); i++) {
        if (nv_gpu_ids[i].dev_id == dev_id)
            return &nv_gpu_ids[i];
    }
    return NULL;
}

#endif /* MONIS_NVIDIA_IDS_H */
