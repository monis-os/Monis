#ifndef _LINUXKPI_NET_CFG80211_H
#define _LINUXKPI_NET_CFG80211_H

#include <linux/types.h>
#include <linux/list.h>
#include <linux/device.h>
#include <linux/skbuff.h>
#include <linux/ieee80211.h>
#include <linux/nl80211.h>

#define IEEE80211_CHAN_DISABLED     (1 << 0)
#define IEEE80211_CHAN_NO_IR        (1 << 1)
#define IEEE80211_CHAN_RADAR        (1 << 3)
#define IEEE80211_CHAN_NO_HT40PLUS  (1 << 4)
#define IEEE80211_CHAN_NO_HT40MINUS (1 << 5)
#define IEEE80211_CHAN_NO_HT40      (IEEE80211_CHAN_NO_HT40PLUS | IEEE80211_CHAN_NO_HT40MINUS)
#define IEEE80211_CHAN_NO_80MHZ     (1 << 7)
#define IEEE80211_CHAN_NO_160MHZ    (1 << 8)
#define IEEE80211_CHAN_INDOOR_ONLY  (1 << 9)
#define IEEE80211_CHAN_IR_CONCURRENT (1 << 10)
#define IEEE80211_CHAN_NO_20MHZ     (1 << 11)
#define IEEE80211_CHAN_NO_10MHZ     (1 << 12)

#define IEEE80211_RATE_SHORT_PREAMBLE (1 << 0)
#define IEEE80211_RATE_MANDATORY_A    (1 << 1)
#define IEEE80211_RATE_MANDATORY_B    (1 << 2)
#define IEEE80211_RATE_MANDATORY_G    (1 << 3)
#define IEEE80211_RATE_ERP_G          (1 << 4)
#define IEEE80211_RATE_SUPPORTS_5MHZ  (1 << 5)
#define IEEE80211_RATE_SUPPORTS_10MHZ (1 << 6)

struct ieee80211_channel {
    enum nl80211_band band;
    u32 center_freq;
    u16 freq_offset;
    u16 hw_value;
    u32 flags;
    int max_antenna_gain;
    int max_power;
    int max_reg_power;
    bool beacon_found;
    u32 orig_flags;
    int orig_mag, orig_mpwr;
    int dfs_state;
    unsigned long dfs_state_entered;
    unsigned int dfs_cac_ms;
};

struct ieee80211_rate {
    u32 flags;
    u16 bitrate;
    u16 hw_value, hw_value_short;
};

struct ieee80211_sta_ht_cap {
    u16 cap;
    bool ht_supported;
    u8 ampdu_factor;
    u8 ampdu_density;
    struct ieee80211_mcs_info mcs;
};

struct ieee80211_sta_vht_cap {
    bool vht_supported;
    u32 cap;
    struct ieee80211_vht_mcs_info vht_mcs;
};

struct ieee80211_sta_he_cap {
    bool has_he;
    struct ieee80211_he_cap_elem he_cap_elem;
    struct ieee80211_he_mcs_nss_supp he_mcs_nss_supp;
    u8 ppe_thres[25];
};

struct ieee80211_eht_cap_elem {
    u8 mac_cap_info[2];
    u8 phy_cap_info[9];
};

struct ieee80211_eht_mcs_nss_supp_bw {
    u8 rx_tx_mcs9_max_nss;
    u8 rx_tx_mcs11_max_nss;
    u8 rx_tx_mcs13_max_nss;
};

struct ieee80211_eht_mcs_nss_supp_20mhz_only {
    u8 rx_tx_mcs7_max_nss;
    u8 rx_tx_mcs9_max_nss;
    u8 rx_tx_mcs11_max_nss;
    u8 rx_tx_mcs13_max_nss;
};

struct ieee80211_eht_mcs_nss_supp {
    union {
        struct ieee80211_eht_mcs_nss_supp_20mhz_only only_20mhz;
        struct {
            struct ieee80211_eht_mcs_nss_supp_bw _80;
            struct ieee80211_eht_mcs_nss_supp_bw _160;
            struct ieee80211_eht_mcs_nss_supp_bw _320;
        } bw;
    };
};

struct ieee80211_sta_eht_cap {
    bool has_eht;
    struct ieee80211_eht_cap_elem eht_cap_elem;
    struct ieee80211_eht_mcs_nss_supp eht_mcs_nss_supp;
    u8 eht_ppe_thres[32];
};

struct ieee80211_he_6ghz_capa {
    __le16 capa;
};

struct ieee80211_sband_iftype_data {
    u16 types_mask;
    struct ieee80211_sta_he_cap he_cap;
    struct ieee80211_sta_eht_cap eht_cap;
    struct ieee80211_he_6ghz_capa he_6ghz_capa;
    struct {
        const u8 *data;
        unsigned int len;
    } vendor_elems;
};

struct cfg80211_match_set;
struct cfg80211_sched_scan_request;
struct cfg80211_wowlan { int dummy; };
struct cfg80211_gtk_rekey_data { const u8 *kek; const u8 *kck; const u8 *replay_ctr; };

struct cfg80211_ftm_responder_stats {
    u32 filled;
    u32 success_num;
    u32 partial_num;
    u32 failed_num;
    u32 asap_num;
    u32 non_asap_num;
    u64 total_duration_ms;
    u32 unknown_triggers_num;
    u32 reschedule_requests_num;
    u32 out_of_window_triggers_num;
};

struct ieee80211_supported_band {
    struct ieee80211_channel *channels;
    struct ieee80211_rate *bitrates;
    enum nl80211_band band;
    int n_channels;
    int n_bitrates;
    struct ieee80211_sta_ht_cap ht_cap;
    struct ieee80211_sta_vht_cap vht_cap;
    u16 n_iftype_data;
    const struct ieee80211_sband_iftype_data *iftype_data;
};

struct cfg80211_chan_def {
    struct ieee80211_channel *chan;
    enum nl80211_chan_width width;
    u32 center_freq1;
    u32 center_freq2;
    u16 punctured;
};

struct cfg80211_ssid {
    u8 ssid[IEEE80211_MAX_SSID_LEN];
    u8 ssid_len;
};

struct cfg80211_scan_6ghz_params {
    u32 short_ssid;
    u32 channel_idx;
    u8 bssid[ETH_ALEN];
    s8 psd_20;
    u8 psc_no_listen:1;
    u8 short_ssid_valid:1;
    u8 unsolicited_probe:1;
};

struct cfg80211_scan_request {
    struct cfg80211_ssid *ssids;
    int n_ssids;
    u32 n_channels;
    u32 flags;
    u8 mac_addr[ETH_ALEN];
    u8 mac_addr_mask[ETH_ALEN];
    u8 bssid[ETH_ALEN];
    const u8 *ie;
    size_t ie_len;
    u32 rates[NUM_NL80211_BANDS];
    struct wiphy *wiphy;
    struct wireless_dev *wdev;
    unsigned long scan_start;
    bool aborted;
    bool no_cck;
    bool scan_6ghz;
    u32 n_6ghz_params;
    struct cfg80211_scan_6ghz_params *scan_6ghz_params;
    u16 duration;
    struct ieee80211_channel *channels[];
};

struct cfg80211_scan_info {
    u64 scan_start_tsf;
    u8 tsf_bssid[ETH_ALEN];
    bool aborted;
};

struct ieee80211_reg_rule {
    struct { u32 start_freq_khz, end_freq_khz, max_bandwidth_khz; } freq_range;
    struct { u32 max_antenna_gain, max_eirp; } power_rule;
    u32 flags;
    u32 dfs_cac_ms;
};

struct ieee80211_regdomain {
    u32 n_reg_rules;
    char alpha2[3];
    enum nl80211_dfs_regions dfs_region;
    struct ieee80211_reg_rule reg_rules[];
};

struct ieee80211_iface_limit {
    u16 max;
    u16 types;
};

struct ieee80211_iface_combination {
    const struct ieee80211_iface_limit *limits;
    u32 num_different_channels;
    u16 max_interfaces;
    u8 n_limits;
    bool beacon_int_infra_match;
    u8 radar_detect_widths;
};

#define WIPHY_FLAG_CUSTOM_REGULATORY    BIT(0)
#define WIPHY_FLAG_STRICT_REGULATORY    BIT(1)
#define WIPHY_FLAG_DISABLE_BEACON_HINTS BIT(2)
#define WIPHY_FLAG_SUPPORTS_MLO         BIT(10)
#define CFG80211_TESTMODE_CMD(cmd)
#define WIPHY_FLAG_HAS_REMAIN_ON_CHANNEL BIT(7)
#define WIPHY_FLAG_SUPPORTS_FW_ROAM     BIT(13)
#define WIPHY_FLAG_HAS_CHANNEL_SWITCH   BIT(17)
#define WIPHY_FLAG_PS_ON_BY_DEFAULT     BIT(19)
#define WIPHY_FLAG_SUPPORTS_EXT_KEK_KCK BIT(22)
#define WIPHY_FLAG_IBSS_RSN             BIT(5)
#define WIPHY_FLAG_AP_UAPSD             BIT(14)
#define WIPHY_FLAG_SUPPORTS_TDLS        BIT(15)
#define WIPHY_FLAG_SPLIT_SCAN_6GHZ      BIT(23)

#define REGULATORY_CUSTOM_REG           BIT(0)
#define REGULATORY_STRICT_REG           BIT(1)
#define REGULATORY_DISABLE_BEACON_HINTS BIT(2)
#define REGULATORY_WIPHY_SELF_MANAGED   BIT(8)
#define REGULATORY_ENABLE_RELAX_NO_IR   BIT(11)

struct wiphy {
    u8 perm_addr[ETH_ALEN];
    u8 addr_mask[ETH_ALEN];
    const struct mac_address *addresses;
    int n_addresses;
    u32 flags;
    u32 regulatory_flags;
    u32 interface_modes;
    u16 max_scan_ssids;
    u16 max_sched_scan_ssids;
    u8 max_sched_scan_reqs;
    u16 max_sched_scan_plans;
    u32 max_sched_scan_plan_interval;
    u32 max_sched_scan_plan_iterations;
    u16 max_match_sets;
    u16 max_scan_ie_len;
    u16 max_sched_scan_ie_len;
    u32 max_remain_on_channel_duration;
    u8 max_num_csa_counters;
    u32 features;
    u8 ext_features[16];
    const struct ieee80211_iface_combination *iface_combinations;
    int n_iface_combinations;
    struct ieee80211_supported_band *bands[NUM_NL80211_BANDS];
    void (*reg_notifier)(struct wiphy *wiphy, void *request);
    struct device dev;
    const u32 *cipher_suites;
    int n_cipher_suites;
    u8 available_antennas_tx;
    u8 available_antennas_rx;
    void *rfkill;
    const struct ieee80211_regdomain __rcu *regd;
    char fw_version[64];
    u32 hw_version;
    u32 max_ap_assoc_sta;
    const struct cfg80211_pmsr_capabilities *pmsr_capa;
    u8 hw_timestamp_max_peers;
    const struct wiphy_iftype_ext_capab *iftype_ext_capab;
    int num_iftype_ext_capab;
    bool registered;
    void *lkpi_hw;
    u8 priv[] __aligned(8);
};

static inline struct device *wiphy_dev(struct wiphy *wiphy) { return &wiphy->dev; }
static inline void *wiphy_priv(struct wiphy *wiphy) { return &wiphy->priv; }
static inline int ieee80211_channel_to_frequency(int chan, enum nl80211_band band) {
    if (chan <= 0) return 0;
    if (band == NL80211_BAND_2GHZ) return (chan == 14) ? 2484 : 2407 + chan * 5;
    if (band == NL80211_BAND_5GHZ) return 5000 + chan * 5;
    if (band == NL80211_BAND_6GHZ) return 5950 + chan * 5;
    return 0;
}
static inline int ieee80211_frequency_to_channel(int freq) {
    if (freq == 2484) return 14;
    if (freq < 2484) return (freq - 2407) / 5;
    if (freq >= 5000 && freq < 5900) return (freq - 5000) / 5;
    if (freq >= 5950) return (freq - 5950) / 5;
    return 0;
}
static inline void wiphy_ext_feature_set(struct wiphy *wiphy, int ft) {
    wiphy->ext_features[ft / 8] |= (u8)(1u << (ft % 8));
}
static inline bool wiphy_ext_feature_isset(struct wiphy *wiphy, int ft) {
    return (wiphy->ext_features[ft / 8] & (1u << (ft % 8))) != 0;
}

#define NL80211_EXT_FEATURE_SET_SCAN_DWELL 1
#define NL80211_EXT_FEATURE_FILS_STA 2
#define NL80211_EXT_FEATURE_CQM_RSSI_LIST 3
#define NL80211_EXT_FEATURE_VHT_IBSS 4
#define NL80211_EXT_FEATURE_RRM 5
#define NL80211_EXT_FEATURE_MU_MIMO_AIR_SNIFFER 6
#define NL80211_EXT_FEATURE_SCAN_RANDOM_SN 7
#define NL80211_EXT_FEATURE_SCHED_SCAN_RELATIVE_RSSI 8
#define NL80211_EXT_FEATURE_CAN_REPLACE_PTK0 9
#define NL80211_EXT_FEATURE_ENABLE_FTM_RESPONDER 10
#define NL80211_EXT_FEATURE_CONTROL_PORT_OVER_NL80211 11
#define NL80211_EXT_FEATURE_CONTROL_PORT_NO_PREAUTH 12
#define NL80211_EXT_FEATURE_CONTROL_PORT_OVER_NL80211_TX_STATUS 13
#define NL80211_EXT_FEATURE_SCAN_MIN_PREQ_CONTENT 14
#define NL80211_EXT_FEATURE_PROT_RANGE_NEGO_AND_MEASURE 15
#define NL80211_EXT_FEATURE_MULTICAST_REGISTRATIONS 16
#define NL80211_EXT_FEATURE_BEACON_PROTECTION 17
#define NL80211_EXT_FEATURE_BEACON_PROTECTION_CLIENT 18
#define NL80211_EXT_FEATURE_AQL 19
#define NL80211_EXT_FEATURE_EXT_KEY_ID 20
#define NL80211_EXT_FEATURE_BEACON_RATE_LEGACY 21
#define NL80211_EXT_FEATURE_SCAN_START_TIME 22
#define NL80211_EXT_FEATURE_BSS_PARENT_TSF 23
#define NL80211_EXT_FEATURE_ACCEPT_BCAST_PROBE_RESP 24
#define NL80211_EXT_FEATURE_FILS_MAX_CHANNEL_TIME 25
#define NL80211_EXT_FEATURE_OCE_PROBE_REQ_HIGH_TX_RATE 26
#define NL80211_EXT_FEATURE_OCE_PROBE_REQ_DEFERRAL_SUPPRESSION 27
#define NL80211_EXT_FEATURE_PROTECTED_TWT 28

#define WLAN_CIPHER_SUITE_USE_GROUP     0x000FAC00
#define WLAN_CIPHER_SUITE_WEP40         0x000FAC01
#define WLAN_CIPHER_SUITE_TKIP          0x000FAC02
#define WLAN_CIPHER_SUITE_CCMP          0x000FAC04
#define WLAN_CIPHER_SUITE_WEP104        0x000FAC05
#define WLAN_CIPHER_SUITE_AES_CMAC      0x000FAC06
#define WLAN_CIPHER_SUITE_GCMP          0x000FAC08
#define WLAN_CIPHER_SUITE_GCMP_256      0x000FAC09
#define WLAN_CIPHER_SUITE_CCMP_256      0x000FAC0A
#define WLAN_CIPHER_SUITE_BIP_GMAC_128  0x000FAC0B
#define WLAN_CIPHER_SUITE_BIP_GMAC_256  0x000FAC0C
#define WLAN_CIPHER_SUITE_BIP_CMAC_256  0x000FAC0D

#define NL80211_FEATURE_SK_TX_STATUS BIT(0)
#define NL80211_FEATURE_ACTIVE_MONITOR BIT(1)
#define NL80211_FEATURE_AP_MODE_CHAN_WIDTH_CHANGE BIT(2)
#define NL80211_FEATURE_P2P_GO_CTWIN BIT(3)
#define NL80211_FEATURE_P2P_GO_OPPPS BIT(4)
#define NL80211_FEATURE_LOW_PRIORITY_SCAN BIT(5)
#define NL80211_FEATURE_SCAN_RANDOM_MAC_ADDR BIT(6)
#define NL80211_FEATURE_SCHED_SCAN_RANDOM_MAC_ADDR BIT(7)
#define NL80211_FEATURE_ND_RANDOM_MAC_ADDR BIT(8)
#define NL80211_FEATURE_DYNAMIC_SMPS BIT(9)
#define NL80211_FEATURE_STATIC_SMPS BIT(10)
#define NL80211_FEATURE_FULL_AP_CLIENT_STATE BIT(11)

#define IEEE80211_MAX_CHAINS 4

struct wireless_dev {
    struct wiphy *wiphy;
    struct net_device *netdev;
    enum nl80211_iftype iftype;
    u32 identifier;
    u8 address[ETH_ALEN];
};

struct mac_address {
    u8 addr[ETH_ALEN];
};

static inline int cfg80211_get_chandef_type(const struct cfg80211_chan_def *chandef) {
    (void)chandef;
    return 0;
}
static inline bool rfkill_soft_blocked(void *rfkill) { (void)rfkill; return false; }

struct wiphy_wowlan_support {
    u32 flags;
    int n_patterns;
    int pattern_max_len;
    int pattern_min_len;
    int max_pkt_offset;
};

struct cfg80211_bss_ies {
    u64 tsf;
    bool from_beacon;
    size_t len;
    u8 data[];
};

struct cfg80211_bss {
    struct ieee80211_channel *channel;
    const struct cfg80211_bss_ies *ies;
    const struct cfg80211_bss_ies *beacon_ies;
    const struct cfg80211_bss_ies *proberesp_ies;
    u8 bssid[ETH_ALEN];
    u16 beacon_interval;
    u16 capability;
    s32 signal;
};

static inline void cfg80211_bss_flush(struct wiphy *wiphy) { (void)wiphy; }
static inline void cfg80211_bss_iter(struct wiphy *wiphy,
                                     struct cfg80211_chan_def *chandef,
                                     void (*iter)(struct wiphy *, struct cfg80211_bss *, void *),
                                     void *data) {
    (void)wiphy; (void)chandef; (void)iter; (void)data;
}
static inline const struct element *cfg80211_find_elem(u8 eid, const u8 *ies, int len) {
    int pos = 0;
    while (pos + 2 <= len) {
        u8 id = ies[pos];
        u8 elen = ies[pos + 1];
        if (pos + 2 + elen > len) break;
        if (id == eid) return (const struct element *)&ies[pos];
        pos += 2 + elen;
    }
    return NULL;
}

static inline void cfg80211_chandef_create(struct cfg80211_chan_def *chandef,
                                           struct ieee80211_channel *chan,
                                           enum nl80211_channel_type chantype) {
    (void)chantype;
    memset(chandef, 0, sizeof(*chandef));
    chandef->chan = chan;
    chandef->width = NL80211_CHAN_WIDTH_20_NOHT;
    if (chan) {
        chandef->center_freq1 = chan->center_freq;
    }
}

static inline void wiphy_lock(struct wiphy *wiphy) { (void)wiphy; }
static inline void wiphy_unlock(struct wiphy *wiphy) { (void)wiphy; }
#define wiphy_dereference(wiphy, p) ((void)(wiphy), (p))
static inline void cfg80211_shutdown_all_interfaces(struct wiphy *wiphy) { (void)wiphy; }

struct cfg80211_pmsr_capabilities {
    u32 max_peers;
    bool report_ap_tsf;
    bool randomize_mac_addr;
    struct {
        bool supported;
        u32 preambles;
        u32 bandwidths;
        s8 max_bursts_exponent;
        u8 max_ftms_per_burst;
        bool asap;
        bool non_asap;
        bool request_lci;
        bool request_civicloc;
        bool trigger_based;
        bool non_trigger_based;
    } ftm;
};

struct cfg80211_set_hw_timestamp {
    u8 macaddr[ETH_ALEN];
    bool enable;
};

static inline int regulatory_set_wiphy_regd_sync(struct wiphy *wiphy,
                                                 struct ieee80211_regdomain *rd) {
    (void)wiphy; (void)rd;
    return 0;
}

static inline int regulatory_set_wiphy_regd(struct wiphy *wiphy,
                                            struct ieee80211_regdomain *rd) {
    (void)wiphy; (void)rd;
    return 0;
}

#define RFKILL_HARD_BLOCK_NOT_OWNER BIT(0)

static inline void wiphy_rfkill_set_hw_state_reason(struct wiphy *wiphy,
                                                    bool blocked,
                                                    unsigned long reason) {
    (void)wiphy; (void)blocked; (void)reason;
}

static inline void wiphy_rfkill_set_hw_state(struct wiphy *wiphy, bool blocked) {
    (void)wiphy; (void)blocked;
}

#define MHZ_TO_KHZ(freq) ((freq) * 1000)
#define KHZ_TO_MHZ(freq) ((freq) / 1000)
#define DBI_TO_MBI(gain) ((gain) * 100)
#define MBI_TO_DBI(gain) ((gain) / 100)
#define DBM_TO_MBM(gain) ((gain) * 100)
#define MBM_TO_DBM(gain) ((gain) / 100)

static const u8 rfc1042_header[6] = { 0xaa, 0xaa, 0x03, 0x00, 0x00, 0x00 };

static inline int reg_query_regdb_wmm(const char *alpha2, int freq, struct ieee80211_reg_rule *rule) {
    (void)alpha2; (void)freq; (void)rule;
    return -61;
}

struct wiphy_iftype_ext_capab {
    enum nl80211_iftype iftype;
    const u8 *extended_capabilities;
    const u8 *extended_capabilities_mask;
    u8 extended_capabilities_len;
    u16 eml_capabilities;
    u16 mld_capa_and_ops;
};

static inline const u8 *cfg80211_find_ie(u8 eid, const u8 *ies, int len) {
    int pos = 0;
    while (pos + 2 <= len) {
        u8 id = ies[pos];
        u8 elen = ies[pos + 1];
        if (pos + 2 + elen > len) break;
        if (id == eid) return &ies[pos];
        pos += 2 + elen;
    }
    return NULL;
}

enum rate_info_bw {
    RATE_INFO_BW_20 = 0,
    RATE_INFO_BW_5,
    RATE_INFO_BW_10,
    RATE_INFO_BW_40,
    RATE_INFO_BW_80,
    RATE_INFO_BW_160,
    RATE_INFO_BW_HE_RU,
    RATE_INFO_BW_320,
    RATE_INFO_BW_EHT_RU,
};

enum rate_info_flags {
    RATE_INFO_FLAGS_MCS      = BIT(0),
    RATE_INFO_FLAGS_VHT_MCS  = BIT(1),
    RATE_INFO_FLAGS_SHORT_GI = BIT(2),
    RATE_INFO_FLAGS_HE_MCS   = BIT(4),
    RATE_INFO_FLAGS_EHT_MCS  = BIT(5),
};

#define NL80211_RATE_INFO_HE_GI_0_8 0
#define NL80211_RATE_INFO_HE_GI_1_6 1
#define NL80211_RATE_INFO_HE_GI_3_2 2

struct rate_info {
    u8 flags;
    u8 mcs;
    u16 legacy;
    u8 nss;
    u8 bw;
    u8 he_gi;
    u8 he_dcm;
    u8 he_ru_alloc;
    u8 n_bonded_ch;
    u8 eht_gi;
    u8 eht_ru_alloc;
};

struct cfg80211_pmsr_result {
    u64 host_time;
    u64 ap_tsf;
    bool ap_tsf_valid;
    u8 addr[ETH_ALEN];
    bool final;
    enum nl80211_pmsr_status status;
    int type;
    struct {
        s32 failure_reason;
        bool non_asap;
        bool lci_valid;
        const u8 *lci;
        size_t lci_len;
        bool civicloc_valid;
        const u8 *civicloc;
        size_t civicloc_len;
        s8 rssi_avg;
        bool rssi_avg_valid;
        s8 rssi_spread;
        bool rssi_spread_valid;
        s64 rtt_avg;
        bool rtt_avg_valid;
        s64 rtt_variance;
        bool rtt_variance_valid;
        s64 rtt_spread;
        bool rtt_spread_valid;
        s64 dist_avg;
        bool dist_avg_valid;
        s64 dist_variance;
        bool dist_variance_valid;
        s64 dist_spread;
        bool dist_spread_valid;
        u32 burst_index;
        u32 num_ftmr_successes;
        u32 busy_retry_time;
    } ftm;
};

struct cfg80211_pmsr_request;

struct cfg80211_bitrate_mask {
    struct {
        u32 legacy;
        u8 ht_mcs[10];
        u16 vht_mcs[8];
        u16 he_mcs[8];
        u16 eht_mcs[8];
    } control[NUM_NL80211_BANDS];
};

enum {
    SURVEY_INFO_NOISE_DBM = BIT(0),
    SURVEY_INFO_IN_USE    = BIT(1),
    SURVEY_INFO_TIME      = BIT(2),
    SURVEY_INFO_TIME_BUSY = BIT(3),
    SURVEY_INFO_TIME_RX   = BIT(4),
    SURVEY_INFO_TIME_TX   = BIT(5),
    SURVEY_INFO_TIME_SCAN = BIT(6),
};

struct survey_info {
    struct ieee80211_channel *channel;
    u64 time;
    u64 time_busy;
    u64 time_rx;
    u64 time_tx;
    u64 time_scan;
    u32 filled;
    s8 noise;
};

enum {
    NLA_UNSPEC,
    NLA_U8,
    NLA_U16,
    NLA_U32,
    NLA_U64,
    NLA_STRING,
    NLA_FLAG,
    NLA_NESTED,
    NLA_BINARY,
};

struct nlattr {
    u16 nla_len;
    u16 nla_type;
};

struct nla_policy {
    u8 type;
    u16 len;
};

static inline int nla_parse_deprecated(struct nlattr **tb, int maxtype,
                                       const struct nlattr *head, int len,
                                       const struct nla_policy *policy,
                                       void *extack) {
    (void)tb; (void)maxtype; (void)head; (void)len; (void)policy; (void)extack;
    return -EINVAL;
}

static inline u32 nla_get_u32(const struct nlattr *nla) {
    (void)nla;
    return 0;
}

struct cfg80211_pmsr_request_peer {
    u8 addr[ETH_ALEN];
    struct cfg80211_chan_def chandef;
    u8 report_ap_tsf:1;
    struct {
        u32 preamble;
        u16 burst_period;
        u8 samples_per_burst;
        u8 ftms_per_burst;
        u8 num_bursts_exp;
        u8 retries;
        u8 ftmr_retries;
        u8 bss_color;
        u8 lmr_feedback:1;
        u8 asap:1;
        u8 request_lci:1;
        u8 request_civicloc:1;
        u8 trigger_based:1;
        u8 non_trigger_based:1;
    } ftm;
};

struct cfg80211_pmsr_request {
    u64 cookie;
    void *drv_data;
    u32 n_peers;
    u8 mac_addr[ETH_ALEN];
    u8 mac_addr_mask[ETH_ALEN];
    u32 timeout;
    struct cfg80211_pmsr_request_peer peers[];
};

static inline void cfg80211_pmsr_report(struct wireless_dev *wdev,
                                        struct cfg80211_pmsr_request *req,
                                        struct cfg80211_pmsr_result *result,
                                        gfp_t gfp) {
    (void)wdev; (void)req; (void)result; (void)gfp;
}

static inline void cfg80211_pmsr_complete(struct wireless_dev *wdev,
                                          struct cfg80211_pmsr_request *req,
                                          gfp_t gfp) {
    (void)wdev; (void)req; (void)gfp;
}
static inline bool cfg80211_channel_is_psc(struct ieee80211_channel *chan) {
    return chan && chan->band == NL80211_BAND_6GHZ && chan->center_freq >= 5955 && ((chan->center_freq - 5955) % 80) == 20;
}
static inline const u8 *cfg80211_find_ie_match(u8 eid, const u8 *ies, unsigned int len,
                                               const u8 *match, unsigned int match_len,
                                               unsigned int match_offset) {
    (void)eid; (void)ies; (void)len; (void)match; (void)match_len; (void)match_offset;
    return NULL;
}
static inline struct ieee80211_channel *ieee80211_get_channel(struct wiphy *wiphy, int freq) {
    for (int b = 0; b < NUM_NL80211_BANDS; b++) {
        struct ieee80211_supported_band *sb = wiphy->bands[b];
        if (!sb) continue;
        for (int i = 0; i < sb->n_channels; i++) {
            if ((int)sb->channels[i].center_freq == freq)
                return &sb->channels[i];
        }
    }
    return NULL;
}

struct cfg80211_match_set {
    struct cfg80211_ssid ssid;
    u8 bssid[ETH_ALEN];
    s32 rssi_thold;
};

struct cfg80211_sched_scan_plan {
    u32 interval;
    u32 iterations;
};

struct cfg80211_sched_scan_request {
    struct cfg80211_match_set *match_sets;
    int n_match_sets;
    struct cfg80211_ssid *ssids;
    int n_ssids;
    struct cfg80211_sched_scan_plan *scan_plans;
    int n_scan_plans;
    u32 n_channels;
    const u8 *ie;
    size_t ie_len;
    u32 flags;
    u8 mac_addr[ETH_ALEN];
    u8 mac_addr_mask[ETH_ALEN];
    u32 delay;
    struct ieee80211_channel *channels[64];
};

struct station_info {
    u64 filled;
    u32 connected_time;
    u32 inactive_time;
    s8 signal;
    s8 signal_avg;
    u64 rx_beacon;
    u8 rx_beacon_signal_avg;
    struct rate_info txrate;
    struct rate_info rxrate;
};

#endif /* _LINUXKPI_NET_CFG80211_H */
