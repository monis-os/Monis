#ifndef _LINUXKPI_NET_MAC80211_H
#define _LINUXKPI_NET_MAC80211_H

#include <linux/types.h>
#include <linux/skbuff.h>
#include <linux/netdevice.h>
#include <linux/etherdevice.h>
#include <linux/ieee80211.h>
#include <net/cfg80211.h>

enum ieee80211_hw_flags {
    IEEE80211_HW_HAS_RATE_CONTROL,
    IEEE80211_HW_RX_INCLUDES_FCS,
    IEEE80211_HW_HOST_BROADCAST_PS_BUFFERING,
    IEEE80211_HW_SIGNAL_UNSPEC,
    IEEE80211_HW_SIGNAL_DBM,
    IEEE80211_HW_NEED_DTIM_BEFORE_ASSOC,
    IEEE80211_HW_SPECTRUM_MGMT,
    IEEE80211_HW_AMPDU_AGGREGATION,
    IEEE80211_HW_SUPPORTS_PS,
    IEEE80211_HW_PS_NULLFUNC_STACK,
    IEEE80211_HW_SUPPORTS_DYNAMIC_PS,
    IEEE80211_HW_MFP_CAPABLE,
    IEEE80211_HW_WANT_MONITOR_VIF,
    IEEE80211_HW_NO_AUTO_VIF,
    IEEE80211_HW_SW_CRYPTO_CONTROL,
    IEEE80211_HW_REPORTS_TX_ACK_STATUS,
    IEEE80211_HW_CONNECTION_MONITOR,
    IEEE80211_HW_QUEUE_CONTROL,
    IEEE80211_HW_SUPPORTS_PER_STA_GTK,
    IEEE80211_HW_AP_LINK_PS,
    IEEE80211_HW_TX_AMPDU_SETUP_IN_HW,
    IEEE80211_HW_SCAN_WHILE_IDLE,
    IEEE80211_HW_CHANCTX_STA_CSA,
    IEEE80211_HW_SUPPORTS_CLONED_SKBS,
    IEEE80211_HW_SINGLE_SCAN_ON_ALL_BANDS,
    IEEE80211_HW_TDLS_WIDER_BW,
    IEEE80211_HW_SUPPORTS_AMSDU_IN_AMPDU,
    IEEE80211_HW_BEACON_TX_STATUS,
    IEEE80211_HW_NEEDS_UNIQUE_STA_ADDR,
    IEEE80211_HW_SUPPORTS_REORDERING_BUFFER,
    IEEE80211_HW_USES_RSS,
    IEEE80211_HW_TX_AMSDU,
    IEEE80211_HW_TX_FRAG_LIST,
    IEEE80211_HW_REPORTS_LOW_ACK,
    IEEE80211_HW_SUPPORTS_TX_FRAG,
    IEEE80211_HW_SUPPORTS_TDLS_BUFFER_STA,
    IEEE80211_HW_DOESNT_SUPPORT_QOS_NDP,
    IEEE80211_HW_BUFF_MMPDU_TXQ,
    IEEE80211_HW_SUPPORTS_VHT_EXT_NSS_BW,
    IEEE80211_HW_STA_MMPDU_TXQ,
    IEEE80211_HW_SUPPORTS_TX_ENCAP_OFFLOAD,
    IEEE80211_HW_SUPPORTS_RX_DECAP_OFFLOAD,
    IEEE80211_HW_SUPPORTS_CONC_MON_RX_DECAP,
    IEEE80211_HW_DETECTS_COLOR_COLLISION,
    IEEE80211_HW_DISALLOW_PUNCTURING,
    IEEE80211_HW_HANDLES_QUIET_CSA,
    IEEE80211_HW_STRICT,
    IEEE80211_HW_SUPPORT_FAST_XMIT,
    IEEE80211_HW_TIMING_BEACON_ONLY,
    IEEE80211_HW_DEAUTH_NEED_MGD_TX_PREP,
    IEEE80211_HW_SUPPORTS_MULTI_BSSID,
    IEEE80211_HW_SUPPORTS_ONLY_HE_MULTI_BSSID,
    NUM_IEEE80211_HW_FLAGS
};

#define IEEE80211_MAX_RTS_THRESHOLD             2347

#define IEEE80211_CONF_CHANGE_LISTEN_INTERVAL   BIT(0)
#define IEEE80211_CONF_CHANGE_MONITOR           BIT(1)

enum ieee80211_smps_mode {
    IEEE80211_SMPS_AUTOMATIC = 0,
    IEEE80211_SMPS_OFF,
    IEEE80211_SMPS_STATIC,
    IEEE80211_SMPS_DYNAMIC,
    IEEE80211_SMPS_NUM_MODES,
};

enum ieee80211_ac_numbers {
    IEEE80211_AC_VO = 0,
    IEEE80211_AC_VI = 1,
    IEEE80211_AC_BE = 2,
    IEEE80211_AC_BK = 3,
};

enum ieee80211_roc_type {
    IEEE80211_ROC_TYPE_NORMAL = 0,
    IEEE80211_ROC_TYPE_MGMT_TX,
};

struct ieee80211_scan_ies {
    const u8 *ies[NUM_NL80211_BANDS];
    size_t len[NUM_NL80211_BANDS];
    const u8 *common_ies;
    size_t common_ie_len;
};

struct inet6_dev;
enum ieee80211_rssi_event_data {
    RSSI_EVENT_HIGH,
    RSSI_EVENT_LOW,
};
struct ieee80211_tdls_ch_sw_params {
    struct ieee80211_sta *sta;
    struct cfg80211_chan_def *chandef;
    u8 action_code;
    u32 status;
    u32 timestamp;
    u16 switch_time;
    u16 switch_timeout;
    struct sk_buff *tmpl_skb;
    u32 ch_sw_tm_ie;
};

enum ieee80211_chanctx_switch_mode {
    CHANCTX_SWMODE_REASSIGN_VIF,
    CHANCTX_SWMODE_SWAP_CONTEXTS,
};

struct ieee80211_vif_chanctx_switch {
    struct ieee80211_vif *vif;
    struct ieee80211_chanctx_conf *old_ctx;
    struct ieee80211_chanctx_conf *new_ctx;
    struct ieee80211_bss_conf *link_conf;
};

enum ieee80211_ampdu_mlme_action {
    IEEE80211_AMPDU_RX_START,
    IEEE80211_AMPDU_RX_STOP,
    IEEE80211_AMPDU_TX_START,
    IEEE80211_AMPDU_TX_STOP_CONT,
    IEEE80211_AMPDU_TX_STOP_FLUSH,
    IEEE80211_AMPDU_TX_STOP_FLUSH_CONT,
    IEEE80211_AMPDU_TX_OPERATIONAL,
};

struct ieee80211_ampdu_params {
    struct ieee80211_sta *sta;
    enum ieee80211_ampdu_mlme_action action;
    u16 tid;
    u16 ssn;
    u16 buf_size;
    bool amsdu;
    u16 timeout;
};

enum ieee80211_reconfig_type {
    IEEE80211_RECONFIG_TYPE_RESTART,
    IEEE80211_RECONFIG_TYPE_SUSPEND,
};

struct ieee80211_txq {
    struct ieee80211_vif *vif;
    struct ieee80211_sta *sta;
    u8 tid;
    u8 ac;
    u8 drv_priv[] __aligned(8);
};
#define IEEE80211_CONF_CHANGE_PS                BIT(2)
#define IEEE80211_CONF_CHANGE_POWER             BIT(3)
#define IEEE80211_CONF_CHANGE_CHANNEL           BIT(4)
#define IEEE80211_CONF_CHANGE_RETRY_LIMITS      BIT(5)
#define IEEE80211_CONF_CHANGE_IDLE              BIT(6)
#define IEEE80211_CONF_CHANGE_SMPS              BIT(7)

#define IEEE80211_CONF_PS                       BIT(1)
#define IEEE80211_CONF_IDLE                     BIT(2)
#define IEEE80211_CONF_MONITOR                  BIT(0)

#define BSS_CHANGED_ASSOC                       BIT_ULL(0)
#define BSS_CHANGED_ERP_CTS_PROT                BIT_ULL(1)
#define BSS_CHANGED_ERP_PREAMBLE                BIT_ULL(2)
#define BSS_CHANGED_ERP_SLOT                    BIT_ULL(3)
#define BSS_CHANGED_HT                          BIT_ULL(4)
#define BSS_CHANGED_BASIC_RATES                 BIT_ULL(5)
#define BSS_CHANGED_BEACON_INT                  BIT_ULL(6)
#define BSS_CHANGED_BSSID                       BIT_ULL(7)
#define BSS_CHANGED_BEACON                      BIT_ULL(8)
#define BSS_CHANGED_BEACON_ENABLED              BIT_ULL(9)
#define BSS_CHANGED_CQM                         BIT_ULL(10)
#define BSS_CHANGED_IBSS                        BIT_ULL(11)
#define BSS_CHANGED_ARP_FILTER                  BIT_ULL(12)
#define BSS_CHANGED_QOS                         BIT_ULL(13)
#define BSS_CHANGED_IDLE                        BIT_ULL(14)
#define BSS_CHANGED_SSID                        BIT_ULL(15)
#define BSS_CHANGED_AP_PROBE_RESP               BIT_ULL(16)
#define BSS_CHANGED_PS                          BIT_ULL(17)
#define BSS_CHANGED_TXPOWER                     BIT_ULL(18)
#define BSS_CHANGED_P2P_PS                      BIT_ULL(19)
#define BSS_CHANGED_BEACON_INFO                 BIT_ULL(20)
#define BSS_CHANGED_BANDWIDTH                   BIT_ULL(21)

#define FIF_ALLMULTI                            BIT(1)
#define FIF_FCSFAIL                             BIT(2)
#define FIF_PLCPFAIL                            BIT(3)
#define FIF_BCN_PRBRESP_PROMISC                 BIT(4)
#define FIF_CONTROL                             BIT(5)
#define FIF_OTHER_BSS                           BIT(6)
#define FIF_PSPOLL                              BIT(7)
#define FIF_PROBE_REQ                           BIT(8)

#define IEEE80211_TX_CTL_REQ_TX_STATUS          BIT(0)
#define IEEE80211_TX_CTL_ASSIGN_SEQ             BIT(1)
#define IEEE80211_TX_CTL_NO_ACK                 BIT(2)
#define IEEE80211_TX_CTL_CLEAR_PS_FILT          BIT(3)
#define IEEE80211_TX_CTL_FIRST_FRAGMENT         BIT(4)
#define IEEE80211_TX_CTL_AMPDU                  BIT(5)
#define IEEE80211_TX_CTL_INJECTED               BIT(6)
#define IEEE80211_TX_STAT_TX_FILTERED           BIT(7)
#define IEEE80211_TX_STAT_ACK                   BIT(8)
#define IEEE80211_TX_STAT_AMPDU                 BIT(9)
#define IEEE80211_TX_STAT_AMPDU_NO_BACK         BIT(10)
#define IEEE80211_TX_CTL_NO_PS_BUFFER           BIT(11)
#define IEEE80211_TX_CTL_MORE_FRAMES            BIT(12)
#define IEEE80211_TX_CTL_LDPC                   BIT(13)
#define IEEE80211_TX_CTL_STBC                   BIT(14)
#define IEEE80211_TX_CTL_TX_OFFCHAN             BIT(15)
#define IEEE80211_TX_CTL_USE_MINRATE            BIT(16)
#define IEEE80211_TX_CTL_RATE_CTRL_PROBE        BIT(17)
#define IEEE80211_TX_CTL_SEND_AFTER_DTIM        BIT(18)
#define IEEE80211_TX_CTL_HW_80211_ENCAP         BIT(19)
#define IEEE80211_TX_INTFL_DONT_ENCRYPT         BIT(20)
#define IEEE80211_TX_INTFL_MLME_CONN_TX         BIT(21)
#define IEEE80211_TX_CTL_NO_CCK_RATE            BIT(22)
#define IEEE80211_TX_STATUS_EOSP                BIT(23)
#define IEEE80211_LINK_UNSPECIFIED              0x0f

#define RX_FLAG_DECRYPTED                       BIT(0)
#define RX_FLAG_MMIC_STRIPPED                   BIT(1)
#define RX_FLAG_IV_STRIPPED                     BIT(2)
#define RX_FLAG_MMIC_ERROR                      BIT(3)
#define RX_FLAG_PN_VALIDATED                    BIT(4)
#define RX_FLAG_AMPDU_DETAILS                   BIT(5)
#define RX_FLAG_AMPDU_LAST_KNOWN                BIT(6)
#define RX_FLAG_AMPDU_IS_LAST                   BIT(7)
#define RX_FLAG_MACTIME_START                   BIT(8)
#define RX_FLAG_MACTIME_END                     BIT(9)
#define RX_FLAG_DUP_VALIDATED                   BIT(10)
#define RX_FLAG_NO_SIGNAL_VAL                   BIT(11)
#define RX_FLAG_8023                            BIT(12)
#define RX_FLAG_ICV_STRIPPED                    BIT(13)
#define RX_FLAG_MIC_STRIPPED                    BIT(14)
#define RX_FLAG_ONLY_MONITOR                    BIT(15)
#define RX_FLAG_AMPDU_EOF_BIT_KNOWN             BIT(16)
#define RX_FLAG_AMPDU_EOF_BIT                   BIT(17)
#define RX_FLAG_RADIOTAP_HE                     BIT(18)
#define RX_FLAG_RADIOTAP_HE_MU                  BIT(19)
#define RX_FLAG_RADIOTAP_LSIG                   BIT(20)
#define RX_FLAG_NO_PSDU                         BIT(21)

enum ieee80211_sta_state {
    IEEE80211_STA_NOTEXIST,
    IEEE80211_STA_NONE,
    IEEE80211_STA_AUTH,
    IEEE80211_STA_ASSOC,
    IEEE80211_STA_AUTHORIZED,
};

enum set_key_cmd { SET_KEY, DISABLE_KEY };
enum ieee80211_key_flags {
    IEEE80211_KEY_FLAG_GENERATE_IV     = BIT(1),
    IEEE80211_KEY_FLAG_GENERATE_MMIC   = BIT(2),
    IEEE80211_KEY_FLAG_PAIRWISE        = BIT(3),
    IEEE80211_KEY_FLAG_SW_MGMT_TX      = BIT(4),
    IEEE80211_KEY_FLAG_PUT_IV_SPACE    = BIT(5),
    IEEE80211_KEY_FLAG_RX_MGMT         = BIT(6),
    IEEE80211_KEY_FLAG_GENERATE_IV_MGMT = BIT(7),
    IEEE80211_KEY_FLAG_RESERVE_TAILROOM = BIT(8),
    IEEE80211_KEY_FLAG_PUT_MIC_SPACE   = BIT(9),
};

enum ieee80211_chanctx_change {
    IEEE80211_CHANCTX_CHANGE_WIDTH     = BIT(0),
    IEEE80211_CHANCTX_CHANGE_RX_CHAINS = BIT(1),
    IEEE80211_CHANCTX_CHANGE_RADAR     = BIT(2),
    IEEE80211_CHANCTX_CHANGE_MIN_WIDTH = BIT(3),
    IEEE80211_CHANCTX_CHANGE_CHANNEL   = BIT(4),
};

struct ieee80211_key_conf {
    atomic64_t tx_pn;
    u64 iv_pn;
    u32 cipher;
    u8 icv_len;
    u8 iv_len;
    u8 hw_key_idx;
    s8 keyidx;
    u16 flags;
    u8 keylen;
    s8 link_id;
    u8 key[];
};

struct ieee80211_tx_rate {
    s8 idx;
    u16 count:5, flags:11;
};

#define IEEE80211_TX_MAX_RATES 4
#define IEEE80211_TX_CTRL_PORT_CTRL_PROTO BIT(1)
#define IEEE80211_TX_CTRL_RATE_INJECT     BIT(3)
struct ieee80211_tx_info {
    u32 flags;
    u32 band;
    u8 hw_queue;
    u16 ack_frame_id;
    union {
        struct {
            struct ieee80211_tx_rate rates[IEEE80211_TX_MAX_RATES];
            s8 rts_cts_rate_idx;
            u8 use_rts:1;
            u8 use_cts_prot:1;
            u8 short_preamble:1;
            u8 skip_table:1;
            struct ieee80211_vif *vif;
            struct ieee80211_key_conf *hw_key;
            u32 flags;
        } control;
        struct {
            struct ieee80211_tx_rate rates[IEEE80211_TX_MAX_RATES];
            s32 ack_signal;
            u8 ampdu_ack_len;
            u8 ampdu_len;
            u8 antenna;
            u16 tx_time;
            bool is_valid_ack_signal;
            u32 flags;
            void *status_driver_data[2];
        } status;
        void *driver_data[5];
    };
};

static inline struct ieee80211_tx_info *IEEE80211_SKB_CB(struct sk_buff *skb) {
    return (struct ieee80211_tx_info *)skb->cb;
}

struct ieee80211_rx_status {
    u64 mactime;
    u64 boottime_ns;
    u32 device_timestamp;
    u32 ampdu_reference;
    u32 flag;
    u16 freq;
    u8 encoding;
    u8 enc_flags;
    u8 bw;
    u8 rate_idx;
    u8 nss;
    u8 rx_flags;
    u8 band;
    u8 antenna;
    s8 signal;
    u8 chains;
    s8 chain_signal[IEEE80211_MAX_CHAINS];
    ktime_t ack_tx_hwtstamp;
    u8 zero_length_psdu_type;
    u8 link_valid:1, link_id:4;
    u8 he_ru;
    u8 he_gi;
    u8 he_dcm;
    struct {
        u8 ru;
        u8 gi;
    } eht;
};

#define RX_FLAG_FAILED_FCS_CRC    BIT(28)
#define RX_FLAG_ALLOW_SAME_PN     BIT(29)
#define RX_FLAG_MACTIME_PLCP_START BIT(30)
#define RX_FLAG_RADIOTAP_TLV_AT_END BIT(31)

#define RX_ENC_FLAG_SHORTPRE      BIT(0)
#define RX_ENC_FLAG_SHORT_GI      BIT(1)
#define RX_ENC_FLAG_HT_GF         BIT(2)
#define RX_ENC_FLAG_LDPC          BIT(3)
#define RX_ENC_FLAG_STBC_SHIFT    4
#define RX_ENC_FLAG_STBC_MASK     (3 << 4)
#define RX_ENC_FLAG_BF            BIT(6)

#define RX_ENC_LEGACY             0
#define RX_ENC_HT                 1
#define RX_ENC_VHT                2
#define RX_ENC_HE                 3
#define RX_ENC_EHT                4

#define IEEE80211_TX_CTRL_MLO_LINK 0x00f0

static inline struct ieee80211_rx_status *IEEE80211_SKB_RXCB(struct sk_buff *skb) {
    return (struct ieee80211_rx_status *)skb->cb;
}

struct ieee80211_he_mu_edca_param_ac_rec {
    u8 aifsn;
    u8 ecw_min_max;
    u8 mu_edca_timer;
};

struct ieee80211_tx_queue_params {
    u16 txop;
    u16 cw_min;
    u16 cw_max;
    u8 aifs;
    bool acm;
    bool uapsd;
    bool mu_edca;
    struct ieee80211_he_mu_edca_param_ac_rec mu_edca_param_rec;
};

struct ieee80211_conf {
    u32 flags;
    int power_level;
    int dynamic_ps_timeout;
    u16 listen_interval;
    u8 ps_dtim_period;
    u8 long_frame_max_tx_count;
    u8 short_frame_max_tx_count;
    struct cfg80211_chan_def chandef;
};

struct ieee80211_chanctx_conf {
    struct cfg80211_chan_def def;
    struct cfg80211_chan_def min_def;
    u8 rx_chains_static;
    u8 rx_chains_dynamic;
    bool radar_enabled;
    u8 drv_priv[] __aligned(8);
};

struct ieee80211_bss_conf {
    const u8 *bssid;
    u8 addr[ETH_ALEN];
    u16 aid;
    bool assoc;
    bool ibss_joined;
    bool use_cts_prot;
    bool use_short_preamble;
    bool use_short_slot;
    bool enable_beacon;
    u16 beacon_int;
    u8 dtim_period;
    u32 basic_rates;
    u64 sync_tsf;
    u32 sync_device_ts;
    u8 sync_dtim_count;
    bool qos;
    bool twt_requester;
    struct cfg80211_chan_def chandef;
    struct ieee80211_chanctx_conf *chanctx_conf;
    u8 ssid[IEEE80211_MAX_SSID_LEN];
    size_t ssid_len;
    bool hidden_ssid;
    int txpower;
    u8 he_bss_color_color;
    bool he_bss_color_enabled;
    struct {
        u8 color;
        bool enabled;
        bool partial;
    } he_bss_color;
    u16 ht_operation_mode;
    bool he_support;
    bool eht_support;
    u8 link_id;
    bool nss_ap_isolate;
    bool csa_active;
    bool twt_responder;
    bool twt_protected;
    bool twt_broadcast;
    bool ftm_responder;
    u8 htc_trig_based_pkt_ext;
    bool uora_exists;
    u8 uora_ocw_range;
    u16 eht_puncturing;
    u16 frame_time_rts_th;
    s32 cqm_rssi_thold;
    u32 cqm_rssi_hyst;
    bool nontransmitted;
    u8 transmitter_bssid[ETH_ALEN];
    u8 bssid_indicator;
    u8 bssid_index;
    struct ieee80211_ftm_responder_params *ftmr_params;
    struct ieee80211_p2p_noa_attr p2p_noa_attr;
    bool ema_ap;
    u8 profile_periodicity;
    struct ieee80211_rate *beacon_rate;
    struct cfg80211_bitrate_mask beacon_tx_rate;
    struct ieee80211_vif *vif;
    struct {
        u8 membership[WLAN_MEMBERSHIP_LEN];
        u8 position[WLAN_USER_POSITION_LEN];
    } mu_group;
    bool mu_mimo_owner;
};

struct ieee80211_vif_cfg {
    bool assoc;
    u16 aid;
    bool ibss_joined;
    bool ps;
    bool idle;
    int arp_addr_cnt;
    u32 arp_addr_list[4];
    u8 ssid[IEEE80211_MAX_SSID_LEN];
    size_t ssid_len;
    u8 ap_addr[ETH_ALEN];
    u16 eml_cap;
    bool emlsr_active;
    u16 eml_med_sync_delay;
};

struct ieee80211_vif {
    enum nl80211_iftype type;
    struct ieee80211_bss_conf bss_conf;
    struct ieee80211_vif_cfg cfg;
    struct wireless_dev wdev;
    u8 addr[ETH_ALEN];
    bool p2p;
    bool csa_active;
    bool probe_req_reg;
    u8 cab_queue;
    u8 hw_queue[IEEE80211_NUM_ACS];
    u16 active_links;
    u16 valid_links;
    u32 driver_flags;
    struct ieee80211_bss_conf *link_conf[IEEE80211_MLD_MAX_NUM_LINKS];
    u8 drv_priv[] __aligned(8);
};

struct ieee80211_link_sta {
    u8 addr[ETH_ALEN];
    u8 link_id;
    u32 supp_rates[NUM_NL80211_BANDS];
    struct ieee80211_sta_ht_cap ht_cap;
    struct ieee80211_sta_vht_cap vht_cap;
    struct ieee80211_sta_he_cap he_cap;
    struct ieee80211_he_6ghz_capa he_6ghz_capa;
    struct ieee80211_sta_eht_cap eht_cap;
    u8 rx_nss;
    u8 bandwidth;
    u8 smps_mode;
    u16 max_amsdu_len;
    struct {
        u16 max_amsdu_len;
        u16 max_rc_amsdu_len;
        u16 max_tid_amsdu_len[IEEE80211_NUM_TIDS];
    } agg;
};

struct ieee80211_sta {
    u32 supp_rates[NUM_NL80211_BANDS];
    u8 addr[ETH_ALEN];
    u16 aid;
    struct ieee80211_sta_ht_cap ht_cap;
    struct ieee80211_sta_vht_cap vht_cap;
    struct ieee80211_sta_he_cap he_cap;
    bool wme;
    bool mfp;
    u8 max_amsdu_subframes;
    u16 max_amsdu_len;
    u8 rx_nss;
    u8 bandwidth;
    bool tdls;
    bool tdls_initiator;
    u8 max_sp;
    u8 uapsd_queues;
    struct ieee80211_txq *txq[IEEE80211_NUM_TIDS + 1];
    u16 valid_links;
    struct ieee80211_link_sta deflink;
    struct ieee80211_link_sta *cur;
    struct ieee80211_link_sta __rcu *link[IEEE80211_MLD_MAX_NUM_LINKS];
    u8 drv_priv[] __aligned(8);
};

struct ieee80211_hw {
    struct ieee80211_conf conf;
    struct wiphy *wiphy;
    const struct ieee80211_ops *ops;
    const char *rate_control_algorithm;
    void *priv;
    DECLARE_BITMAP(flags, NUM_IEEE80211_HW_FLAGS);
    netdev_features_t netdev_features;
    unsigned int extra_tx_headroom;
    unsigned int extra_beacon_tailroom;
    int vif_data_size;
    int sta_data_size;
    int chanctx_data_size;
    int txq_data_size;
    u16 queues;
    u16 max_listen_interval;
    s8 max_signal;
    u8 max_rates;
    u8 max_report_rates;
    u8 max_rate_tries;
    u8 max_rx_aggregation_subframes;
    u8 max_tx_aggregation_subframes;
    u8 max_tx_fragments;
    u8 offchannel_tx_hw_queue;
    u8 uapsd_queues;
    u8 uapsd_max_sp_len;
    u16 max_mtu;
    u8 radiotap_mcs_details;
    u16 radiotap_vht_details;
    struct {
        u8 units_pos;
        u16 accuracy;
    } radiotap_timestamp;
};

#define IEEE80211_INVAL_HW_QUEUE 0xff

struct ieee80211_tx_rate_control {
    struct ieee80211_hw *hw;
    struct ieee80211_supported_band *sband;
    struct ieee80211_bss_conf *bss_conf;
    struct sk_buff *skb;
    struct ieee80211_tx_rate reported_rate;
    u32 rate_idx_mask;
    bool rts;
    bool short_preamble;
    u8 max_rate_tries;
    bool skip_table;
};

struct ieee80211_tx_control {
    struct ieee80211_sta *sta;
};

struct ieee80211_scan_request {
    struct ieee80211_scan_ies ies;
    /* Keep last: req ends with flexible array channels[] */
    struct cfg80211_scan_request req;
};

enum sta_notify_cmd {
    STA_NOTIFY_SLEEP,
    STA_NOTIFY_AWAKE,
};

struct ieee80211_prep_tx_info {
    u16 duration;
    bool success;
    bool was_assoc;
    int link_id;
};

struct ieee80211_channel_switch {
    u64 timestamp;
    u32 device_timestamp;
    bool block_tx;
    struct cfg80211_chan_def chandef;
    u8 count;
    u32 delay;
};

enum ieee80211_mlme_event_data {
    AUTH_EVENT,
    ASSOC_EVENT,
    DEAUTH_RX_EVENT,
    DEAUTH_TX_EVENT,
};

enum ieee80211_mlme_event_status {
    MLME_SUCCESS,
    MLME_DENIED,
    MLME_TIMEOUT,
};

struct ieee80211_mlme_event {
    enum ieee80211_mlme_event_data data;
    enum ieee80211_mlme_event_status status;
    u16 reason;
};

enum ieee80211_event_type {
    RSSI_EVENT,
    MLME_EVENT,
    BAR_RX_EVENT,
    BA_FRAME_TIMEOUT,
};

struct ieee80211_event {
    enum ieee80211_event_type type;
    union {
        struct ieee80211_mlme_event mlme;
        struct {
            int status;
        } rssi;
        struct {
            struct ieee80211_sta *sta;
            u16 tid;
            u16 ssn;
        } ba;
    } u;
};

struct ieee80211_ops {
    void (*tx)(struct ieee80211_hw *hw, struct ieee80211_tx_control *control, struct sk_buff *skb);
    int  (*start)(struct ieee80211_hw *hw);
    void (*stop)(struct ieee80211_hw *hw);
    int  (*add_interface)(struct ieee80211_hw *hw, struct ieee80211_vif *vif);
    void (*remove_interface)(struct ieee80211_hw *hw, struct ieee80211_vif *vif);
    int  (*config)(struct ieee80211_hw *hw, u32 changed);
    void (*bss_info_changed)(struct ieee80211_hw *hw, struct ieee80211_vif *vif, struct ieee80211_bss_conf *info, u64 changed);
    int  (*hw_scan)(struct ieee80211_hw *hw, struct ieee80211_vif *vif, struct ieee80211_scan_request *req);
    void (*cancel_hw_scan)(struct ieee80211_hw *hw, struct ieee80211_vif *vif);
    int  (*set_key)(struct ieee80211_hw *hw, enum set_key_cmd cmd, struct ieee80211_vif *vif, struct ieee80211_sta *sta, struct ieee80211_key_conf *key);
    int  (*sta_state)(struct ieee80211_hw *hw, struct ieee80211_vif *vif, struct ieee80211_sta *sta, enum ieee80211_sta_state old_state, enum ieee80211_sta_state new_state);
    void (*configure_filter)(struct ieee80211_hw *hw, unsigned int changed_flags, unsigned int *total_flags, u64 multicast);
    int  (*conf_tx)(struct ieee80211_hw *hw, struct ieee80211_vif *vif, unsigned int link_id, u16 ac, const struct ieee80211_tx_queue_params *params);
    int  (*add_chanctx)(struct ieee80211_hw *hw, struct ieee80211_chanctx_conf *ctx);
    void (*remove_chanctx)(struct ieee80211_hw *hw, struct ieee80211_chanctx_conf *ctx);
    void (*change_chanctx)(struct ieee80211_hw *hw, struct ieee80211_chanctx_conf *ctx, u32 changed);
    int  (*assign_vif_chanctx)(struct ieee80211_hw *hw, struct ieee80211_vif *vif, struct ieee80211_bss_conf *link_conf, struct ieee80211_chanctx_conf *ctx);
    void (*unassign_vif_chanctx)(struct ieee80211_hw *hw, struct ieee80211_vif *vif, struct ieee80211_bss_conf *link_conf, struct ieee80211_chanctx_conf *ctx);
    void (*flush)(struct ieee80211_hw *hw, struct ieee80211_vif *vif, u32 queues, bool drop);
    void (*wake_tx_queue)(struct ieee80211_hw *hw, struct ieee80211_txq *txq);
    int  (*ampdu_action)(struct ieee80211_hw *hw, struct ieee80211_vif *vif, struct ieee80211_ampdu_params *params);
    int  (*get_antenna)(struct ieee80211_hw *hw, u32 *tx_ant, u32 *rx_ant);
    void (*reconfig_complete)(struct ieee80211_hw *hw, enum ieee80211_reconfig_type reconfig_type);
    u64  (*prepare_multicast)(struct ieee80211_hw *hw, struct netdev_hw_addr_list *mc_list);
    void (*config_iface_filter)(struct ieee80211_hw *hw, struct ieee80211_vif *vif, unsigned int filter_flags, unsigned int changed_flags);
    void (*link_info_changed)(struct ieee80211_hw *hw, struct ieee80211_vif *vif, struct ieee80211_bss_conf *info, u64 changed);
    void (*vif_cfg_changed)(struct ieee80211_hw *hw, struct ieee80211_vif *vif, u64 changed);
    void (*sta_pre_rcu_remove)(struct ieee80211_hw *hw, struct ieee80211_vif *vif, struct ieee80211_sta *sta);
    void (*sta_notify)(struct ieee80211_hw *hw, struct ieee80211_vif *vif, enum sta_notify_cmd cmd, struct ieee80211_sta *sta);
    void (*allow_buffered_frames)(struct ieee80211_hw *hw, struct ieee80211_sta *sta, u16 tids, int num_frames, enum ieee80211_frame_release_type reason, bool more_data);
    void (*release_buffered_frames)(struct ieee80211_hw *hw, struct ieee80211_sta *sta, u16 tids, int num_frames, enum ieee80211_frame_release_type reason, bool more_data);
    int  (*set_rts_threshold)(struct ieee80211_hw *hw, u32 value);
    void (*sta_rc_update)(struct ieee80211_hw *hw, struct ieee80211_vif *vif, struct ieee80211_sta *sta, u32 changed);
    void (*mgd_prepare_tx)(struct ieee80211_hw *hw, struct ieee80211_vif *vif, struct ieee80211_prep_tx_info *info);
    void (*mgd_complete_tx)(struct ieee80211_hw *hw, struct ieee80211_vif *vif, struct ieee80211_prep_tx_info *info);
    void (*mgd_protect_tdls_discover)(struct ieee80211_hw *hw, struct ieee80211_vif *vif);
    void (*flush_sta)(struct ieee80211_hw *hw, struct ieee80211_vif *vif, struct ieee80211_sta *sta);
    int  (*sched_scan_start)(struct ieee80211_hw *hw, struct ieee80211_vif *vif, struct cfg80211_sched_scan_request *req, struct ieee80211_scan_ies *ies);
    int  (*sched_scan_stop)(struct ieee80211_hw *hw, struct ieee80211_vif *vif);
    void (*update_tkip_key)(struct ieee80211_hw *hw, struct ieee80211_vif *vif, struct ieee80211_key_conf *conf, struct ieee80211_sta *sta, u32 iv32, u16 *phase1key);
    int  (*remain_on_channel)(struct ieee80211_hw *hw, struct ieee80211_vif *vif, struct ieee80211_channel *chan, int duration, enum ieee80211_roc_type type);
    int  (*cancel_remain_on_channel)(struct ieee80211_hw *hw, struct ieee80211_vif *vif);
    int  (*switch_vif_chanctx)(struct ieee80211_hw *hw, struct ieee80211_vif_chanctx_switch *vifs, int n_vifs, enum ieee80211_chanctx_switch_mode mode);
    int  (*start_ap)(struct ieee80211_hw *hw, struct ieee80211_vif *vif, struct ieee80211_bss_conf *link_conf);
    void (*stop_ap)(struct ieee80211_hw *hw, struct ieee80211_vif *vif, struct ieee80211_bss_conf *link_conf);
    int  (*join_ibss)(struct ieee80211_hw *hw, struct ieee80211_vif *vif);
    void (*leave_ibss)(struct ieee80211_hw *hw, struct ieee80211_vif *vif);
    int  (*tx_last_beacon)(struct ieee80211_hw *hw);
    int  (*set_tim)(struct ieee80211_hw *hw, struct ieee80211_sta *sta, bool set);
    void (*channel_switch)(struct ieee80211_hw *hw, struct ieee80211_vif *vif, struct ieee80211_channel_switch *chsw);
    int  (*pre_channel_switch)(struct ieee80211_hw *hw, struct ieee80211_vif *vif, struct ieee80211_channel_switch *chsw);
    int  (*post_channel_switch)(struct ieee80211_hw *hw, struct ieee80211_vif *vif);
    void (*abort_channel_switch)(struct ieee80211_hw *hw, struct ieee80211_vif *vif);
    void (*channel_switch_rx_beacon)(struct ieee80211_hw *hw, struct ieee80211_vif *vif, struct ieee80211_channel_switch *chsw);
    int  (*tdls_channel_switch)(struct ieee80211_hw *hw, struct ieee80211_vif *vif, struct ieee80211_sta *sta, u8 oper_class, struct cfg80211_chan_def *chandef, struct sk_buff *tmpl_skb, u32 ch_sw_tm_ie);
    void (*tdls_cancel_channel_switch)(struct ieee80211_hw *hw, struct ieee80211_vif *vif, struct ieee80211_sta *sta);
    void (*tdls_recv_channel_switch)(struct ieee80211_hw *hw, struct ieee80211_vif *vif, struct ieee80211_tdls_ch_sw_params *params);
    void (*event_callback)(struct ieee80211_hw *hw, struct ieee80211_vif *vif, const struct ieee80211_event *event);
    void (*sync_rx_queues)(struct ieee80211_hw *hw);
    int  (*get_survey)(struct ieee80211_hw *hw, int idx, struct survey_info *survey);
    void (*sta_statistics)(struct ieee80211_hw *hw, struct ieee80211_vif *vif, struct ieee80211_sta *sta, struct station_info *sinfo);
    int  (*get_ftm_responder_stats)(struct ieee80211_hw *hw, struct ieee80211_vif *vif, struct cfg80211_ftm_responder_stats *ftm_stats);
    int  (*start_pmsr)(struct ieee80211_hw *hw, struct ieee80211_vif *vif, struct cfg80211_pmsr_request *request);
    void (*abort_pmsr)(struct ieee80211_hw *hw, struct ieee80211_vif *vif, struct cfg80211_pmsr_request *request);
    int  (*set_hw_timestamp)(struct ieee80211_hw *hw, struct ieee80211_vif *vif, struct cfg80211_set_hw_timestamp *hwts);
    int  (*change_vif_links)(struct ieee80211_hw *hw, struct ieee80211_vif *vif, u16 old_links, u16 new_links, struct ieee80211_bss_conf *old[IEEE80211_MLD_MAX_NUM_LINKS]);
    int  (*change_sta_links)(struct ieee80211_hw *hw, struct ieee80211_vif *vif, struct ieee80211_sta *sta, u16 old_links, u16 new_links);
    bool (*can_aggregate_in_amsdu)(struct ieee80211_hw *hw, struct sk_buff *head, struct sk_buff *skb);
};

#define ieee80211_hw_set(hw, flg)   set_bit(IEEE80211_HW_##flg, (hw)->flags)
#define ieee80211_hw_check(hw, flg) test_bit(IEEE80211_HW_##flg, (hw)->flags)
static inline void SET_IEEE80211_DEV(struct ieee80211_hw *hw, struct device *dev) {
    hw->wiphy->dev = *dev;
}
static inline void SET_IEEE80211_PERM_ADDR(struct ieee80211_hw *hw, const u8 *addr) {
    memcpy(hw->wiphy->perm_addr, addr, ETH_ALEN);
}

struct ieee80211_hw *ieee80211_alloc_hw(size_t priv_data_len, const struct ieee80211_ops *ops);
void ieee80211_free_hw(struct ieee80211_hw *hw);
int  ieee80211_register_hw(struct ieee80211_hw *hw);
void ieee80211_unregister_hw(struct ieee80211_hw *hw);
void ieee80211_rx_napi(struct ieee80211_hw *hw, struct ieee80211_sta *sta, struct sk_buff *skb, struct napi_struct *napi);
void ieee80211_tx_status_irqsafe(struct ieee80211_hw *hw, struct sk_buff *skb);
void ieee80211_tx_status_skb(struct ieee80211_hw *hw, struct sk_buff *skb);
void ieee80211_scan_completed(struct ieee80211_hw *hw, struct cfg80211_scan_info *info);
void ieee80211_wake_queues(struct ieee80211_hw *hw);
void ieee80211_stop_queues(struct ieee80211_hw *hw);
void ieee80211_wake_queue(struct ieee80211_hw *hw, int queue);
void ieee80211_stop_queue(struct ieee80211_hw *hw, int queue);
void ieee80211_restart_hw(struct ieee80211_hw *hw);

static inline void ieee80211_rx_irqsafe(struct ieee80211_hw *hw, struct sk_buff *skb) {
    ieee80211_rx_napi(hw, NULL, skb, NULL);
}

static inline const struct ieee80211_sta_he_cap *
ieee80211_get_he_iftype_cap_vif(const struct ieee80211_supported_band *sband,
                                const struct ieee80211_vif *vif) {
    (void)vif;
    if (!sband || !sband->iftype_data || sband->n_iftype_data == 0) return NULL;
    return &sband->iftype_data[0].he_cap;
}

static inline const struct ieee80211_sta_eht_cap *
ieee80211_get_eht_iftype_cap_vif(const struct ieee80211_supported_band *sband,
                                 const struct ieee80211_vif *vif) {
    (void)vif;
    if (!sband || !sband->iftype_data || sband->n_iftype_data == 0) return NULL;
    return &sband->iftype_data[0].eht_cap;
}

static inline void ieee80211_disconnect(struct ieee80211_vif *vif, bool wait) {
    (void)vif; (void)wait;
}

#define IEEE80211_IFACE_ITER_NORMAL              0
#define IEEE80211_IFACE_ITER_RESUME_ALL          BIT(0)
#define IEEE80211_IFACE_ITER_ACTIVE              BIT(1)
#define IEEE80211_IFACE_SKIP_SDATA_NOT_IN_DRIVER BIT(2)

#define for_each_vif_active_link(vif, link, link_id) \
    for ((link_id) = 0; (link_id) < IEEE80211_MLD_MAX_NUM_LINKS; (link_id)++) \
        if (((link) = (vif)->link_conf[link_id]) != NULL)

void ieee80211_iterate_interfaces(struct ieee80211_hw *hw, u32 iter_flags,
                                  void (*iterator)(void *data, u8 *mac, struct ieee80211_vif *vif),
                                  void *data);

static inline void ieee80211_iterate_active_interfaces_atomic(
    struct ieee80211_hw *hw, u32 iter_flags,
    void (*iterator)(void *data, u8 *mac, struct ieee80211_vif *vif),
    void *data) {
    ieee80211_iterate_interfaces(hw, iter_flags | IEEE80211_IFACE_ITER_ACTIVE, iterator, data);
}

static inline void ieee80211_iterate_active_interfaces(
    struct ieee80211_hw *hw, u32 iter_flags,
    void (*iterator)(void *data, u8 *mac, struct ieee80211_vif *vif),
    void *data) {
    ieee80211_iterate_interfaces(hw, iter_flags | IEEE80211_IFACE_ITER_ACTIVE, iterator, data);
}

static inline void ieee80211_connection_loss(struct ieee80211_vif *vif) { (void)vif; }

static inline struct ieee80211_sta *ieee80211_find_sta_by_ifaddr(
    struct ieee80211_hw *hw, const u8 *addr, const u8 *localaddr) {
    (void)hw; (void)addr; (void)localaddr;
    return NULL;
}

#define link_sta_dereference_protected(sta, link_id) ((sta)->link[(link_id)])
#define link_conf_dereference_protected(vif, link_id) ((vif)->link_conf[(link_id)])
#define link_sta_dereference_check(sta, link_id) ((sta)->link[(link_id)])
#define link_conf_dereference_check(vif, link_id) ((vif)->link_conf[(link_id)])

enum ieee80211_sta_rc_changed {
    IEEE80211_RC_BW_CHANGED         = BIT(0),
    IEEE80211_RC_SMPS_CHANGED       = BIT(1),
    IEEE80211_RC_SUPP_RATES_CHANGED = BIT(2),
    IEEE80211_RC_NSS_CHANGED        = BIT(3),
};

static inline int ieee80211_reserve_tid(struct ieee80211_sta *sta, u8 tid) {
    (void)sta; (void)tid; return 0;
}
static inline void ieee80211_unreserve_tid(struct ieee80211_sta *sta, u8 tid) {
    (void)sta; (void)tid;
}

static inline bool ieee80211_vif_is_mld(const struct ieee80211_vif *vif) {
    return vif && vif->valid_links != 0;
}

static inline struct wireless_dev *ieee80211_vif_to_wdev(struct ieee80211_vif *vif) {
    return vif ? &vif->wdev : NULL;
}

static inline enum nl80211_iftype ieee80211_vif_type_p2p(const struct ieee80211_vif *vif) {
    if (vif->p2p) {
        if (vif->type == NL80211_IFTYPE_STATION) return NL80211_IFTYPE_P2P_CLIENT;
        if (vif->type == NL80211_IFTYPE_AP) return NL80211_IFTYPE_P2P_GO;
    }
    return vif->type;
}

static inline struct ieee80211_hw *wiphy_to_ieee80211_hw(struct wiphy *wiphy) {
    return wiphy ? (struct ieee80211_hw *)wiphy->lkpi_hw : NULL;
}

static inline void ieee80211_iter_keys_rcu(struct ieee80211_hw *hw,
                                           struct ieee80211_vif *vif,
                                           void (*iter)(struct ieee80211_hw *, struct ieee80211_vif *, struct ieee80211_sta *, struct ieee80211_key_conf *, void *),
                                           void *iter_data) {
    (void)hw; (void)vif; (void)iter; (void)iter_data;
}

static inline void ieee80211_request_smps(struct ieee80211_vif *vif, unsigned int link_id, enum ieee80211_smps_mode smps_mode) {
    (void)vif; (void)link_id; (void)smps_mode;
}

#define IEEE80211_VIF_BEACON_FILTER      BIT(0)
#define IEEE80211_VIF_SUPPORTS_CQM_RSSI  BIT(1)
#define IEEE80211_VIF_SUPPORTS_UAPSD     BIT(2)
#define IEEE80211_VIF_GET_NOA_UPDATE     BIT(3)
#define IEEE80211_VIF_DISABLE_SMPS_OVERRIDE BIT(4)

static inline void ieee80211_free_txskb(struct ieee80211_hw *hw, struct sk_buff *skb) {
    (void)hw;
    kfree_skb(skb);
}

#define for_each_sta_active_link(vif, sta, link_sta, link_id) \
    for ((link_id) = 0; (link_id) < IEEE80211_MLD_MAX_NUM_LINKS; (link_id)++) \
        if ((((vif)->active_links == 0 && (link_id) == 0) || ((vif)->active_links & BIT(link_id))) && \
            ((link_sta) = ((sta)->link[link_id] ? (sta)->link[link_id] : &(sta)->deflink)) != NULL)

struct ieee80211_tx_status {
    struct ieee80211_sta *sta;
    struct ieee80211_tx_info *info;
    struct sk_buff *skb;
    ktime_t ack_hwtstamp;
};

struct ieee80211_ftm_responder_params {
    const u8 *lci;
    size_t lci_len;
    const u8 *civicloc;
    size_t civicloc_len;
};

#define BSS_CHANGED_EHT_PUNCTURING BIT(26)
#define BSS_CHANGED_HE_BSS_COLOR   BIT(27)
#define BSS_CHANGED_FTM_RESPONDER  BIT(28)
#define BSS_CHANGED_MU_GROUPS      BIT(29)

static inline void ieee80211_tdls_oper_request(struct ieee80211_vif *vif, const u8 *peer,
                                               enum nl80211_tdls_operation oper,
                                               u16 reason_code, gfp_t gfp) {
    (void)vif; (void)peer; (void)oper; (void)reason_code; (void)gfp;
}

static inline void ieee80211_sta_recalc_aggregates(struct ieee80211_sta *sta) { (void)sta; }

static inline void ieee80211_tx_status_ext(struct ieee80211_hw *hw, struct ieee80211_tx_status *status) {
    if (status && status->skb) ieee80211_tx_status_skb(hw, status->skb);
}

enum ieee80211_sta_rx_bandwidth {
    IEEE80211_STA_RX_BW_20 = 0,
    IEEE80211_STA_RX_BW_40,
    IEEE80211_STA_RX_BW_80,
    IEEE80211_STA_RX_BW_160,
    IEEE80211_STA_RX_BW_320,
};

static inline void ieee80211_cqm_rssi_notify(struct ieee80211_vif *vif,
                                             enum nl80211_cqm_rssi_threshold_event rssi_event,
                                             s32 rssi_level, gfp_t gfp) {
    (void)vif; (void)rssi_event; (void)rssi_level; (void)gfp;
}

static inline struct ieee80211_sta *ieee80211_find_sta(struct ieee80211_vif *vif, const u8 *addr) {
    (void)vif; (void)addr;
    return NULL;
}

static inline void ieee80211_iterate_stations_atomic(struct ieee80211_hw *hw,
    void (*iterator)(void *data, struct ieee80211_sta *sta), void *data) {
    (void)hw; (void)iterator; (void)data;
}

static inline void ieee80211_mark_rx_ba_filtered_frames(struct ieee80211_sta *sta, u8 tid, u16 ssn, u64 bitmap, u16 received_mpdus) {
    (void)sta; (void)tid; (void)ssn; (void)bitmap; (void)received_mpdus;
}

static inline void ieee80211_sched_scan_results(struct ieee80211_hw *hw) { (void)hw; }
static inline void ieee80211_sched_scan_stopped(struct ieee80211_hw *hw) { (void)hw; }
static inline void ieee80211_remain_on_channel_expired(struct ieee80211_hw *hw) { (void)hw; }
static inline void ieee80211_rx_ba_timer_expired(struct ieee80211_vif *vif, const u8 *addr, unsigned int tid) { (void)vif; (void)addr; (void)tid; }
static inline bool ieee80211_beacon_cntdwn_is_complete(struct ieee80211_vif *vif) { (void)vif; return true; }
static inline void ieee80211_csa_finish(struct ieee80211_vif *vif) { (void)vif; }
static inline int ieee80211_start_tx_ba_session(struct ieee80211_sta *sta, u16 tid, u16 timeout) { (void)sta; (void)tid; (void)timeout; return 0; }
static inline int ieee80211_stop_tx_ba_session(struct ieee80211_sta *sta, u16 tid) { (void)sta; (void)tid; return 0; }
static inline unsigned int ieee80211_get_vht_max_nss(struct ieee80211_vht_cap *cap, enum ieee80211_vht_chanwidth bw, int mcs, bool ext_nss_bw_capable, unsigned int max_vht_nss) {
    (void)cap; (void)bw; (void)mcs; (void)ext_nss_bw_capable; return max_vht_nss;
}
static inline void ieee80211_key_mic_failure(struct ieee80211_key_conf *key) { (void)key; }
static inline void ieee80211_key_replay(struct ieee80211_key_conf *key) { (void)key; }
static inline size_t ieee80211_ie_split(const u8 *ies, size_t ielen, const u8 *ids, int n_ids, size_t offset) {
    (void)ies; (void)ids; (void)n_ids; (void)offset; return ielen;
}
static inline void ieee80211_chswitch_done(struct ieee80211_vif *vif, bool success) { (void)vif; (void)success; }

struct ieee80211_mutable_offsets {
    u16 tim_offset;
    u16 tim_length;
    u16 cntdwn_counter_offs[2];
};

static inline struct sk_buff *ieee80211_beacon_get_template(struct ieee80211_hw *hw,
                                                            struct ieee80211_vif *vif,
                                                            struct ieee80211_mutable_offsets *offs,
                                                            unsigned int link_id) {
    (void)hw; (void)vif; (void)offs; (void)link_id;
    return NULL;
}

static inline bool ieee80211_action_contains_tpc(struct sk_buff *skb) { (void)skb; return false; }
static inline void ieee80211_ready_on_channel(struct ieee80211_hw *hw) { (void)hw; }
static inline void ieee80211_iter_keys(struct ieee80211_hw *hw, struct ieee80211_vif *vif,
                                       void (*iter)(struct ieee80211_hw *hw, struct ieee80211_vif *vif,
                                                    struct ieee80211_sta *sta, struct ieee80211_key_conf *key, void *data),
                                       void *iter_data) {
    (void)hw; (void)vif; (void)iter; (void)iter_data;
}

#define IEEE80211_TX_RC_VHT_MCS                 BIT(8)
#define IEEE80211_TX_RC_MCS                     BIT(4)
#define IEEE80211_TX_RC_GREEN_FIELD             BIT(5)
#define IEEE80211_TX_RC_40_MHZ_WIDTH            BIT(6)
#define IEEE80211_TX_RC_DUP_DATA                BIT(7)
#define IEEE80211_TX_RC_SHORT_GI                BIT(9)
#define IEEE80211_TX_RC_80_MHZ_WIDTH            BIT(10)
#define IEEE80211_TX_RC_160_MHZ_WIDTH           BIT(11)
#define IEEE80211_TX_RC_USE_SHORT_PREAMBLE      BIT(1)
#define IEEE80211_TX_RC_USE_RTS_CTS             BIT(2)
#define IEEE80211_TX_RC_USE_CTS_PROTECT         BIT(3)
#define IEEE80211_AMPDU_TX_START_IMMEDIATE      0
#define IEEE80211_AMPDU_TX_START_DELAY_ADDBA    1

#define IEEE80211_MAX_PN_LEN 16

struct ieee80211_key_seq {
    union {
        struct {
            u32 iv32;
            u16 iv16;
        } tkip;
        struct {
            u8 pn[6];
        } ccmp;
        struct {
            u8 pn[6];
        } aes_cmac;
        struct {
            u8 pn[6];
        } gcmp;
        struct {
            u8 seq[IEEE80211_MAX_PN_LEN];
            int seq_len;
        } hw;
    };
};

#define RATE_CTRL_CAPA_VHT_EXT_NSS_BW BIT(0)

struct dentry;
struct rate_control_ops {
    const char *name;
    void *(*alloc)(struct ieee80211_hw *hw);
    void (*free)(void *priv);
    void *(*alloc_sta)(void *priv, struct ieee80211_sta *sta, gfp_t gfp);
    void (*rate_init)(void *priv, struct ieee80211_supported_band *sband,
                      struct cfg80211_chan_def *chandef,
                      struct ieee80211_sta *sta, void *priv_sta);
    void (*rate_update)(void *priv, struct ieee80211_supported_band *sband,
                        struct cfg80211_chan_def *chandef,
                        struct ieee80211_sta *sta, void *priv_sta,
                        u32 changed);
    void (*free_sta)(void *priv, struct ieee80211_sta *sta, void *priv_sta);
    void (*tx_status)(void *priv, struct ieee80211_supported_band *sband,
                      struct ieee80211_sta *sta, void *priv_sta,
                      struct sk_buff *skb);
    void (*get_rate)(void *priv, struct ieee80211_sta *sta, void *priv_sta,
                     struct ieee80211_tx_rate_control *txrc);
    void (*add_sta_debugfs)(void *priv, void *priv_sta, struct dentry *dir);
    u32 capa;
};

static inline int ieee80211_rate_control_register(const struct rate_control_ops *ops) { (void)ops; return 0; }
static inline void ieee80211_rate_control_unregister(const struct rate_control_ops *ops) { (void)ops; }
static inline void ieee80211_get_tkip_rx_p1k(struct ieee80211_key_conf *keyconf, const u8 *ta, u32 iv32, u16 *p1k) {
    (void)keyconf; (void)ta; (void)iv32; memset(p1k, 0, 10);
}
static inline void ieee80211_sta_eosp(struct ieee80211_sta *sta) { (void)sta; }

static inline void ieee80211_beacon_loss(struct ieee80211_vif *vif) { (void)vif; }
static inline void ieee80211_stop_tx_ba_cb_irqsafe(struct ieee80211_vif *vif, const u8 *ra, u16 tid) {
    (void)vif; (void)ra; (void)tid;
}
static inline void ieee80211_get_key_rx_seq(struct ieee80211_key_conf *key, int tid, struct ieee80211_key_seq *seq) {
    (void)key; (void)tid; memset(seq, 0, sizeof(*seq));
}

static inline u8 ieee80211_rate_get_vht_mcs(const struct ieee80211_tx_rate *rate) {
    return (u8)(rate->idx & 0xf);
}
static inline u8 ieee80211_rate_get_vht_nss(const struct ieee80211_tx_rate *rate) {
    return (u8)(((rate->idx >> 4) & 0x7) + 1);
}
static inline u8 ieee80211_beacon_update_cntdwn(struct ieee80211_vif *vif) {
    (void)vif; return 0;
}
static inline void ieee80211_stop_rx_ba_session(struct ieee80211_vif *vif, u16 ba_rx_bitmap, const u8 *addr) {
    (void)vif; (void)ba_rx_bitmap; (void)addr;
}

static inline void ieee80211_sta_block_awake(struct ieee80211_hw *hw, struct ieee80211_sta *sta, bool block) {
    (void)hw; (void)sta; (void)block;
}
static inline u8 *ieee80211_tkip_add_iv(u8 *pos, struct ieee80211_key_conf *key, u64 pn) {
    (void)key; (void)pn; return pos + 8;
}
static inline void ieee80211_get_tkip_p2k(struct ieee80211_key_conf *keyconf, struct sk_buff *skb_frag, u8 *p2k) {
    (void)keyconf; (void)skb_frag; memset(p2k, 0, 16);
}
static inline void ieee80211_beacon_set_cntdwn(struct ieee80211_vif *vif, u8 counter) {
    (void)vif; (void)counter;
}
static inline bool ieee80211_is_bufferable_mmpdu(struct sk_buff *skb) {
    (void)skb; return false;
}
static inline void ieee80211_channel_switch_disconnect(struct ieee80211_vif *vif, bool block_tx) {
    (void)vif; (void)block_tx;
}
struct sk_buff *ieee80211_tx_dequeue(struct ieee80211_hw *hw, struct ieee80211_txq *txq);
static inline void ieee80211_sta_set_buffered(struct ieee80211_sta *sta, u8 tid, bool buffered) {
    (void)sta; (void)tid; (void)buffered;
}
static inline void ieee80211_start_tx_ba_cb_irqsafe(struct ieee80211_vif *vif, const u8 *ra, u16 tid) {
    (void)vif; (void)ra; (void)tid;
}
static inline void ieee80211_rate_set_vht(struct ieee80211_tx_rate *rate, u8 mcs, u8 nss) {
    rate->idx = (s8)(((nss - 1) << 4) | (mcs & 0xf));
}
static inline void ieee80211_tx_status(struct ieee80211_hw *hw, struct sk_buff *skb) {
    ieee80211_tx_status_skb(hw, skb);
}
static inline void ieee80211_update_mu_groups(struct ieee80211_vif *vif, unsigned int link_id,
                                              const u8 *membership, const u8 *position) {
    (void)vif; (void)link_id; (void)membership; (void)position;
}
static inline void ieee80211_send_eosp_nullfunc(struct ieee80211_sta *sta, int tid) {
    (void)sta; (void)tid;
}
static inline int ieee80211_sta_ps_transition(struct ieee80211_sta *sta, bool start) {
    (void)sta; (void)start; return 0;
}
static inline void ieee80211_sta_uapsd_trigger(struct ieee80211_sta *sta, u8 tid) {
    (void)sta; (void)tid;
}
static inline void ieee80211_sta_pspoll(struct ieee80211_sta *sta) {
    (void)sta;
}

#ifndef NL80211_RATE_INFO_HE_RU_ALLOC_26
enum {
    NL80211_RATE_INFO_HE_RU_ALLOC_26 = 0,
    NL80211_RATE_INFO_HE_RU_ALLOC_52,
    NL80211_RATE_INFO_HE_RU_ALLOC_106,
    NL80211_RATE_INFO_HE_RU_ALLOC_242,
    NL80211_RATE_INFO_HE_RU_ALLOC_484,
    NL80211_RATE_INFO_HE_RU_ALLOC_996,
    NL80211_RATE_INFO_HE_RU_ALLOC_2x996,
};
#endif

#endif /* _LINUXKPI_NET_MAC80211_H */
