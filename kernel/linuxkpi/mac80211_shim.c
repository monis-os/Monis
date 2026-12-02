/*
 * Monis mac80211 Shim + iwl.h Bridge.
 * Disabled in favor of hardware-verified kernel/net/iwlwifi/iwl.c for Intel AX201.
 */
void lkpi_napi_poll_all(void) {}
#if 0
#include <net/mac80211.h>
#include <linux/pci.h>
#include <linux/slab.h>
#include <linux/skbuff.h>
#include <linux/string.h>
#include <linux/kernel.h>
#include <linux/wait.h>

/* ---- Monis iwl.h & PCI ABI ---- */
struct monis_pci_dev {
    uint8_t bus, slot, func;
    uint16_t vendor, device;
    uint8_t class_code, subclass, prog_if;
    volatile uint8_t *ecam;
};

struct monis_pci_info {
    struct monis_pci_dev dev;
    uint16_t sub_vendor, sub_device;
    const char *driver;
    uint32_t bar[6];
    uint8_t hdr_type, sec_bus, sub_bus, rev;
    bool via_ecam;
};

extern void wifi_rx_mpdu(const uint8_t *mpdu, size_t len, int rssi, uint8_t channel);
extern bool lkpi_pci_has_match(u16 vendor, u16 device, u16 subvendor, u16 subdevice);
extern int  lkpi_pci_probe_monis(const void *monis_info_ptr);
extern void lkpi_log_foreach(void (*out)(const char *line));

typedef int (*lkpi_initcall_t)(void);
extern lkpi_initcall_t __lkpi_init_start[];
extern lkpi_initcall_t __lkpi_init_end[];

static bool g_modules_inited = false;
static void iwl_ensure_init(void) {
    if (g_modules_inited) return;
    g_modules_inited = true;
    for (lkpi_initcall_t *fn = __lkpi_init_start; fn < __lkpi_init_end; fn++) {
        if (*fn) (*fn)();
    }
}

/* ---- Global mac80211 state ---- */
static struct ieee80211_hw *g_hw = NULL;
static struct ieee80211_vif *g_vif = NULL;
static struct {
    struct ieee80211_chanctx_conf conf;
    u8 drv_priv[64];
} g_chanctx_buf;
#define g_chanctx (g_chanctx_buf.conf)
static bool g_vif_added = false;
static bool g_chanctx_added = false;
static struct ieee80211_sta *g_ap_sta = NULL;
static struct ieee80211_txq *g_ap_txq[IEEE80211_NUM_TIDS + 1];
static enum ieee80211_sta_state g_ap_sta_state = IEEE80211_STA_NOTEXIST;
static u8 g_ap_bssid[ETH_ALEN];
static bool g_seen = false;
static bool g_running = false;
static bool g_scan_done = true;
static u8   g_mac[ETH_ALEN];
static char g_diag_buf[128] = "iwlwifi: not probed";
static u32  g_queues_stopped = 0;
static int  g_iwl_depth = 0;

static u8 freq_to_channel(u32 freq) {
    if (freq == 2484) return 14;
    if (freq >= 2412 && freq <= 2472) return (u8)((freq - 2407) / 5);
    if (freq >= 5180 && freq <= 5885) return (u8)((freq - 5000) / 5);
    return 0;
}

static u32 channel_to_freq(u8 ch) {
    if (ch == 14) return 2484;
    if (ch >= 1 && ch <= 13) return 2407u + (u32)ch * 5u;
    if (ch >= 36 && ch <= 177) return 5000u + (u32)ch * 5u;
    return 2412;
}

/* ---- mac80211 API implemented for iwlmvm ---- */
struct ieee80211_hw *ieee80211_alloc_hw(size_t priv_data_len, const struct ieee80211_ops *ops) {
    struct ieee80211_hw *hw = lkpi_kzalloc(sizeof(*hw) + priv_data_len, GFP_KERNEL);
    if (!hw) return NULL;
    hw->wiphy = lkpi_kzalloc(sizeof(*hw->wiphy), GFP_KERNEL);
    if (!hw->wiphy) {
        lkpi_kfree(hw);
        return NULL;
    }
    hw->ops = ops;
    hw->priv = (u8 *)(hw + 1);
    hw->wiphy->lkpi_hw = hw;
    hw->queues = 4;
    hw->offchannel_tx_hw_queue = 4;
    hw->vif_data_size = 256;
    hw->sta_data_size = 256;
    hw->chanctx_data_size = 128;
    hw->txq_data_size = 64;
    return hw;
}

void ieee80211_free_hw(struct ieee80211_hw *hw) {
    if (!hw) return;
    if (hw->wiphy) lkpi_kfree(hw->wiphy);
    lkpi_kfree(hw);
}

int ieee80211_register_hw(struct ieee80211_hw *hw) {
    if (!hw) return -EINVAL;
    g_hw = hw;
    if (is_zero_ether_addr(hw->wiphy->perm_addr) &&
        hw->wiphy->addresses && hw->wiphy->n_addresses > 0) {
        memcpy(hw->wiphy->perm_addr, hw->wiphy->addresses[0].addr, ETH_ALEN);
    }
    memcpy(g_mac, hw->wiphy->perm_addr, ETH_ALEN);
    lkpi_printk("iwl: ieee80211_register_hw MAC=%02x:%02x:%02x:%02x:%02x:%02x\n",
                g_mac[0], g_mac[1], g_mac[2], g_mac[3], g_mac[4], g_mac[5]);
    return 0;
}

void ieee80211_unregister_hw(struct ieee80211_hw *hw) {
    if (g_hw == hw) {
        g_running = false;
        g_hw = NULL;
    }
}

void ieee80211_rx_napi(struct ieee80211_hw *hw, struct ieee80211_sta *sta,
                       struct sk_buff *skb, struct napi_struct *napi) {
    (void)hw; (void)sta; (void)napi;
    if (!skb) return;
    struct ieee80211_rx_status *rx = IEEE80211_SKB_RXCB(skb);
    u8 ch = freq_to_channel(rx->freq);
    if (skb->len > 0) {
        if (skb->data_len == 0 && skb->shinfo.nr_frags == 0) {
            wifi_rx_mpdu(skb->data, skb->len, (int)rx->signal, ch);
        } else {
            u8 linear[2500];
            size_t pos = 0;
            unsigned int headlen = skb_headlen(skb);
            if (headlen > sizeof(linear)) headlen = sizeof(linear);
            memcpy(linear, skb->data, headlen);
            pos = headlen;
            for (u8 i = 0; i < skb->shinfo.nr_frags && i < MAX_SKB_FRAGS && pos < sizeof(linear); i++) {
                const skb_frag_t *f = &skb->shinfo.frags[i];
                const u8 *fa = (const u8 *)skb_frag_address(f);
                if (!fa) break;
                size_t cp = f->size;
                if (pos + cp > sizeof(linear)) cp = sizeof(linear) - pos;
                memcpy(linear + pos, fa, cp);
                pos += cp;
            }
            wifi_rx_mpdu(linear, pos, (int)rx->signal, ch);
        }
    }
    lkpi_kfree_skb(skb);
}

void ieee80211_tx_status_irqsafe(struct ieee80211_hw *hw, struct sk_buff *skb) {
    (void)hw;
    if (skb) lkpi_kfree_skb(skb);
}

void ieee80211_tx_status_skb(struct ieee80211_hw *hw, struct sk_buff *skb) {
    (void)hw;
    if (skb) lkpi_kfree_skb(skb);
}

struct sk_buff *ieee80211_tx_dequeue(struct ieee80211_hw *hw, struct ieee80211_txq *txq) {
    (void)hw; (void)txq;
    return NULL;
}

void ieee80211_scan_completed(struct ieee80211_hw *hw, struct cfg80211_scan_info *info) {
    (void)hw; (void)info;
    g_scan_done = true;
}

void ieee80211_wake_queues(struct ieee80211_hw *hw) {
    (void)hw;
    g_queues_stopped = 0;
}

void ieee80211_stop_queues(struct ieee80211_hw *hw) {
    (void)hw;
    g_queues_stopped = 0xFFFFFFFFu;
}

void ieee80211_wake_queue(struct ieee80211_hw *hw, int queue) {
    (void)hw;
    if (queue >= 0 && queue < 32) g_queues_stopped &= ~(1u << queue);
}

void ieee80211_stop_queue(struct ieee80211_hw *hw, int queue) {
    (void)hw;
    if (queue >= 0 && queue < 32) g_queues_stopped |= (1u << queue);
}

void ieee80211_restart_hw(struct ieee80211_hw *hw) {
    (void)hw;
}

void ieee80211_iterate_interfaces(struct ieee80211_hw *hw, u32 iter_flags,
                                  void (*iterator)(void *data, u8 *mac, struct ieee80211_vif *vif),
                                  void *data) {
    (void)hw; (void)iter_flags;
    if (g_vif && g_vif_added && iterator)
        iterator(data, g_vif->addr, g_vif);
}

/* ---- Monis iwl.h API ---- */
static const u8 g_zero_bssid[ETH_ALEN] = {0};

bool iwl_match(uint16_t vendor, uint16_t device) {
    iwl_ensure_init();
    return lkpi_pci_has_match(vendor, device, 0xFFFF, 0xFFFF);
}

bool iwl_candidate(const void *e_ptr) {
    const struct monis_pci_info *e = (const struct monis_pci_info *)e_ptr;
    iwl_ensure_init();
    if (!e) return false;
    return e->dev.vendor == PCI_VENDOR_ID_INTEL &&
           e->dev.class_code == 0x02 && e->dev.subclass == 0x80;
}

void iwl_probe(const void *e_ptr) {
    const struct monis_pci_info *e = (const struct monis_pci_info *)e_ptr;
    iwl_ensure_init();
    if (!e) return;
    g_seen = true;
    lkpi_snprintf(g_diag_buf, sizeof(g_diag_buf),
                  "iwlwifi: probing %04x:%04x", e->dev.vendor, e->dev.device);

    int rc = lkpi_pci_probe_monis(e);
    if (rc != 0 || !g_hw || !g_hw->ops) {
        lkpi_snprintf(g_diag_buf, sizeof(g_diag_buf),
                      "iwlwifi: probe %04x:%04x rc=%d hw=%d",
                      e->dev.vendor, e->dev.device, rc, g_hw ? 1 : 0);
        return;
    }

    if (g_hw->ops->start) {
        rc = g_hw->ops->start(g_hw);
        if (rc != 0) {
            lkpi_snprintf(g_diag_buf, sizeof(g_diag_buf),
                          "iwlwifi: hw start err=%d", rc);
            return;
        }
    }

    size_t vif_sz = sizeof(*g_vif) + g_hw->vif_data_size;
    g_vif = lkpi_kzalloc(vif_sz, GFP_KERNEL);
    if (g_vif) {
        g_vif->type = NL80211_IFTYPE_STATION;
        memcpy(g_vif->addr, g_mac, ETH_ALEN);
        g_vif->bss_conf.vif = g_vif;
        g_vif->bss_conf.bssid = g_zero_bssid;
        memcpy(g_vif->bss_conf.addr, g_mac, ETH_ALEN);
        g_vif->link_conf[0] = &g_vif->bss_conf;
        if (g_hw->ops->add_interface) {
            int arc = g_hw->ops->add_interface(g_hw, g_vif);
            if (arc == 0)
                g_vif_added = true;
            else
                lkpi_printk("iwl: add_interface err=%d\n", arc);
        }
    }

    g_running = true;
    lkpi_snprintf(g_diag_buf, sizeof(g_diag_buf),
                  "iwlwifi: ready %04x:%04x", e->dev.vendor, e->dev.device);
}

bool iwl_seen(void) { return g_seen; }
bool iwl_running(void) { return g_running; }

void iwl_poll(void) {
    if (g_iwl_depth > 0) return;
    g_iwl_depth++;
    lkpi_poll_once();
    g_iwl_depth--;
}

int iwl_ctl(int op, void *arg, size_t count) {
    (void)op; (void)arg; (void)count;
    return -ENODEV;
}

const char *iwl_diag(void) { return g_diag_buf; }

void iwl_diag_lines(void (*out)(const char *line)) {
    if (!out) return;
    out(g_diag_buf);
    lkpi_log_foreach(out);
}

static char  *g_dump_cur = NULL;
static size_t g_dump_rem = 0;
static size_t g_dump_written = 0;

static void iwl_dump_append(const char *line) {
    if (!g_dump_cur || g_dump_rem <= 1 || !line) return;
    size_t n = strlen(line);
    if (n + 2 > g_dump_rem) n = g_dump_rem - 2;
    memcpy(g_dump_cur, line, n);
    g_dump_cur[n] = '\n';
    g_dump_cur[n + 1] = '\0';
    g_dump_cur += n + 1;
    g_dump_rem -= n + 1;
    g_dump_written += n + 1;
}

size_t iwl_log_dump(char *buf, size_t cap) {
    if (!buf || cap == 0) return 0;
    buf[0] = '\0';
    g_dump_cur = buf;
    g_dump_rem = cap;
    g_dump_written = 0;
    iwl_dump_append(g_diag_buf);
    lkpi_log_foreach(iwl_dump_append);
    g_dump_cur = NULL;
    return g_dump_written;
}

const uint8_t *iwl_mac(void) { return g_mac; }

int iwl_start_scan(void) {
    if (!g_running || !g_hw || !g_hw->ops || !g_vif) return -ENODEV;
    if (!g_hw->ops->hw_scan) return -ENOSYS;
    g_iwl_depth++;

    struct ieee80211_channel *chans[64];
    int n = 0;
    static const enum nl80211_band bands[] = { NL80211_BAND_2GHZ, NL80211_BAND_5GHZ };
    for (int bi = 0; bi < 2 && n < 64; bi++) {
        struct ieee80211_supported_band *band = g_hw->wiphy->bands[bands[bi]];
        if (!band) continue;
        for (int i = 0; i < band->n_channels && n < 64; i++) {
            if (band->channels[i].flags & IEEE80211_CHAN_DISABLED)
                continue;
            chans[n++] = &band->channels[i];
        }
    }
    if (n == 0) { g_iwl_depth--; return -ENODEV; }

    struct ieee80211_scan_request *sreq = lkpi_kzalloc(
        sizeof(*sreq) + (size_t)n * sizeof(struct ieee80211_channel *), GFP_KERNEL);
    if (!sreq) { g_iwl_depth--; return -ENOMEM; }

    static struct cfg80211_ssid wildcard_ssid = { .ssid_len = 0 };
    for (int i = 0; i < n; i++)
        sreq->req.channels[i] = chans[i];
    sreq->req.n_channels = n;
    sreq->req.ssids = &wildcard_ssid;
    sreq->req.n_ssids = 1;
    sreq->req.rates[NL80211_BAND_2GHZ] = 0xfffu;
    sreq->req.rates[NL80211_BAND_5GHZ] = 0xffu;
    memcpy(sreq->req.mac_addr, g_mac, ETH_ALEN);
    memset(sreq->req.bssid, 0xff, ETH_ALEN);
    sreq->req.wiphy = g_hw->wiphy;
    sreq->req.wdev = &g_vif->wdev;

    g_scan_done = false;
    int rc = g_hw->ops->hw_scan(g_hw, g_vif, sreq);
    lkpi_kfree(sreq);
    if (rc != 0) {
        lkpi_printk("iwl: hw_scan err=%d n_ch=%d vif_added=%d\n", rc, n, g_vif_added ? 1 : 0);
        g_scan_done = true;
    }
    g_iwl_depth--;
    return rc;
}

bool iwl_scan_done(void) { return g_scan_done; }

static void iwl_set_ap_sta_state(enum ieee80211_sta_state target) {
    if (!g_hw || !g_hw->ops || !g_hw->ops->sta_state || !g_vif || !g_ap_sta)
        return;
    while (g_ap_sta_state < target) {
        enum ieee80211_sta_state next = g_ap_sta_state + 1;
        int rc = g_hw->ops->sta_state(g_hw, g_vif, g_ap_sta, g_ap_sta_state, next);
        if (rc != 0) {
            lkpi_printk("iwl: sta_state %d->%d err=%d\n", g_ap_sta_state, next, rc);
            break;
        }
        g_ap_sta_state = next;
    }
    while (g_ap_sta_state > target) {
        enum ieee80211_sta_state next = g_ap_sta_state - 1;
        int rc = g_hw->ops->sta_state(g_hw, g_vif, g_ap_sta, g_ap_sta_state, next);
        if (rc != 0) {
            lkpi_printk("iwl: sta_state %d->%d err=%d\n", g_ap_sta_state, next, rc);
            if (next == IEEE80211_STA_NOTEXIST)
                g_ap_sta_state = IEEE80211_STA_NOTEXIST;
            break;
        }
        g_ap_sta_state = next;
    }
}

int iwl_set_assoc(const uint8_t *bssid, uint16_t aid);

int iwl_tune_channel(uint8_t ch, const uint8_t *bssid) {
    if (!g_running || !g_hw || !g_hw->ops || !g_vif) return -ENODEV;
    u32 freq = channel_to_freq(ch);
    enum nl80211_band b = (freq >= 5000) ? NL80211_BAND_5GHZ : NL80211_BAND_2GHZ;
    struct ieee80211_supported_band *sband = g_hw->wiphy->bands[b];
    struct ieee80211_channel *chan = NULL;
    if (sband) {
        for (int i = 0; i < sband->n_channels; i++) {
            if (sband->channels[i].center_freq == freq) {
                chan = &sband->channels[i];
                break;
            }
        }
    }
    if (!chan) return -EINVAL;

    g_iwl_depth++;
    g_vif->bss_conf.beacon_int = 100;
    g_vif->bss_conf.dtim_period = 1;
    g_vif->bss_conf.basic_rates = (b == NL80211_BAND_2GHZ) ? 0x0fu : 0x15u;
    if (bssid) {
        g_vif->bss_conf.bssid = bssid;
        memcpy(g_vif->cfg.ap_addr, bssid, ETH_ALEN);
    }

    cfg80211_chandef_create(&g_chanctx.def, chan, 0);
    g_chanctx.min_def = g_chanctx.def;
    g_vif->bss_conf.chandef = g_chanctx.def;
    g_chanctx.rx_chains_static = 1;
    g_chanctx.rx_chains_dynamic = 1;

    if (!g_chanctx_added && g_hw->ops->add_chanctx) {
        if (g_hw->ops->add_chanctx(g_hw, &g_chanctx) == 0) {
            g_chanctx_added = true;
            g_vif->bss_conf.chanctx_conf = &g_chanctx;
            if (g_hw->ops->assign_vif_chanctx)
                g_hw->ops->assign_vif_chanctx(g_hw, g_vif, &g_vif->bss_conf, &g_chanctx);
        }
    } else if (g_chanctx_added && g_hw->ops->change_chanctx) {
        g_hw->ops->change_chanctx(g_hw, &g_chanctx, IEEE80211_CHANCTX_CHANGE_CHANNEL);
    }

    if (bssid) {
        if (g_ap_sta && g_ap_sta_state > IEEE80211_STA_NOTEXIST &&
            memcmp(g_ap_bssid, bssid, ETH_ALEN) != 0) {
            if (g_vif->cfg.assoc)
                iwl_set_assoc(NULL, 0);
            else
                iwl_set_ap_sta_state(IEEE80211_STA_NOTEXIST);
        }
        if (!g_ap_sta) {
            g_ap_sta = lkpi_kzalloc(sizeof(*g_ap_sta) + (size_t)g_hw->sta_data_size, GFP_KERNEL);
        }
        if (g_ap_sta && g_ap_sta_state == IEEE80211_STA_NOTEXIST) {
            memset(g_ap_sta, 0, sizeof(*g_ap_sta) + (size_t)g_hw->sta_data_size);
            for (int ti = 0; ti <= IEEE80211_NUM_TIDS; ti++) {
                if (!g_ap_txq[ti]) {
                    g_ap_txq[ti] = lkpi_kzalloc(sizeof(struct ieee80211_txq) + (size_t)g_hw->txq_data_size, GFP_KERNEL);
                } else {
                    memset(g_ap_txq[ti], 0, sizeof(struct ieee80211_txq) + (size_t)g_hw->txq_data_size);
                }
                if (g_ap_txq[ti]) {
                    g_ap_txq[ti]->vif = g_vif;
                    g_ap_txq[ti]->sta = g_ap_sta;
                    g_ap_txq[ti]->tid = (u8)ti;
                    g_ap_txq[ti]->ac = 2;
                    g_ap_sta->txq[ti] = g_ap_txq[ti];
                }
            }
            memcpy(g_ap_bssid, bssid, ETH_ALEN);
            memcpy(g_ap_sta->addr, bssid, ETH_ALEN);
            memcpy(g_ap_sta->deflink.addr, bssid, ETH_ALEN);
            g_ap_sta->link[0] = &g_ap_sta->deflink;
            g_ap_sta->supp_rates[b] = (b == NL80211_BAND_2GHZ) ? 0xfffu : 0xffu;
            g_ap_sta->deflink.supp_rates[b] = g_ap_sta->supp_rates[b];
            g_ap_sta->rx_nss = 1;
            g_ap_sta->deflink.rx_nss = 1;
            g_ap_sta->bandwidth = IEEE80211_STA_RX_BW_20;
            g_ap_sta->deflink.bandwidth = IEEE80211_STA_RX_BW_20;
            g_ap_sta->deflink.smps_mode = IEEE80211_SMPS_OFF;
            iwl_set_ap_sta_state(IEEE80211_STA_NONE);
            if (g_hw->ops->wake_tx_queue && g_ap_sta->txq[IEEE80211_NUM_TIDS] && g_ap_sta->txq[0]) {
                g_hw->ops->wake_tx_queue(g_hw, g_ap_sta->txq[IEEE80211_NUM_TIDS]);
                g_hw->ops->wake_tx_queue(g_hw, g_ap_sta->txq[0]);
                lkpi_poll_once();
            }
        }
    }

    if (g_hw->ops->mgd_prepare_tx) {
        struct ieee80211_prep_tx_info prep = { .duration = 2000, .link_id = -1 };
        g_hw->ops->mgd_prepare_tx(g_hw, g_vif, &prep);
    }
    g_iwl_depth--;
    return 0;
}

int iwl_set_assoc(const uint8_t *bssid, uint16_t aid) {
    if (!g_running || !g_hw || !g_hw->ops || !g_vif) return -ENODEV;
    g_iwl_depth++;
    g_vif->bss_conf.bssid = bssid ? bssid : g_zero_bssid;
    g_vif->bss_conf.aid = aid;
    g_vif->bss_conf.assoc = (aid != 0);
    g_vif->cfg.aid = aid;
    g_vif->cfg.assoc = (aid != 0);
    if (bssid)
        memcpy(g_vif->cfg.ap_addr, bssid, ETH_ALEN);
    else
        memset(g_vif->cfg.ap_addr, 0, ETH_ALEN);
    if (aid != 0) {
        if (g_ap_sta) g_ap_sta->aid = aid;
        iwl_set_ap_sta_state(IEEE80211_STA_AUTHORIZED);
    } else {
        iwl_set_ap_sta_state(IEEE80211_STA_NOTEXIST);
    }
    if (g_hw->ops->bss_info_changed)
        g_hw->ops->bss_info_changed(g_hw, g_vif, &g_vif->bss_conf, BSS_CHANGED_ASSOC | BSS_CHANGED_BSSID);
    if (g_hw->ops->vif_cfg_changed)
        g_hw->ops->vif_cfg_changed(g_hw, g_vif, BSS_CHANGED_ASSOC);
    if (g_hw->ops->link_info_changed)
        g_hw->ops->link_info_changed(g_hw, g_vif, &g_vif->bss_conf, BSS_CHANGED_BSSID);
    g_iwl_depth--;
    return 0;
}

int iwl_tx_frame(const void *mpdu, size_t len) {
    if (!g_running || !g_hw || !g_hw->ops || !g_hw->ops->tx || !mpdu || len == 0)
        return -ENODEV;
    struct sk_buff *skb = lkpi_alloc_skb((unsigned int)len, GFP_ATOMIC);
    if (!skb) return -ENOMEM;
    g_iwl_depth++;
    memcpy(skb_put(skb, (unsigned int)len), mpdu, len);

    struct ieee80211_tx_info *info = IEEE80211_SKB_CB(skb);
    memset(info, 0, sizeof(*info));
    info->control.vif = g_vif;
    info->band = (g_chanctx.def.chan && g_chanctx.def.chan->band == NL80211_BAND_5GHZ)
                 ? NL80211_BAND_5GHZ : NL80211_BAND_2GHZ;
    info->control.rates[0].idx = 0;
    info->control.rates[0].count = 1;

    struct ieee80211_tx_control ctrl = {
        .sta = (g_ap_sta && g_ap_sta_state >= IEEE80211_STA_NONE) ? g_ap_sta : NULL
    };
    g_hw->ops->tx(g_hw, &ctrl, skb);
    g_iwl_depth--;
    return 0;
}
#endif
