#ifndef _LINUXKPI_IEEE80211_H
#define _LINUXKPI_IEEE80211_H

#include <linux/types.h>
#include <linux/if_ether.h>
#include <asm/byteorder.h>

#define IEEE80211_MAX_SSID_LEN      32
#define IEEE80211_MAX_DATA_LEN      2304
#define IEEE80211_MAX_FRAME_LEN     2352
#define IEEE80211_FCS_LEN           4
#ifndef FCS_LEN
#define FCS_LEN                     4
#endif
#define IEEE80211_MAX_AMPDU_BUF_HT  0x40
#define IEEE80211_MAX_AMPDU_BUF_HE  0x100
#define IEEE80211_MAX_AMPDU_BUF_EHT 0x400
#define IEEE80211_NUM_TIDS          16
#define IEEE80211_NUM_ACS           4

#define IEEE80211_FCTL_VERS         0x0003
#define IEEE80211_FCTL_FTYPE        0x000c
#define IEEE80211_FCTL_STYPE        0x00f0
#define IEEE80211_FCTL_TODS         0x0100
#define IEEE80211_FCTL_FROMDS       0x0200
#define IEEE80211_FCTL_MOREFRAGS    0x0400
#define IEEE80211_FCTL_RETRY        0x0800
#define IEEE80211_FCTL_PM           0x1000
#define IEEE80211_FCTL_MOREDATA     0x2000
#define IEEE80211_FCTL_PROTECTED    0x4000
#define IEEE80211_FCTL_ORDER        0x8000

#define IEEE80211_FTYPE_MGMT        0x0000
#define IEEE80211_FTYPE_CTL         0x0004
#define IEEE80211_FTYPE_DATA        0x0008
#define IEEE80211_FTYPE_EXT         0x000c

#define IEEE80211_STYPE_ASSOC_REQ    0x0000
#define IEEE80211_STYPE_ASSOC_RESP   0x0010
#define IEEE80211_STYPE_REASSOC_REQ  0x0020
#define IEEE80211_STYPE_REASSOC_RESP 0x0030
#define IEEE80211_STYPE_PROBE_REQ    0x0040
#define IEEE80211_STYPE_PROBE_RESP   0x0050
#define IEEE80211_STYPE_BEACON       0x0080
#define IEEE80211_STYPE_ATIM         0x0090
#define IEEE80211_STYPE_DISASSOC     0x00A0
#define IEEE80211_STYPE_AUTH         0x00B0
#define IEEE80211_STYPE_DEAUTH       0x00C0
#define IEEE80211_STYPE_ACTION       0x00D0

#define IEEE80211_STYPE_DATA         0x0000
#define IEEE80211_STYPE_NULLFUNC     0x0040
#define IEEE80211_STYPE_QOS_DATA     0x0080
#define IEEE80211_STYPE_QOS_NULLFUNC 0x00C0
#define IEEE80211_STYPE_BACK_REQ     0x0080
#define IEEE80211_STYPE_BACK         0x0090
#define IEEE80211_STYPE_PSPOLL       0x00A0
#define IEEE80211_STYPE_RTS          0x00B0
#define IEEE80211_STYPE_CTS          0x00C0
#define IEEE80211_STYPE_ACK          0x00D0

#define IEEE80211_SCTL_FRAG          0x000F
#define IEEE80211_SCTL_SEQ           0xFFF0

#define IEEE80211_QOS_CTL_TID_MASK   0x000f
#define IEEE80211_QOS_CTL_A_MSDU_PRESENT 0x0080
#define IEEE80211_QOS_CTL_ACK_POLICY_MASK 0x0060
#define IEEE80211_QOS_CTL_ACK_POLICY_NOACK 0x0020
#define IEEE80211_BAR_CTRL_TID_INFO_MASK 0xf000
#define IEEE80211_BAR_CTRL_TID_INFO_SHIFT 12

#define IEEE80211_CCMP_HDR_LEN       8
#define IEEE80211_CCMP_MIC_LEN       8
#define IEEE80211_CCMP_PN_LEN        6
#define IEEE80211_TKIP_IV_LEN        8
#define IEEE80211_GCMP_HDR_LEN       8
#define IEEE80211_GCMP_MIC_LEN       16
#define IEEE80211_GCMP_PN_LEN        6
#define IEEE80211_WEP_IV_LEN         4
#define IEEE80211_WEP_ICV_LEN        4

#define WLAN_EID_SSID                0
#define WLAN_EID_SUPP_RATES          1
#define WLAN_EID_DS_PARAMS           3
#define WLAN_EID_TIM                 5
#define WLAN_EID_COUNTRY             7
#define WLAN_EID_REQUEST             10
#define WLAN_EID_EXT_CHANSWITCH_ANN  60
#define WLAN_EID_RSN                 48
#define WLAN_EID_EXT_SUPP_RATES      50
#define WLAN_EID_HT_CAPABILITY       45
#define WLAN_EID_HT_OPERATION        61
#define WLAN_EID_VHT_CAPABILITY      191
#define WLAN_EID_VHT_OPERATION       192
#define WLAN_EID_EXT_CAPABILITY      127
#define WLAN_EID_VENDOR_SPECIFIC     221
#define WLAN_EID_EXTENSION           255

#define IEEE80211_HT_MCS_MASK_LEN    10

struct ieee80211_mcs_info {
    u8 rx_mask[IEEE80211_HT_MCS_MASK_LEN];
    __le16 rx_highest;
    u8 tx_params;
    u8 reserved[3];
} __packed;

struct ieee80211_ht_cap {
    __le16 cap_info;
    u8 ampdu_params_info;
    struct ieee80211_mcs_info mcs;
    __le16 extended_ht_cap_info;
    __le32 tx_BF_cap_info;
    u8 antenna_selection_info;
} __packed;

struct ieee80211_vht_mcs_info {
    __le16 rx_mcs_map;
    __le16 rx_highest;
    __le16 tx_mcs_map;
    __le16 tx_highest;
} __packed;

struct ieee80211_vht_cap {
    __le32 vht_cap_info;
    struct ieee80211_vht_mcs_info supp_mcs;
} __packed;

struct ieee80211_he_cap_elem {
    u8 mac_cap_info[6];
    u8 phy_cap_info[11];
} __packed;

struct ieee80211_he_mcs_nss_supp {
    __le16 rx_mcs_80;
    __le16 tx_mcs_80;
    __le16 rx_mcs_160;
    __le16 tx_mcs_160;
    __le16 rx_mcs_80p80;
    __le16 tx_mcs_80p80;
} __packed;

struct ieee80211_hdr {
    __le16 frame_control;
    __le16 duration_id;
    u8 addr1[ETH_ALEN];
    u8 addr2[ETH_ALEN];
    u8 addr3[ETH_ALEN];
    __le16 seq_ctrl;
    u8 addr4[ETH_ALEN];
} __packed __aligned(2);

struct ieee80211_hdr_3addr {
    __le16 frame_control;
    __le16 duration_id;
    u8 addr1[ETH_ALEN];
    u8 addr2[ETH_ALEN];
    u8 addr3[ETH_ALEN];
    __le16 seq_ctrl;
} __packed __aligned(2);

struct ieee80211_qos_hdr {
    __le16 frame_control;
    __le16 duration_id;
    u8 addr1[ETH_ALEN];
    u8 addr2[ETH_ALEN];
    u8 addr3[ETH_ALEN];
    __le16 seq_ctrl;
    __le16 qos_ctrl;
} __packed __aligned(2);

struct ieee80211_mgmt {
    __le16 frame_control;
    __le16 duration;
    u8 da[ETH_ALEN];
    u8 sa[ETH_ALEN];
    u8 bssid[ETH_ALEN];
    __le16 seq_ctrl;
    union {
        struct {
            u8 variable[0];
        } __packed probe_req;
        struct {
            __le16 auth_alg;
            __le16 auth_transaction;
            __le16 status_code;
            u8 variable[];
        } __packed auth;
        struct {
            __le16 reason_code;
        } __packed deauth;
        struct {
            __le16 capab_info;
            __le16 listen_interval;
            u8 variable[];
        } __packed assoc_req;
        struct {
            __le16 capab_info;
            __le16 status_code;
            __le16 aid;
            u8 variable[];
        } __packed assoc_resp;
        struct {
            __le64 timestamp;
            __le16 beacon_int;
            __le16 capab_info;
            u8 variable[];
        } __packed beacon;
        struct {
            __le64 timestamp;
            __le16 beacon_int;
            __le16 capab_info;
            u8 variable[];
        } __packed probe_resp;
        struct {
            u8 category;
            union {
                struct { u8 action_code; u8 variable[]; } __packed wme_action;
                struct { u8 action_code; u8 dialog_token; u8 status_code; u8 variable[]; } __packed addba_resp;
                struct { u8 action_code; u8 dialog_token; u8 follow_up; u8 tod[6]; u8 toa[6]; __le16 tod_err; __le16 toa_err; } __packed wnm_timing_msr;
                struct { u8 action_code; u8 dialog_token; u8 follow_up; u8 tod[6]; u8 toa[6]; __le16 tod_err; __le16 toa_err; u8 variable[]; } __packed ftm;
                struct { u8 action_code; u8 variable[]; } __packed public_action;
            } u;
        } __packed action;
    } u;
} __packed __aligned(2);

struct ieee80211_bar {
    __le16 frame_control;
    __le16 duration;
    u8 ra[ETH_ALEN];
    u8 ta[ETH_ALEN];
    __le16 control;
    __le16 start_seq_num;
} __packed;

static inline bool ieee80211_is_mgmt(__le16 fc) { return (fc & cpu_to_le16(IEEE80211_FCTL_FTYPE)) == cpu_to_le16(IEEE80211_FTYPE_MGMT); }
static inline bool ieee80211_is_ctl(__le16 fc)  { return (fc & cpu_to_le16(IEEE80211_FCTL_FTYPE)) == cpu_to_le16(IEEE80211_FTYPE_CTL); }
static inline bool ieee80211_is_data(__le16 fc) { return (fc & cpu_to_le16(IEEE80211_FCTL_FTYPE)) == cpu_to_le16(IEEE80211_FTYPE_DATA); }
static inline bool ieee80211_is_data_qos(__le16 fc) {
    return (fc & cpu_to_le16(IEEE80211_FCTL_FTYPE | IEEE80211_STYPE_QOS_DATA)) ==
           cpu_to_le16(IEEE80211_FTYPE_DATA | IEEE80211_STYPE_QOS_DATA);
}
static inline bool ieee80211_is_data_present(__le16 fc) {
    return (fc & cpu_to_le16(IEEE80211_FCTL_FTYPE | 0x0040)) == cpu_to_le16(IEEE80211_FTYPE_DATA);
}
static inline bool ieee80211_has_a4(__le16 fc) {
    return (fc & cpu_to_le16(IEEE80211_FCTL_TODS | IEEE80211_FCTL_FROMDS)) ==
           cpu_to_le16(IEEE80211_FCTL_TODS | IEEE80211_FCTL_FROMDS);
}
static inline bool ieee80211_has_tods(__le16 fc) { return (fc & cpu_to_le16(IEEE80211_FCTL_TODS)) != 0; }
static inline bool ieee80211_has_fromds(__le16 fc) { return (fc & cpu_to_le16(IEEE80211_FCTL_FROMDS)) != 0; }
static inline bool ieee80211_has_protected(__le16 fc) { return (fc & cpu_to_le16(IEEE80211_FCTL_PROTECTED)) != 0; }
static inline bool ieee80211_has_morefrags(__le16 fc) { return (fc & cpu_to_le16(IEEE80211_FCTL_MOREFRAGS)) != 0; }
static inline bool ieee80211_has_retry(__le16 fc) { return (fc & cpu_to_le16(IEEE80211_FCTL_RETRY)) != 0; }
static inline bool ieee80211_has_pm(__le16 fc) { return (fc & cpu_to_le16(IEEE80211_FCTL_PM)) != 0; }
static inline bool ieee80211_has_order(__le16 fc) { return (fc & cpu_to_le16(IEEE80211_FCTL_ORDER)) != 0; }
static inline bool ieee80211_is_beacon(__le16 fc) { return (fc & cpu_to_le16(IEEE80211_FCTL_FTYPE | IEEE80211_FCTL_STYPE)) == cpu_to_le16(IEEE80211_FTYPE_MGMT | IEEE80211_STYPE_BEACON); }
static inline bool ieee80211_is_probe_req(__le16 fc) { return (fc & cpu_to_le16(IEEE80211_FCTL_FTYPE | IEEE80211_FCTL_STYPE)) == cpu_to_le16(IEEE80211_FTYPE_MGMT | IEEE80211_STYPE_PROBE_REQ); }
static inline bool ieee80211_is_probe_resp(__le16 fc) { return (fc & cpu_to_le16(IEEE80211_FCTL_FTYPE | IEEE80211_FCTL_STYPE)) == cpu_to_le16(IEEE80211_FTYPE_MGMT | IEEE80211_STYPE_PROBE_RESP); }
static inline bool ieee80211_is_auth(__le16 fc) { return (fc & cpu_to_le16(IEEE80211_FCTL_FTYPE | IEEE80211_FCTL_STYPE)) == cpu_to_le16(IEEE80211_FTYPE_MGMT | IEEE80211_STYPE_AUTH); }
static inline bool ieee80211_is_deauth(__le16 fc) { return (fc & cpu_to_le16(IEEE80211_FCTL_FTYPE | IEEE80211_FCTL_STYPE)) == cpu_to_le16(IEEE80211_FTYPE_MGMT | IEEE80211_STYPE_DEAUTH); }
static inline bool ieee80211_is_assoc_req(__le16 fc) { return (fc & cpu_to_le16(IEEE80211_FCTL_FTYPE | IEEE80211_FCTL_STYPE)) == cpu_to_le16(IEEE80211_FTYPE_MGMT | IEEE80211_STYPE_ASSOC_REQ); }
static inline bool ieee80211_is_assoc_resp(__le16 fc) { return (fc & cpu_to_le16(IEEE80211_FCTL_FTYPE | IEEE80211_FCTL_STYPE)) == cpu_to_le16(IEEE80211_FTYPE_MGMT | IEEE80211_STYPE_ASSOC_RESP); }
static inline bool ieee80211_is_reassoc_req(__le16 fc) { return (fc & cpu_to_le16(IEEE80211_FCTL_FTYPE | IEEE80211_FCTL_STYPE)) == cpu_to_le16(IEEE80211_FTYPE_MGMT | IEEE80211_STYPE_REASSOC_REQ); }
static inline bool ieee80211_is_reassoc_resp(__le16 fc) { return (fc & cpu_to_le16(IEEE80211_FCTL_FTYPE | IEEE80211_FCTL_STYPE)) == cpu_to_le16(IEEE80211_FTYPE_MGMT | IEEE80211_STYPE_REASSOC_RESP); }
static inline bool ieee80211_is_disassoc(__le16 fc) { return (fc & cpu_to_le16(IEEE80211_FCTL_FTYPE | IEEE80211_FCTL_STYPE)) == cpu_to_le16(IEEE80211_FTYPE_MGMT | IEEE80211_STYPE_DISASSOC); }
static inline bool ieee80211_is_action(__le16 fc) { return (fc & cpu_to_le16(IEEE80211_FCTL_FTYPE | IEEE80211_FCTL_STYPE)) == cpu_to_le16(IEEE80211_FTYPE_MGMT | IEEE80211_STYPE_ACTION); }
static inline bool ieee80211_is_nullfunc(__le16 fc) { return (fc & cpu_to_le16(IEEE80211_FCTL_FTYPE | IEEE80211_FCTL_STYPE)) == cpu_to_le16(IEEE80211_FTYPE_DATA | IEEE80211_STYPE_NULLFUNC); }
static inline bool ieee80211_is_qos_nullfunc(__le16 fc) { return (fc & cpu_to_le16(IEEE80211_FCTL_FTYPE | IEEE80211_FCTL_STYPE)) == cpu_to_le16(IEEE80211_FTYPE_DATA | IEEE80211_STYPE_QOS_NULLFUNC); }
static inline bool ieee80211_is_any_nullfunc(__le16 fc) { return ieee80211_is_nullfunc(fc) || ieee80211_is_qos_nullfunc(fc); }
static inline bool ieee80211_is_back_req(__le16 fc) { return (fc & cpu_to_le16(IEEE80211_FCTL_FTYPE | IEEE80211_FCTL_STYPE)) == cpu_to_le16(IEEE80211_FTYPE_CTL | IEEE80211_STYPE_BACK_REQ); }
static inline bool ieee80211_is_back(__le16 fc) { return (fc & cpu_to_le16(IEEE80211_FCTL_FTYPE | IEEE80211_FCTL_STYPE)) == cpu_to_le16(IEEE80211_FTYPE_CTL | IEEE80211_STYPE_BACK); }
static inline bool ieee80211_is_pspoll(__le16 fc) { return (fc & cpu_to_le16(IEEE80211_FCTL_FTYPE | IEEE80211_FCTL_STYPE)) == cpu_to_le16(IEEE80211_FTYPE_CTL | IEEE80211_STYPE_PSPOLL); }

static inline unsigned int ieee80211_hdrlen(__le16 fc) {
    unsigned int hdrlen = 24;
    if (ieee80211_is_data(fc)) {
        if (ieee80211_has_a4(fc)) hdrlen = 30;
        if (ieee80211_is_data_qos(fc)) {
            hdrlen += 2;
            if (ieee80211_has_order(fc)) hdrlen += 4;
        }
        return hdrlen;
    }
    if (ieee80211_is_mgmt(fc)) {
        if (ieee80211_has_order(fc)) hdrlen += 4;
        return hdrlen;
    }
    if (ieee80211_is_ctl(fc)) {
        if ((fc & cpu_to_le16(0x00F0)) == cpu_to_le16(IEEE80211_STYPE_CTS) ||
            (fc & cpu_to_le16(0x00F0)) == cpu_to_le16(IEEE80211_STYPE_ACK))
            return 10;
        return 16;
    }
    return 24;
}

static inline u8 *ieee80211_get_qos_ctl(struct ieee80211_hdr *hdr) {
    if (ieee80211_has_a4(hdr->frame_control))
        return (u8 *)hdr + 30;
    else
        return (u8 *)hdr + 24;
}

static inline u8 ieee80211_get_tid(struct ieee80211_hdr *hdr) {
    return *ieee80211_get_qos_ctl(hdr) & IEEE80211_QOS_CTL_TID_MASK;
}

static inline u8 *ieee80211_get_DA(struct ieee80211_hdr *hdr) {
    if (ieee80211_has_tods(hdr->frame_control))
        return hdr->addr3;
    return hdr->addr1;
}

static inline u8 *ieee80211_get_SA(struct ieee80211_hdr *hdr) {
    if (ieee80211_has_a4(hdr->frame_control))
        return hdr->addr4;
    if (ieee80211_has_fromds(hdr->frame_control))
        return hdr->addr3;
    return hdr->addr2;
}

static inline u16 ieee80211_sn_inc(u16 sn) { return (sn + 1) & 0xfff; }
static inline u16 ieee80211_sn_add(u16 sn, u16 val) { return (sn + val) & 0xfff; }
static inline u16 ieee80211_sn_sub(u16 sn1, u16 sn2) { return (sn1 - sn2) & 0xfff; }
static inline bool ieee80211_sn_less(u16 sn1, u16 sn2) { return ieee80211_sn_sub(sn1, sn2) & 0x800; }
static inline u16 ieee80211_seq_to_sn(__le16 seq) { return (le16_to_cpu(seq) & IEEE80211_SCTL_SEQ) >> 4; }
#define IEEE80211_SEQ_TO_SN(seq) (((seq) & IEEE80211_SCTL_SEQ) >> 4)
static inline __le16 ieee80211_sn_to_seq(u16 sn) { return cpu_to_le16(sn << 4); }
static inline bool ieee80211_is_first_frag(__le16 seq_ctrl) { return (seq_ctrl & cpu_to_le16(IEEE80211_SCTL_FRAG)) == 0; }
static inline bool ieee80211_is_frag(struct ieee80211_hdr *hdr) {
    return ieee80211_has_morefrags(hdr->frame_control) || (hdr->seq_ctrl & cpu_to_le16(IEEE80211_SCTL_FRAG));
}

#define IEEE80211_HT_CAP_LDPC_CODING        0x0001
#define IEEE80211_HT_CAP_SUP_WIDTH_20_40    0x0002
#define IEEE80211_HT_CAP_SM_PS              0x000c
#define IEEE80211_HT_CAP_SM_PS_SHIFT        2
#define IEEE80211_HT_CAP_GRN_FLD            0x0010
#define IEEE80211_HT_CAP_SGI_20             0x0020
#define IEEE80211_HT_CAP_SGI_40             0x0040
#define IEEE80211_HT_CAP_TX_STBC            0x0080
#define IEEE80211_HT_CAP_RX_STBC            0x0300
#define IEEE80211_HT_CAP_RX_STBC_SHIFT      8
#define IEEE80211_HT_CAP_MAX_AMSDU          0x0800
#define IEEE80211_HT_CAP_DSSSCCK40          0x1000
#define IEEE80211_HT_MAX_AMPDU_64K          3
#define IEEE80211_HT_MPDU_DENSITY_4         5
#define IEEE80211_HT_MPDU_DENSITY_8         6
#define IEEE80211_HT_MPDU_DENSITY_16        7
#define IEEE80211_HT_MCS_RX_HIGHEST_MASK    0x3ff
#define IEEE80211_HT_MCS_TX_DEFINED         0x01
#define IEEE80211_HT_MCS_TX_RX_DIFF         0x02
#define IEEE80211_HT_MCS_TX_MAX_STREAMS_SHIFT 2
#define IEEE80211_HT_MCS_TX_MAX_STREAMS_MASK  0x0c
#define IEEE80211_HT_MCS_TX_UNEQUAL_MODULATION 0x10
#define IEEE80211_MLD_MAX_NUM_LINKS         15

#define IEEE80211_VHT_CAP_MAX_MPDU_LENGTH_3895      0x00000000
#define IEEE80211_VHT_CAP_MAX_MPDU_LENGTH_7991      0x00000001
#define IEEE80211_VHT_CAP_MAX_MPDU_LENGTH_11454     0x00000002
#define IEEE80211_VHT_CAP_MAX_MPDU_MASK             0x00000003
#define IEEE80211_VHT_CAP_SUPP_CHAN_WIDTH_160MHZ    0x00000004
#define IEEE80211_VHT_CAP_SUPP_CHAN_WIDTH_160_80PLUS80MHZ 0x00000008
#define IEEE80211_VHT_CAP_SUPP_CHAN_WIDTH_MASK      0x0000000c
#define IEEE80211_VHT_CAP_RXLDPC                    0x00000010
#define IEEE80211_VHT_CAP_SHORT_GI_80               0x00000020
#define IEEE80211_VHT_CAP_SHORT_GI_160              0x00000040
#define IEEE80211_VHT_CAP_TXSTBC                    0x00000080
#define IEEE80211_VHT_CAP_RXSTBC_1                  0x00000100
#define IEEE80211_VHT_CAP_RXSTBC_2                  0x00000200
#define IEEE80211_VHT_CAP_RXSTBC_3                  0x00000300
#define IEEE80211_VHT_CAP_RXSTBC_4                  0x00000400
#define IEEE80211_VHT_CAP_RXSTBC_MASK               0x00000700
#define IEEE80211_VHT_CAP_SU_BEAMFORMER_CAPABLE     0x00000800
#define IEEE80211_VHT_CAP_SU_BEAMFORMEE_CAPABLE     0x00001000
#define IEEE80211_VHT_CAP_BEAMFORMEE_STS_SHIFT      13
#define IEEE80211_VHT_CAP_BEAMFORMEE_STS_MASK       (7 << 13)
#define IEEE80211_VHT_CAP_SOUNDING_DIMENSIONS_SHIFT 16
#define IEEE80211_VHT_CAP_SOUNDING_DIMENSIONS_MASK  (7 << 16)
#define IEEE80211_VHT_CAP_MU_BEAMFORMER_CAPABLE     0x00080000
#define IEEE80211_VHT_CAP_MU_BEAMFORMEE_CAPABLE     0x00100000
#define IEEE80211_VHT_CAP_VHT_TXOP_PS               0x00200000
#define IEEE80211_VHT_CAP_HTC_VHT                   0x00400000
#define IEEE80211_VHT_CAP_MAX_A_MPDU_LENGTH_EXPONENT_SHIFT 23
#define IEEE80211_VHT_CAP_MAX_A_MPDU_LENGTH_EXPONENT_MASK  (7 << 23)
#define IEEE80211_VHT_CAP_VHT_LINK_ADAPTATION_VHT_UNSOL_MFB 0x08000000
#define IEEE80211_VHT_CAP_VHT_LINK_ADAPTATION_VHT_MRQ_MFB   0x0c000000
#define IEEE80211_VHT_CAP_RX_ANTENNA_PATTERN        0x10000000
#define IEEE80211_VHT_CAP_TX_ANTENNA_PATTERN        0x20000000
#define IEEE80211_VHT_CAP_EXT_NSS_BW_SHIFT          30
#define IEEE80211_VHT_CAP_EXT_NSS_BW_MASK           0xc0000000
#define IEEE80211_VHT_MAX_AMPDU_1024K               7
#define IEEE80211_VHT_MCS_SUPPORT_0_7               0
#define IEEE80211_VHT_MCS_SUPPORT_0_8               1
#define IEEE80211_VHT_MCS_SUPPORT_0_9               2
#define IEEE80211_VHT_MCS_NOT_SUPPORTED             3
#define IEEE80211_VHT_EXT_NSS_BW_CAPABLE            (1 << 13)
#define IEEE80211_HE_MCS_SUPPORT_0_7                0
#define IEEE80211_HE_MCS_SUPPORT_0_9                1
#define IEEE80211_HE_MCS_SUPPORT_0_11               2
#define IEEE80211_HE_MCS_NOT_SUPPORTED              3

#define IEEE80211_HE_MAC_CAP0_HTC_HE                0x01
#define IEEE80211_HE_MAC_CAP1_TF_MAC_PAD_DUR_16US   0x08
#define IEEE80211_HE_MAC_CAP1_MULTI_TID_AGG_RX_QOS_8 0x70
#define IEEE80211_HE_MAC_CAP1_LINK_ADAPTATION       0x80
#define IEEE80211_HE_MAC_CAP2_LINK_ADAPTATION       0x01
#define IEEE80211_HE_MAC_CAP2_BSR                   0x02
#define IEEE80211_HE_MAC_CAP2_32BIT_BA_BITMAP       0x04
#define IEEE80211_HE_MAC_CAP3_OMI_CONTROL           0x02
#define IEEE80211_HE_MAC_CAP3_RX_CTRL_FRAME_TO_MULTIBSS 0x10
#define IEEE80211_HE_MAC_CAP3_MAX_AMPDU_LEN_EXP_EXT_0 0x00
#define IEEE80211_HE_MAC_CAP3_MAX_AMPDU_LEN_EXP_EXT_1 0x08
#define IEEE80211_HE_MAC_CAP3_MAX_AMPDU_LEN_EXP_EXT_2 0x10
#define IEEE80211_HE_MAC_CAP3_MAX_AMPDU_LEN_EXP_EXT_3 0x18
#define IEEE80211_HE_MAC_CAP3_MAX_AMPDU_LEN_EXP_MASK  0x18
#define IEEE80211_HE_MAC_CAP4_BQR                   0x01
#define IEEE80211_HE_MAC_CAP4_AMSDU_IN_AMPDU        0x04
#define IEEE80211_HE_MAC_CAP4_MULTI_TID_AGG_TX_QOS_B39 0x80
#define IEEE80211_HE_MAC_CAP5_MULTI_TID_AGG_TX_QOS_B40 0x01
#define IEEE80211_HE_MAC_CAP5_MULTI_TID_AGG_TX_QOS_B41 0x02
#define IEEE80211_HE_MAC_CAP5_UL_2x996_TONE_RU      0x04
#define IEEE80211_HE_MAC_CAP5_HE_DYNAMIC_SM_PS      0x10
#define IEEE80211_HE_MAC_CAP5_HT_VHT_TRIG_FRAME_RX  0x80

#define IEEE80211_HE_PHY_CAP1_PREAMBLE_PUNC_RX_MASK 0x0f
#define IEEE80211_HE_PHY_CAP1_DEVICE_CLASS_A        0x10
#define IEEE80211_HE_PHY_CAP1_LDPC_CODING_IN_PAYLOAD 0x20
#define IEEE80211_HE_PHY_CAP2_NDP_4x_LTF_AND_3_2US  0x02
#define IEEE80211_HE_PHY_CAP2_STBC_TX_UNDER_80MHZ   0x04
#define IEEE80211_HE_PHY_CAP2_STBC_RX_UNDER_80MHZ   0x08
#define IEEE80211_HE_PHY_CAP3_DCM_MAX_CONST_TX_BPSK 0x01
#define IEEE80211_HE_PHY_CAP3_DCM_MAX_TX_NSS_1      0x00
#define IEEE80211_HE_PHY_CAP3_DCM_MAX_CONST_RX_BPSK 0x08
#define IEEE80211_HE_PHY_CAP3_DCM_MAX_RX_NSS_1      0x00
#define IEEE80211_HE_PHY_CAP4_SU_BEAMFORMEE         0x08
#define IEEE80211_HE_PHY_CAP4_BEAMFORMEE_MAX_STS_UNDER_80MHZ_8 0x60
#define IEEE80211_HE_PHY_CAP4_BEAMFORMEE_MAX_STS_ABOVE_80MHZ_8 0x0c
#define IEEE80211_HE_PHY_CAP6_TRIG_SU_BEAMFORMING_FB 0x04
#define IEEE80211_HE_PHY_CAP6_TRIG_MU_BEAMFORMING_PARTIAL_BW_FB 0x08
#define IEEE80211_HE_PHY_CAP6_PPE_THRESHOLD_PRESENT 0x80
#define IEEE80211_HE_PHY_CAP7_POWER_BOOST_FACTOR_SUPP 0x01
#define IEEE80211_HE_PHY_CAP7_HE_SU_MU_PPDU_4XLTF_AND_08_US_GI 0x04
#define IEEE80211_HE_PHY_CAP8_HE_ER_SU_PPDU_4XLTF_AND_08_US_GI 0x01
#define IEEE80211_HE_PHY_CAP8_20MHZ_IN_40MHZ_HE_PPDU_IN_2G 0x02
#define IEEE80211_HE_PHY_CAP8_20MHZ_IN_160MHZ_HE_PPDU 0x04
#define IEEE80211_HE_PHY_CAP8_80MHZ_IN_160MHZ_HE_PPDU 0x08
#define IEEE80211_HE_PHY_CAP8_DCM_MAX_RU_242        0x00
#define IEEE80211_HE_PHY_CAP9_RX_FULL_BW_SU_USING_MU_WITH_COMP_SIGB 0x02
#define IEEE80211_HE_PHY_CAP9_RX_FULL_BW_SU_USING_MU_WITH_NON_COMP_SIGB 0x04
#define IEEE80211_HE_PHY_CAP9_NOMINAL_PKT_PADDING_POS 6
#define IEEE80211_HE_PHY_CAP9_NOMINAL_PKT_PADDING_0US 0
#define IEEE80211_HE_PHY_CAP9_NOMINAL_PKT_PADDING_8US 1
#define IEEE80211_HE_PHY_CAP9_NOMINAL_PKT_PADDING_16US 2
#define IEEE80211_HE_PHY_CAP9_NOMINAL_PKT_PADDING_RESERVED 3
#define IEEE80211_HE_PHY_CAP9_NOMINAL_PKT_PADDING_MASK 0xc0
#define IEEE80211_HE_PHY_CAP10_HE_MU_M1RU_MAX_LTF   0x01

#define IEEE80211_EHT_MAC_CAP0_EPCS_PRIO_ACCESS     0x01
#define IEEE80211_EHT_MAC_CAP0_OM_CONTROL           0x02
#define IEEE80211_EHT_MAC_CAP0_TRIG_TXOP_SHARING_MODE1 0x04
#define IEEE80211_EHT_MAC_CAP0_TRIG_TXOP_SHARING_MODE2 0x08
#define IEEE80211_EHT_MAC_CAP0_MAX_MPDU_LEN_MASK    0xc0
#define IEEE80211_EHT_MAC_CAP0_MAX_MPDU_LEN_11454   0x80

#define IEEE80211_HE_PHY_CAP0_CHANNEL_WIDTH_SET_40MHZ_IN_2G         0x02
#define IEEE80211_HE_PHY_CAP0_CHANNEL_WIDTH_SET_40MHZ_80MHZ_IN_5G   0x04
#define IEEE80211_HE_PHY_CAP0_CHANNEL_WIDTH_SET_160MHZ_IN_5G        0x08
#define IEEE80211_HE_PHY_CAP0_CHANNEL_WIDTH_SET_80PLUS80_MHZ_IN_5G  0x10

#define IEEE80211_EHT_PHY_CAP0_320MHZ_IN_6GHZ       0x01
#define IEEE80211_EHT_PHY_CAP0_242_TONE_RU_GT20MHZ  0x02
#define IEEE80211_EHT_PHY_CAP0_NDP_4_EHT_LFT_32_GI  0x04
#define IEEE80211_EHT_PHY_CAP0_PARTIAL_BW_UL_MU_MIMO 0x08
#define IEEE80211_EHT_PHY_CAP0_SU_BEAMFORMEE        0x20
#define IEEE80211_EHT_PHY_CAP0_BEAMFORMEE_SS_80MHZ_MASK 0xc0
#define IEEE80211_EHT_PHY_CAP1_BEAMFORMEE_SS_80MHZ_MASK 0x01
#define IEEE80211_EHT_PHY_CAP1_BEAMFORMEE_SS_160MHZ_MASK 0x0e
#define IEEE80211_EHT_PHY_CAP1_BEAMFORMEE_SS_320MHZ_MASK 0xf0
#define IEEE80211_EHT_PHY_CAP3_NG_16_SU_FEEDBACK    0x01
#define IEEE80211_EHT_PHY_CAP3_NG_16_MU_FEEDBACK    0x02
#define IEEE80211_EHT_PHY_CAP3_CODEBOOK_4_2_SU_FDBK 0x04
#define IEEE80211_EHT_PHY_CAP3_CODEBOOK_7_5_MU_FDBK 0x08
#define IEEE80211_EHT_PHY_CAP3_TRIG_SU_BF_FDBK      0x10
#define IEEE80211_EHT_PHY_CAP3_TRIG_MU_BF_PART_BW_FDBK 0x20
#define IEEE80211_EHT_PHY_CAP3_TRIG_CQI_FDBK        0x40
#define IEEE80211_EHT_PHY_CAP4_PART_BW_DL_MU_MIMO   0x01
#define IEEE80211_EHT_PHY_CAP4_POWER_BOOST_FACT_SUPP 0x04
#define IEEE80211_EHT_PHY_CAP4_EHT_MU_PPDU_4_EHT_LTF_08_GI 0x08
#define IEEE80211_EHT_PHY_CAP5_NON_TRIG_CQI_FEEDBACK 0x01
#define IEEE80211_EHT_PHY_CAP5_TX_LESS_242_TONE_RU_SUPP 0x02
#define IEEE80211_EHT_PHY_CAP5_RX_LESS_242_TONE_RU_SUPP 0x04
#define IEEE80211_EHT_PHY_CAP5_PPE_THRESHOLD_PRESENT 0x08
#define IEEE80211_EHT_PHY_CAP6_MCS15_SUPP_MASK      0x0f
#define IEEE80211_EHT_PHY_CAP6_EHT_DUP_6GHZ_SUPP    0x10
#define IEEE80211_EHT_PHY_CAP8_RX_1024QAM_WIDER_BW_DL_OFDMA 0x40
#define IEEE80211_EHT_PHY_CAP8_RX_4096QAM_WIDER_BW_DL_OFDMA 0x80

#define IEEE80211_HE_6GHZ_CAP_MIN_MPDU_START    0x0007
#define IEEE80211_HE_6GHZ_CAP_MAX_AMPDU_LEN_EXP 0x0038
#define IEEE80211_HE_6GHZ_CAP_MAX_MPDU_LEN      0x00c0
#define IEEE80211_HE_6GHZ_CAP_SM_PS             0x0600
#define IEEE80211_HE_6GHZ_CAP_RD_RESPONDER      0x0800
#define IEEE80211_HE_6GHZ_CAP_RX_ANTPAT_CONS    0x1000
#define IEEE80211_HE_6GHZ_CAP_TX_ANTPAT_CONS    0x2000

enum ieee80211_frame_release_type {
    IEEE80211_FRAME_RELEASE_PSPOLL = 0,
    IEEE80211_FRAME_RELEASE_UAPSD  = 1,
};

struct ieee80211_p2p_noa_desc {
    u8 count;
    __le32 duration;
    __le32 interval;
    __le32 start_time;
} __packed;

#ifndef IEEE80211_HE_PHY_CAP5_BEAMFORMEE_NUM_SND_DIM_UNDER_80MHZ_1
#define IEEE80211_HE_PHY_CAP5_BEAMFORMEE_NUM_SND_DIM_UNDER_80MHZ_1 0x00
#define IEEE80211_HE_PHY_CAP5_BEAMFORMEE_NUM_SND_DIM_UNDER_80MHZ_2 0x01
#define IEEE80211_HE_PHY_CAP5_BEAMFORMEE_NUM_SND_DIM_UNDER_80MHZ_3 0x02
#define IEEE80211_HE_PHY_CAP5_BEAMFORMEE_NUM_SND_DIM_UNDER_80MHZ_4 0x03
#define IEEE80211_HE_PHY_CAP5_BEAMFORMEE_NUM_SND_DIM_UNDER_80MHZ_MASK 0x03
#define IEEE80211_HE_PHY_CAP5_BEAMFORMEE_NUM_SND_DIM_ABOVE_80MHZ_1 0x00
#define IEEE80211_HE_PHY_CAP5_BEAMFORMEE_NUM_SND_DIM_ABOVE_80MHZ_2 0x04
#define IEEE80211_HE_PHY_CAP5_BEAMFORMEE_NUM_SND_DIM_ABOVE_80MHZ_3 0x08
#define IEEE80211_HE_PHY_CAP5_BEAMFORMEE_NUM_SND_DIM_ABOVE_80MHZ_4 0x0c
#define IEEE80211_HE_PHY_CAP5_BEAMFORMEE_NUM_SND_DIM_ABOVE_80MHZ_MASK 0x0c
#endif

#ifndef IEEE80211_TKIP_ICV_LEN
#define IEEE80211_TKIP_ICV_LEN 4
#endif
#ifndef IEEE80211_CCMP_MIC_LEN
#define IEEE80211_CCMP_MIC_LEN 8
#endif
#ifndef IEEE80211_CCMP_256_MIC_LEN
#define IEEE80211_CCMP_256_MIC_LEN 16
#endif
#ifndef IEEE80211_GCMP_MIC_LEN
#define IEEE80211_GCMP_MIC_LEN 16
#endif

#ifndef IEEE80211_HE_PHY_CAP7_MAX_NC_MASK
#define IEEE80211_HE_PHY_CAP7_MAX_NC_1 0x00
#define IEEE80211_HE_PHY_CAP7_MAX_NC_2 0x08
#define IEEE80211_HE_PHY_CAP7_MAX_NC_MASK 0x38
#endif
#ifndef IEEE80211_HE_PHY_CAP1_MIDAMBLE_RX_TX_MAX_NSTS
#define IEEE80211_HE_PHY_CAP1_MIDAMBLE_RX_TX_MAX_NSTS 0x80
#endif
#ifndef IEEE80211_HE_PHY_CAP2_MIDAMBLE_RX_TX_MAX_NSTS
#define IEEE80211_HE_PHY_CAP2_MIDAMBLE_RX_TX_MAX_NSTS 0x01
#endif
#ifndef IEEE80211_HE_PHY_CAP2_UL_MU_FULL_MU_MIMO
#define IEEE80211_HE_PHY_CAP2_UL_MU_FULL_MU_MIMO 0x40
#endif
#ifndef IEEE80211_HE_PHY_CAP9_TX_1024_QAM_LESS_THAN_242_TONE_RU
#define IEEE80211_HE_PHY_CAP9_TX_1024_QAM_LESS_THAN_242_TONE_RU 0x04
#define IEEE80211_HE_PHY_CAP9_RX_1024_QAM_LESS_THAN_242_TONE_RU 0x08
#endif
#ifndef IEEE80211_EHT_PHY_CAP5_SUPP_EXTRA_EHT_LTF
#define IEEE80211_EHT_PHY_CAP5_SUPP_EXTRA_EHT_LTF 0x10
#endif
#ifndef IEEE80211_HE_MAC_CAP2_BCAST_TWT
#define IEEE80211_HE_MAC_CAP2_BCAST_TWT 0x04
#endif
#ifndef IEEE80211_HE_PHY_CAP2_STBC_RX_UNDER_80MHZ
#define IEEE80211_HE_PHY_CAP2_STBC_RX_UNDER_80MHZ 0x10
#endif
#ifndef IEEE80211_HE_PHY_CAP7_STBC_RX_ABOVE_80MHZ
#define IEEE80211_HE_PHY_CAP7_STBC_RX_ABOVE_80MHZ 0x02
#endif

#define ieee80211_is_timing_measurement(skb) ((void)(skb), false)
#define ieee80211_is_ftm(skb) ((void)(skb), false)

#define IEEE80211_HT_OP_MODE_PROTECTION            0x0003
#define IEEE80211_HT_OP_MODE_PROTECTION_NONE       0
#define IEEE80211_HT_OP_MODE_PROTECTION_NONMEMBER  1
#define IEEE80211_HT_OP_MODE_PROTECTION_20MHZ      2
#define IEEE80211_HT_OP_MODE_PROTECTION_NONHT_MIXED 3
#define IEEE80211_EML_CAP_TRANSITION_TIMEOUT       0x000f

struct ieee80211_p2p_noa_attr {
    u8 index;
    u8 oppps_ctwindow;
    struct ieee80211_p2p_noa_desc desc[4];
} __packed;

#ifndef WLAN_KEY_LEN_WEP40
#define WLAN_KEY_LEN_WEP40    5
#define WLAN_KEY_LEN_WEP104   13
#define WLAN_KEY_LEN_TKIP     32
#define WLAN_KEY_LEN_CCMP     16
#define WLAN_KEY_LEN_CCMP_256 32
#define WLAN_KEY_LEN_GCMP     16
#define WLAN_KEY_LEN_GCMP_256 32
#endif

#define WLAN_EXT_CAPA1_EXT_CHANNEL_SWITCHING BIT(2)
#define WLAN_EXT_CAPA3_MULTI_BSSID_SUPPORT   BIT(6)
#define WLAN_EXT_CAPA8_OPMODE_NOTIF          BIT(6)
#define WLAN_EXT_CAPA8_MAX_MSDU_IN_AMSDU_LSB BIT(7)
#define WLAN_EXT_CAPA9_MAX_MSDU_IN_AMSDU_MSB BIT(0)
#define WLAN_EXT_CAPA10_TWT_REQUESTER_SUPPORT BIT(5)
#define WLAN_EXT_CAPA10_TWT_RESPONDER_SUPPORT BIT(6)
#define WLAN_EXT_CAPA3_TIMING_MEASUREMENT_SUPPORT BIT(6)
#define WLAN_EXT_CAPA10_OBSS_NARROW_BW_RU_TOLERANCE_SUPPORT BIT(7)
#define WLAN_EXT_CAPA11_EMA_SUPPORT BIT(3)
#define IEEE80211_P2P_OPPPS_CTWINDOW_MASK    0x7f
#define IEEE80211_P2P_OPPPS_ENABLE_BIT       0x80
#define IEEE80211_EML_CAP_TRANSITION_TIMEOUT_128TU 0x0007
#define IEEE80211_HE_MAC_CAP2_ACK_EN         0x08

#define IEEE80211_EML_CAP_EMLSR_SUPP                  0x0001
#define IEEE80211_EML_CAP_EMLSR_PADDING_DELAY_32US    1
#define IEEE80211_EML_CAP_EMLSR_PADDING_DELAY         0x000e
#define IEEE80211_EML_CAP_EMLSR_TRANSITION_DELAY_64US 2
#define IEEE80211_EML_CAP_EMLSR_TRANSITION_DELAY      0x0070
#define IEEE80211_EML_CAP_EMLMR_SUPP                  0x0080
#define IEEE80211_MLD_CAP_OP_MAX_SIMUL_LINKS_MASK     0x000f
#define IEEE80211_MLD_CAP_OP_TID_TO_LINK_MAP_NEG_SUPP 0x0060

#define WLAN_EID_MEASURE_REPORT 39

struct ieee80211_radiotap_tlv {
    __le16 type;
    __le16 len;
    u8 data[];
} __packed;

#define IEEE80211_EHT_MAC_CAP1_MAX_AMPDU_LEN_MASK 0x01
#define WLAN_REASON_TDLS_TEARDOWN_UNSPECIFIED     26
#define IEEE80211_RADIOTAP_VENDOR_NAMESPACE       30

struct ieee80211_radiotap_vendor_content {
    u8 oui[3];
    u8 oui_subtype;
    u16 skip_length;
    u8 vendor_type;
    u8 data[];
} __packed;

#define IEEE80211_WMM_IE_STA_QOSINFO_AC_VO 1
#define IEEE80211_WMM_IE_STA_QOSINFO_AC_VI 2
#define IEEE80211_WMM_IE_STA_QOSINFO_AC_BK 4
#define IEEE80211_WMM_IE_STA_QOSINFO_AC_BE 8

#define IEEE80211_HE_PHY_CAP3_DCM_MAX_CONST_TX_MASK 0x03
#define IEEE80211_HE_PHY_CAP3_DCM_MAX_CONST_RX_MASK 0x18

#define WLAN_TDLS_CHANNEL_SWITCH_REQUEST  10
#define WLAN_TDLS_CHANNEL_SWITCH_RESPONSE 11

static inline unsigned long ieee80211_tu_to_usec(unsigned long tu) { return tu * 1024UL; }
#define TU_TO_JIFFIES(x) usecs_to_jiffies((x) * 1024UL)
#define WLAN_EID_CHANNEL_SWITCH 37
#define IEEE80211_GMAC_PN_LEN 6
#define IEEE80211_RADIOTAP_ZERO_LEN_PSDU_SOUNDING     0x00
#define IEEE80211_RADIOTAP_ZERO_LEN_PSDU_NOT_CAPTURED 0x01
#define IEEE80211_RADIOTAP_ZERO_LEN_PSDU_VENDOR       0x02
#define WLAN_MEMBERSHIP_LEN                           8
#define WLAN_USER_POSITION_LEN                        16

enum ieee80211_vht_chanwidth {
    IEEE80211_VHT_CHANWIDTH_USE_HT = 0,
    IEEE80211_VHT_CHANWIDTH_80MHZ = 1,
    IEEE80211_VHT_CHANWIDTH_160MHZ = 2,
    IEEE80211_VHT_CHANWIDTH_80P80MHZ = 3,
};

#define IEEE80211_RADIOTAP_VHT_KNOWN_STBC               0x01
#define IEEE80211_RADIOTAP_VHT_KNOWN_BEAMFORMED         0x20
#define IEEE80211_RADIOTAP_MCS_HAVE_FEC                 0x10
#define IEEE80211_RADIOTAP_MCS_HAVE_STBC                0x20
#define IEEE80211_RADIOTAP_TIMESTAMP_UNIT_US            0x01
#define IEEE80211_RADIOTAP_TIMESTAMP_SPOS_PLCP_SIG_ACQ  0x10
#define TU_TO_EXP_TIME(x) (jiffies + TU_TO_JIFFIES(x))
#define IEEE80211_WMM_IE_STA_QOSINFO_SP_ALL  0x00
#define IEEE80211_WMM_IE_STA_QOSINFO_SP_MASK 0x03
#define WLAN_OUI_MICROSOFT                   0x0050f2
#define WLAN_OUI_TYPE_MICROSOFT_TPC          8
#define IEEE80211_EHT_MCS_NSS_RX             0x0f
#define IEEE80211_EHT_MCS_NSS_TX             0xf0
#define IEEE80211_HE_PHY_CAP0_CHANNEL_WIDTH_SET_MASK_ALL 0xfe
#define IEEE80211_MAX_MPDU_LEN_VHT_3895      0
#define IEEE80211_MAX_MPDU_LEN_VHT_7991      1
#define IEEE80211_MAX_MPDU_LEN_VHT_11454     2
#define IEEE80211_MAX_MPDU_LEN_HT_BA         4095
#define IEEE80211_MAX_MPDU_LEN_HT_3839       3839
#define IEEE80211_MAX_MPDU_LEN_HT_7935       7935
#define IEEE80211_EHT_MAC_CAP0_MAX_MPDU_LEN_3895 0x00
#define IEEE80211_EHT_MAC_CAP0_MAX_MPDU_LEN_7991 0x40

struct ieee80211_radiotap_he_mu {
    __le16 flags1;
    __le16 flags2;
    u8 ru_ch1[4];
    u8 ru_ch2[4];
} __packed;

#define IEEE80211_RADIOTAP_HE_MU_FLAGS1_SIG_B_MCS_KNOWN      0x0001
#define IEEE80211_RADIOTAP_HE_MU_FLAGS1_SIG_B_DCM            0x0002
#define IEEE80211_RADIOTAP_HE_MU_FLAGS1_SIG_B_DCM_KNOWN      0x0004
#define IEEE80211_RADIOTAP_HE_MU_FLAGS1_SIG_B_MCS            0x00f0
#define IEEE80211_RADIOTAP_HE_MU_FLAGS1_CH1_RU_KNOWN         0x0100
#define IEEE80211_RADIOTAP_HE_MU_FLAGS1_CH2_RU_KNOWN         0x0200
#define IEEE80211_RADIOTAP_HE_MU_FLAGS1_CH1_CTR_26T_RU_KNOWN 0x1000
#define IEEE80211_RADIOTAP_HE_MU_FLAGS1_CH1_CTR_26T_RU       0x2000
#define IEEE80211_RADIOTAP_HE_MU_FLAGS1_CH2_CTR_26T_RU_KNOWN 0x4000
#define IEEE80211_RADIOTAP_HE_MU_FLAGS1_SIG_B_COMP_KNOWN     0x0008
#define IEEE80211_RADIOTAP_HE_MU_FLAGS1_SIG_B_SYMS_USERS_KNOWN 0x0010
#define IEEE80211_RADIOTAP_HE_MU_FLAGS1_DECODING_MASK        0x000f
#define IEEE80211_RADIOTAP_HE_MU_FLAGS2_BW_FROM_SIG_A_BW_KNOWN 0x0004
#define IEEE80211_RADIOTAP_HE_MU_FLAGS2_BW_FROM_SIG_A_BW     0x0018
#define IEEE80211_RADIOTAP_HE_MU_FLAGS2_PUNC_FROM_SIG_A_BW_KNOWN 0x0020
#define IEEE80211_RADIOTAP_HE_MU_FLAGS2_PUNC_FROM_SIG_A_BW   0x00c0
#define IEEE80211_RADIOTAP_HE_MU_FLAGS2_SIG_B_COMP           0x0100
#define IEEE80211_RADIOTAP_HE_MU_FLAGS2_SIG_B_SYMS_USERS     0x1e00
#define IEEE80211_RADIOTAP_HE_MU_FLAGS2_CH2_CTR_26T_RU       0x0001
#define IEEE80211_RADIOTAP_HE_MU_FLAGS2_BW_FROM_SIG_A_BW_20MHZ  0
#define IEEE80211_RADIOTAP_HE_MU_FLAGS2_BW_FROM_SIG_A_BW_40MHZ  1
#define IEEE80211_RADIOTAP_HE_MU_FLAGS2_BW_FROM_SIG_A_BW_80MHZ  2
#define IEEE80211_RADIOTAP_HE_MU_FLAGS2_BW_FROM_SIG_A_BW_160MHZ 3

struct ieee80211_radiotap_he {
    __le16 data1, data2, data3, data4, data5, data6;
} __packed;

#define IEEE80211_RADIOTAP_HE_DATA1_FORMAT_MASK        0x0003
#define IEEE80211_RADIOTAP_HE_DATA1_FORMAT_SU          0x0000
#define IEEE80211_RADIOTAP_HE_DATA1_FORMAT_EXT_SU      0x0001
#define IEEE80211_RADIOTAP_HE_DATA1_FORMAT_MU          0x0002
#define IEEE80211_RADIOTAP_HE_DATA1_FORMAT_TRIG        0x0003
#define IEEE80211_RADIOTAP_HE_DATA1_BSS_COLOR_KNOWN    0x0004
#define IEEE80211_RADIOTAP_HE_DATA1_BEAM_CHANGE_KNOWN  0x0008
#define IEEE80211_RADIOTAP_HE_DATA1_UL_DL_KNOWN        0x0010
#define IEEE80211_RADIOTAP_HE_DATA1_DATA_MCS_KNOWN     0x0020
#define IEEE80211_RADIOTAP_HE_DATA1_DATA_DCM_KNOWN     0x0040
#define IEEE80211_RADIOTAP_HE_DATA1_CODING_KNOWN       0x0080
#define IEEE80211_RADIOTAP_HE_DATA1_LDPC_XSYMSEG_KNOWN 0x0100
#define IEEE80211_RADIOTAP_HE_DATA1_STBC_KNOWN         0x0200
#define IEEE80211_RADIOTAP_HE_DATA1_SPTL_REUSE_KNOWN   0x0400
#define IEEE80211_RADIOTAP_HE_DATA1_SPTL_REUSE2_KNOWN  0x0800
#define IEEE80211_RADIOTAP_HE_DATA1_SPTL_REUSE3_KNOWN  0x1000
#define IEEE80211_RADIOTAP_HE_DATA1_SPTL_REUSE4_KNOWN  0x2000
#define IEEE80211_RADIOTAP_HE_DATA1_BW_RU_ALLOC_KNOWN  0x4000
#define IEEE80211_RADIOTAP_HE_DATA1_DOPPLER_KNOWN      0x8000
#define IEEE80211_RADIOTAP_HE_DATA2_PRISEC_80_KNOWN    0x0001
#define IEEE80211_RADIOTAP_HE_DATA2_GI_KNOWN           0x0002
#define IEEE80211_RADIOTAP_HE_DATA2_NUM_LTF_SYMS_KNOWN 0x0004
#define IEEE80211_RADIOTAP_HE_DATA2_PRE_FEC_PAD_KNOWN  0x0008
#define IEEE80211_RADIOTAP_HE_DATA2_TXBF_KNOWN         0x0010
#define IEEE80211_RADIOTAP_HE_DATA2_PE_DISAMBIG_KNOWN  0x0020
#define IEEE80211_RADIOTAP_HE_DATA2_TXOP_KNOWN         0x0040
#define IEEE80211_RADIOTAP_HE_DATA2_MIDAMBLE_KNOWN     0x0080
#define IEEE80211_RADIOTAP_HE_DATA2_RU_OFFSET          0x3f00
#define IEEE80211_RADIOTAP_HE_DATA2_RU_OFFSET_KNOWN    0x4000
#define IEEE80211_RADIOTAP_HE_DATA2_PRISEC_80_SEC      0x8000
#define IEEE80211_RADIOTAP_HE_DATA3_BSS_COLOR          0x003f
#define IEEE80211_RADIOTAP_HE_DATA3_BEAM_CHANGE        0x0040
#define IEEE80211_RADIOTAP_HE_DATA3_UL_DL              0x0080
#define IEEE80211_RADIOTAP_HE_DATA3_DATA_MCS           0x0f00
#define IEEE80211_RADIOTAP_HE_DATA3_DATA_DCM           0x1000
#define IEEE80211_RADIOTAP_HE_DATA3_CODING             0x2000
#define IEEE80211_RADIOTAP_HE_DATA3_LDPC_XSYMSEG       0x4000
#define IEEE80211_RADIOTAP_HE_DATA3_STBC               0x8000
#define IEEE80211_RADIOTAP_HE_DATA4_SU_MU_SPTL_REUSE   0x000f
#define IEEE80211_RADIOTAP_HE_DATA4_TB_SPTL_REUSE1     0x000f
#define IEEE80211_RADIOTAP_HE_DATA4_TB_SPTL_REUSE2     0x00f0
#define IEEE80211_RADIOTAP_HE_DATA4_TB_SPTL_REUSE3     0x0f00
#define IEEE80211_RADIOTAP_HE_DATA4_TB_SPTL_REUSE4     0xf000
#define IEEE80211_RADIOTAP_HE_DATA5_DATA_BW_RU_ALLOC   0x000f
#define IEEE80211_RADIOTAP_HE_DATA5_GI                 0x0030
#define IEEE80211_RADIOTAP_HE_DATA5_LTF_SIZE           0x00c0
#define IEEE80211_RADIOTAP_HE_DATA5_LTF_SIZE_UNKNOWN   0x0000
#define IEEE80211_RADIOTAP_HE_DATA5_LTF_SIZE_1X        0x0001
#define IEEE80211_RADIOTAP_HE_DATA5_LTF_SIZE_2X        0x0002
#define IEEE80211_RADIOTAP_HE_DATA5_LTF_SIZE_4X        0x0003
#define IEEE80211_RADIOTAP_HE_DATA5_NUM_LTF_SYMS       0x0700
#define IEEE80211_RADIOTAP_HE_DATA5_PRE_FEC_PAD        0x3000
#define IEEE80211_RADIOTAP_HE_DATA5_TXBF               0x4000
#define IEEE80211_RADIOTAP_HE_DATA5_PE_DISAMBIG        0x8000
#define IEEE80211_RADIOTAP_HE_DATA6_NSTS               0x000f
#define IEEE80211_RADIOTAP_HE_DATA6_DOPPLER            0x0010
#define IEEE80211_RADIOTAP_HE_DATA6_TXOP               0x7f00
#define IEEE80211_RADIOTAP_HE_DATA6_TB_PPDU_BW_KNOWN   0x0020
#define IEEE80211_RADIOTAP_HE_DATA6_TB_PPDU_BW         0x00c0
#define IEEE80211_RADIOTAP_HE_DATA6_TB_PPDU_BW_20MHZ   0
#define IEEE80211_RADIOTAP_HE_DATA6_TB_PPDU_BW_40MHZ   1
#define IEEE80211_RADIOTAP_HE_DATA6_TB_PPDU_BW_80MHZ   2
#define IEEE80211_RADIOTAP_HE_DATA6_TB_PPDU_BW_160MHZ  3

#define IEEE80211_RNR_TBTT_PARAMS_PSD_RESERVED (-128)
#define IEEE80211_MIN_ACTION_SIZE 24
#define IEEE80211_SPCT_MSR_RPRT_TYPE_LCI   8
#define IEEE80211_SPCT_MSR_RPRT_TYPE_CIVIC 11
#define WLAN_OUI_WFA                       0x506f9a
#define WLAN_OUI_TYPE_WFA_P2P              9

struct ieee80211_vendor_ie {
    u8 element_id;
    u8 len;
    u8 oui[3];
    u8 oui_type;
} __packed;

struct ieee80211_radiotap_eht {
    __le32 known;
    __le32 data[9];
    __le32 user_info[];
} __packed;

struct ieee80211_radiotap_eht_usig {
    __le32 common;
    __le32 value;
    __le32 mask;
} __packed;

struct ieee80211_radiotap_lsig {
    __le16 data1;
    __le16 data2;
} __packed;

#define IEEE80211_RADIOTAP_LSIG_DATA1_LENGTH_KNOWN 0x0002
#define IEEE80211_RADIOTAP_LSIG_DATA2_LENGTH       0xfff0

#define IEEE80211_PPE_THRES_INFO_PPET_SIZE            3
#define IEEE80211_PPE_THRES_NSS_MASK                  0x07
#define IEEE80211_PPE_THRES_RU_INDEX_BITMASK_MASK     0x78
#define IEEE80211_HE_PPE_THRES_INFO_HEADER_SIZE       7
#define IEEE80211_EHT_PHY_CAP5_PPE_THRESHOLD_PRESENT  0x08
#define IEEE80211_EHT_PPE_THRES_NSS_MASK              0x0f
#define IEEE80211_EHT_PPE_THRES_RU_INDEX_BITMASK_MASK 0xf0
#define IEEE80211_EHT_PPE_THRES_INFO_HEADER_SIZE      9
#define IEEE80211_EHT_PHY_CAP5_COMMON_NOMINAL_PKT_PAD_0US  0
#define IEEE80211_EHT_PHY_CAP5_COMMON_NOMINAL_PKT_PAD_8US  1
#define IEEE80211_EHT_PHY_CAP5_COMMON_NOMINAL_PKT_PAD_16US 2
#define IEEE80211_EHT_PHY_CAP5_COMMON_NOMINAL_PKT_PAD_20US 3
#define IEEE80211_EHT_PHY_CAP5_COMMON_NOMINAL_PKT_PAD_MASK 0x06

#define IEEE80211_RADIOTAP_EHT                                34
#define IEEE80211_RADIOTAP_EHT_USIG                           33
#define IEEE80211_RADIOTAP_EHT_KNOWN_SPATIAL_REUSE            0x00000002
#define IEEE80211_RADIOTAP_EHT_KNOWN_GI                       0x00000004
#define IEEE80211_RADIOTAP_EHT_KNOWN_EHT_LTF                  0x00000010
#define IEEE80211_RADIOTAP_EHT_KNOWN_LDPC_EXTRA_SYM_OM        0x00000020
#define IEEE80211_RADIOTAP_EHT_KNOWN_PRE_PADD_FACOR_OM        0x00000040
#define IEEE80211_RADIOTAP_EHT_KNOWN_PE_DISAMBIGUITY_OM       0x00000080
#define IEEE80211_RADIOTAP_EHT_KNOWN_PRIMARY_80               0x00000100
#define IEEE80211_RADIOTAP_EHT_KNOWN_NSS_S                    0x00020000
#define IEEE80211_RADIOTAP_EHT_KNOWN_BEAMFORMED_S             0x00040000
#define IEEE80211_RADIOTAP_EHT_KNOWN_NR_NON_OFDMA_USERS_M     0x00080000
#define IEEE80211_RADIOTAP_EHT_KNOWN_RU_ALLOC_TB_FMT          0x02000000

#define IEEE80211_RADIOTAP_EHT_DATA0_SPATIAL_REUSE            0x00000078
#define IEEE80211_RADIOTAP_EHT_DATA0_GI                       0x00000180
#define IEEE80211_RADIOTAP_EHT_DATA0_LTF                      0x00000600
#define IEEE80211_RADIOTAP_EHT_DATA0_EHT_LTF                  0x00003800
#define IEEE80211_RADIOTAP_EHT_DATA0_LDPC_EXTRA_SYM_OM        0x00004000
#define IEEE80211_RADIOTAP_EHT_DATA0_PRE_PADD_FACOR_OM        0x00018000
#define IEEE80211_RADIOTAP_EHT_DATA0_PE_DISAMBIGUITY_OM       0x00020000

#define IEEE80211_RADIOTAP_EHT_DATA1_PRIMARY_80               0x00000001
#define IEEE80211_RADIOTAP_EHT_DATA1_RU_ALLOC_CC_1_1_1_KNOWN  0x00000002
#define IEEE80211_RADIOTAP_EHT_DATA1_RU_ALLOC_CC_1_1_1        0x003fc000
#define IEEE80211_RADIOTAP_EHT_DATA2_RU_ALLOC_CC_2_1_1_KNOWN  0x00000001
#define IEEE80211_RADIOTAP_EHT_DATA2_RU_ALLOC_CC_2_1_1        0x000001fe
#define IEEE80211_RADIOTAP_EHT_DATA2_RU_ALLOC_CC_1_1_2_KNOWN  0x00000200
#define IEEE80211_RADIOTAP_EHT_DATA2_RU_ALLOC_CC_1_1_2        0x0003fc00
#define IEEE80211_RADIOTAP_EHT_DATA2_RU_ALLOC_CC_2_1_2_KNOWN  0x00040000
#define IEEE80211_RADIOTAP_EHT_DATA2_RU_ALLOC_CC_2_1_2        0x07f80000
#define IEEE80211_RADIOTAP_EHT_DATA3_RU_ALLOC_CC_1_2_1_KNOWN  0x00000001
#define IEEE80211_RADIOTAP_EHT_DATA3_RU_ALLOC_CC_1_2_1        0x000001fe
#define IEEE80211_RADIOTAP_EHT_DATA3_RU_ALLOC_CC_2_2_1_KNOWN  0x00000200
#define IEEE80211_RADIOTAP_EHT_DATA3_RU_ALLOC_CC_2_2_1        0x0003fc00
#define IEEE80211_RADIOTAP_EHT_DATA3_RU_ALLOC_CC_1_2_2_KNOWN  0x00040000
#define IEEE80211_RADIOTAP_EHT_DATA3_RU_ALLOC_CC_1_2_2        0x07f80000
#define IEEE80211_RADIOTAP_EHT_DATA4_RU_ALLOC_CC_2_2_2_KNOWN  0x00000001
#define IEEE80211_RADIOTAP_EHT_DATA4_RU_ALLOC_CC_2_2_2        0x000001fe

#define IEEE80211_RADIOTAP_EHT_DATA7_NSS_S                    0x0000f000
#define IEEE80211_RADIOTAP_EHT_DATA7_BEAMFORMED_S             0x00010000
#define IEEE80211_RADIOTAP_EHT_DATA7_NUM_OF_NON_OFDMA_USERS   0x000e0000

#define IEEE80211_RADIOTAP_EHT_DATA8_RU_ALLOC_TB_FMT_PS_160   0x00000001
#define IEEE80211_RADIOTAP_EHT_DATA8_RU_ALLOC_TB_FMT_B0       0x00000002
#define IEEE80211_RADIOTAP_EHT_DATA8_RU_ALLOC_TB_FMT_B7_B1    0x000001fc

#define IEEE80211_RADIOTAP_EHT_USER_INFO_STA_ID_KNOWN         0x00000001
#define IEEE80211_RADIOTAP_EHT_USER_INFO_MCS_KNOWN            0x00000002
#define IEEE80211_RADIOTAP_EHT_USER_INFO_CODING_KNOWN         0x00000004
#define IEEE80211_RADIOTAP_EHT_USER_INFO_NSS_KNOWN_O          0x00000010
#define IEEE80211_RADIOTAP_EHT_USER_INFO_BEAMFORMING_KNOWN_O  0x00000020
#define IEEE80211_RADIOTAP_EHT_USER_INFO_DATA_FOR_USER        0x00000040
#define IEEE80211_RADIOTAP_EHT_USER_INFO_STA_ID               0x0007ff00
#define IEEE80211_RADIOTAP_EHT_USER_INFO_CODING               0x00080000
#define IEEE80211_RADIOTAP_EHT_USER_INFO_MCS                  0x00f00000
#define IEEE80211_RADIOTAP_EHT_USER_INFO_NSS_O                0x0f000000
#define IEEE80211_RADIOTAP_EHT_USER_INFO_BEAMFORMING_O        0x20000000

#define IEEE80211_RADIOTAP_EHT_USIG_COMMON_PHY_VER_KNOWN      0x00000001
#define IEEE80211_RADIOTAP_EHT_USIG_COMMON_BW_KNOWN           0x00000002
#define IEEE80211_RADIOTAP_EHT_USIG_COMMON_UL_DL_KNOWN        0x00000004
#define IEEE80211_RADIOTAP_EHT_USIG_COMMON_BSS_COLOR_KNOWN    0x00000008
#define IEEE80211_RADIOTAP_EHT_USIG_COMMON_TXOP_KNOWN         0x00000010
#define IEEE80211_RADIOTAP_EHT_USIG_COMMON_BAD_USIG_CRC       0x00000020
#define IEEE80211_RADIOTAP_EHT_USIG_COMMON_VALIDATE_BITS_CHECKED 0x00000040
#define IEEE80211_RADIOTAP_EHT_USIG_COMMON_VALIDATE_BITS_OK   0x00000080
#define IEEE80211_RADIOTAP_EHT_USIG_COMMON_PHY_VER            0x00007000
#define IEEE80211_RADIOTAP_EHT_USIG_COMMON_BW                 0x00038000
#define IEEE80211_RADIOTAP_EHT_USIG_COMMON_UL_DL              0x00040000
#define IEEE80211_RADIOTAP_EHT_USIG_COMMON_BSS_COLOR          0x01f80000
#define IEEE80211_RADIOTAP_EHT_USIG_COMMON_TXOP               0xfe000000

#define IEEE80211_RADIOTAP_EHT_USIG1_MU_B20_B24_DISREGARD     0x01f00000
#define IEEE80211_RADIOTAP_EHT_USIG1_MU_B25_VALIDATE          0x02000000
#define IEEE80211_RADIOTAP_EHT_USIG2_MU_B0_B1_PPDU_TYPE       0x00030000
#define IEEE80211_RADIOTAP_EHT_USIG2_MU_B2_VALIDATE           0x00040000
#define IEEE80211_RADIOTAP_EHT_USIG2_MU_B3_B7_PUNCTURED_INFO  0x00f80000
#define IEEE80211_RADIOTAP_EHT_USIG2_MU_B8_VALIDATE           0x01000000
#define IEEE80211_RADIOTAP_EHT_USIG2_MU_B9_B10_SIG_MCS        0x06000000
#define IEEE80211_RADIOTAP_EHT_USIG2_MU_B11_B15_EHT_SIG_SYMBOLS 0xf8000000
#define IEEE80211_RADIOTAP_EHT_USIG2_MU_B16_B19_CRC           0x000f0000

#define IEEE80211_RADIOTAP_EHT_USIG1_TB_B20_B25_DISREGARD     0x03f00000
#define IEEE80211_RADIOTAP_EHT_USIG2_TB_B0_B1_PPDU_TYPE       0x00030000
#define IEEE80211_RADIOTAP_EHT_USIG2_TB_B2_VALIDATE           0x00040000
#define IEEE80211_RADIOTAP_EHT_USIG2_TB_B3_B6_SPATIAL_REUSE_1 0x00780000
#define IEEE80211_RADIOTAP_EHT_USIG2_TB_B7_B10_SPATIAL_REUSE_2 0x07800000

struct element {
    u8 id;
    u8 datalen;
    u8 data[];
} __packed;
#define IEEE80211_RADIOTAP_EHT_USIG2_TB_B11_B15_DISREGARD     0xf8000000
#define IEEE80211_RADIOTAP_EHT_USIG2_TB_B16_B19_CRC           0x000f0000

#endif /* _LINUXKPI_IEEE80211_H */
