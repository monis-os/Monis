/* Intel Wi-Fi firmware file parser (the "iwl_ucode_header + TLV" container).
 * Plain C with no kernel dependencies, so the same source is built into the kernel and into the
 * host unit test (scripts/iwltest.c). Nothing in the file is trusted: every length is checked
 * against the buffer before it is used. The section data are NOT copied, they point into the
 * caller's buffer, which must stay alive as long as the struct is used. */
#pragma once
#include <stdint.h>
#include <stddef.h>

#define IWL_FW_MAX_SECS      96     /* sections per image (the runtime image of the AX201 has about 25) */
#define IWL_FW_MAX_CMDVER    512
#define IWL_FW_API_WORDS     4      /* 128 API bits */
#define IWL_FW_CAPA_WORDS    8      /* 256 capability bits */

#define IWL_SEC_SEP_CPU      0xFFFFCCCCu   /* CPU1_CPU2_SEPARATOR_SECTION */
#define IWL_SEC_SEP_PAGING   0xAAAABBBBu   /* PAGING_SEPARATOR_SECTION */

struct iwl_fw_sec {
    uint32_t offset;                /* device address (or a separator marker) */
    uint32_t len;                   /* bytes of data */
    const uint8_t *data;
};

struct iwl_fw_img {
    struct iwl_fw_sec sec[IWL_FW_MAX_SECS];
    int nsec;                       /* entries including the separators */
    int lmac_cnt, umac_cnt, paging_cnt;     /* sections of each kind (separators excluded) */
    int separators;                 /* separator entries seen */
    uint32_t total_bytes;           /* payload bytes of all real sections */
    uint32_t max_sec;               /* biggest single section */
};

struct iwl_fw_cmdver {
    uint8_t cmd, group, cmd_ver, notif_ver;
};

struct iwl_fw {
    char err[96];                   /* why the parse failed (empty on success) */
    char human[65];                 /* the 64-byte human readable string of the header */
    uint32_t ver, build;            /* header fields; ver = major.minor.api.serial packed */
    char version[48];               /* "major.minor.local" from IWL_UCODE_TLV_FW_VERSION */
    uint32_t fw_major, fw_minor, fw_local;
    int have_fw_version;
    uint32_t flags;                 /* IWL_UCODE_TLV_FLAGS */
    uint32_t phy_sku;               /* IWL_UCODE_TLV_PHY_SKU: radio type/step/dash + chains */
    uint32_t num_cpu;
    uint32_t paging_mem_size;
    uint32_t n_scan_channels;
    uint32_t api[IWL_FW_API_WORDS];
    uint32_t capa[IWL_FW_CAPA_WORDS];
    struct iwl_fw_cmdver cmdver[IWL_FW_MAX_CMDVER];
    int ncmdver;
    struct iwl_fw_img rt;           /* SEC_RT: the runtime image, the only one the unified firmware needs */
    struct iwl_fw_img init;         /* SEC_INIT (normally empty for the 22000 family) */
    const uint8_t *iml;             /* IWL_UCODE_TLV_IML (AX210 and later only) */
    uint32_t iml_len;
    int ntlv, nunknown;             /* TLVs seen / of types this parser ignores */
};

/* returns 0 on success; on failure fw->err says why and the return is -1 */
int iwl_fw_parse(const uint8_t *buf, size_t len, struct iwl_fw *fw);

/* 1 if the API/capability bit is set */
int iwl_fw_has_api(const struct iwl_fw *fw, unsigned bit);
int iwl_fw_has_capa(const struct iwl_fw *fw, unsigned bit);
/* version of a command/notification advertised in IWL_UCODE_TLV_CMD_VERSIONS, or -1 */
int iwl_fw_cmd_ver(const struct iwl_fw *fw, unsigned group, unsigned cmd);
int iwl_fw_notif_ver(const struct iwl_fw *fw, unsigned group, unsigned cmd);
