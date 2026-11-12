/* Intel Wi-Fi PCI device ids (vendor 8086), WP-295.
 *
 * Built from the device lists of Linux iwlwifi (drivers/net/wireless/intel/iwlwifi/pcie/drv.c, the
 * iwl_hw_card_ids table, mainline as read from kernel.org in October 2026): every distinct device id that
 * the mainline table lists for the 9000 ("9260/9462/9560"), 22000 ("AX200/AX201/AX203"), AX210/AX211 and
 * the Wi-Fi 7 (BE200/BE201/BE202) generations. Linux matches on the device id with the subsystem id
 * ignored (PCI_ANY_ID) for all of these, except where the subsystem only picks a marketing name or an RF
 * module (e.g. 06F0:0074 AX201 vs 06F0:0030 9560); that choice is made here from the chip's RF_ID register
 * instead, so the subsystem id does not take part in matching. Pre-9000 generations (3945, 4965, 5000,
 * 6000, 7260, 8260 ...) are not Wi-Fi 5/6 CNVi chips and are not listed.
 *
 * iwl_match_class() additionally accepts any Intel function of class 0x0280 that is not in the table, so
 * a card with a new id still gets a diagnostic ("id not matched") instead of being silently skipped. */
#pragma once
#include "types.h"

enum iwl_family {
    FAM_QU,        /* "Qu"/"QuZ" silicon, context info gen1: AX201, 9560 on CNVi (the only one stage A drives) */
    FAM_CC,        /* "Cc" AX200 */
    FAM_9000,      /* 9260/9462/9560 discrete (Jf RF) */
    FAM_AX210,     /* Ty/So/Ma/Gl: AX210, AX211, AX411 ... prph scratch + context info gen3 */
    FAM_BZ,        /* Bz/Sc: BE200/BE201/BE202 and later */
};

struct iwl_idtab {
    uint16_t dev;
    uint8_t fam;
    const char *name;
};

/* every id below is in the Linux table; the comment names the Linux mac cfg */
static const struct iwl_idtab iwl_ids[] = {
    /* Qu family (iwl_qu_mac_cfg, iwl_qu_medium_latency_mac_cfg, iwl_qu_long_latency_mac_cfg) */
    { 0x06f0, FAM_QU,    "AX201" },        /* the owner's Tulpar T5: 8086:06F0, subsystem 0074 */
    { 0x02f0, FAM_QU,    "AX201" },
    { 0x34f0, FAM_QU,    "AX201" },
    { 0x3df0, FAM_QU,    "AX201" },
    { 0x4df0, FAM_QU,    "AX201" },
    { 0x43f0, FAM_QU,    "AX201" },
    { 0xa0f0, FAM_QU,    "AX201" },
    /* AX200 (iwl_ax200_mac_cfg) */
    { 0x2723, FAM_CC,    "AX200" },
    /* 9000 generation (iwl9000_mac_cfg, iwl9560_mac_cfg, iwl9560_long_latency / shared_clk) */
    { 0x2526, FAM_9000,  "9000" },
    { 0x271b, FAM_9000,  "9000" },
    { 0x271c, FAM_9000,  "9000" },
    { 0x9df0, FAM_9000,  "9000" },
    { 0xa370, FAM_9000,  "9000" },
    { 0x30dc, FAM_9000,  "9000" },
    { 0x31dc, FAM_9000,  "9000" },
    /* AX210 / AX211 (iwl_ty_mac_cfg, iwl_so_*, iwl_ma_mac_cfg, iwl_gl_mac_cfg) */
    { 0x2725, FAM_AX210, "AX210" },
    { 0x2729, FAM_AX210, "AX211" },        /* Ma */
    { 0x272b, FAM_AX210, "AX211" },        /* Gl */
    { 0x51f0, FAM_QU,    "AX201" },        /* So long latency / AX201 */
    { 0x51f1, FAM_QU,    "AX201" },
    { 0x54f0, FAM_AX210, "AX211" },
    { 0x7a70, FAM_AX210, "AX211" },
    { 0x7af0, FAM_AX210, "AX211" },
    { 0x7e40, FAM_AX210, "AX211" },
    { 0x7f70, FAM_AX210, "AX211" },
    /* Wi-Fi 7 (iwl_bz_mac_cfg, iwl_sc_mac_cfg) */
    { 0x4d40, FAM_BZ,    "BE200" },
    { 0x7740, FAM_BZ,    "BE200" },
    { 0xa840, FAM_BZ,    "BE200" },
    { 0x6e70, FAM_BZ,    "BE200" },
    { 0x9327, FAM_BZ,    "BE200" },
    { 0xd240, FAM_BZ,    "BE200" },
    { 0xd340, FAM_BZ,    "BE200" },
    { 0xe340, FAM_BZ,    "BE200" },
    { 0xe440, FAM_BZ,    "BE200" },
};
#define IWL_NIDS (sizeof iwl_ids / sizeof iwl_ids[0])

static inline const struct iwl_idtab *iwl_lookup(uint16_t vendor, uint16_t device)
{
    if (vendor != 0x8086)
        return NULL;
    for (unsigned i = 0; i < IWL_NIDS; i++)
        if (iwl_ids[i].dev == device)
            return &iwl_ids[i];
    return NULL;
}
