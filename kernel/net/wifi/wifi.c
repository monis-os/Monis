/* 802.11 station on top of the AR9285 hardware layer: scanning, open-system
 * authentication, association, the WPA2-PSK 4-way handshake (and group key
 * updates) and CCMP in software. Frames move through polled DMA rings; all
 * of it runs from net_poll() on the timer tick and from the wifi system call,
 * both with interrupts off. Data frames become Ethernet frames for net.c. */
#include "net.h"
#include "pci.h"
#include "hw.h"
#include "lib.h"
#include "arch.h"
#include "ar9285.h"
#include "../iwlwifi/iwl.h"
static bool use_iwl;
#include <crypto.h>
#include <gui.h>
#include <monis/theme.h>
#include <monis/i18n.h>
#include <stdarg.h>
#include "wifi_sup.h"
#include "persist.h"

#define NRX     40                  /* 40 descriptors of 96 bytes fit in one page */
#define NTX     40
#define BUFSZ   2048
#define MAX_BSS 32
#define SCAN_DWELL 150              /* ms per channel, counted after the retune: > 1 beacon interval (102.4 ms) */

#define FC_MGMT       0x0000
#define FC_DATA       0x0008
#define ST_ASSOC_REQ  0x0000
#define ST_ASSOC_RESP 0x0010
#define ST_PROBE_REQ  0x0040
#define ST_PROBE_RESP 0x0050
#define ST_BEACON     0x0080
#define ST_DISASSOC   0x00A0
#define ST_AUTH       0x00B0
#define ST_DEAUTH     0x00C0
#define FC_TODS       0x0100
#define FC_FROMDS     0x0200
#define FC_PROTECTED  0x4000

/* EAPOL-Key key information bits */
#define KI_VERSION    0x0007
#define KI_PAIRWISE   0x0008
#define KI_INSTALL    0x0040
#define KI_ACK        0x0080
#define KI_MIC        0x0100
#define KI_SECURE     0x0200
#define KI_ENCDATA    0x1000

struct hdr80211 {
    uint16_t fc, dur;
    uint8_t a1[6], a2[6], a3[6];
    uint16_t seq;
} __attribute__((packed));

struct eapol_key {
    uint8_t ver, type;
    uint8_t len[2];
    uint8_t desc;
    uint8_t info[2], keylen[2];
    uint8_t replay[8], nonce[32], iv[16], rsc[8], id[8], mic[16];
    uint8_t datalen[2];
} __attribute__((packed));

struct bss {
    uint8_t bssid[6];
    char ssid[33];
    uint8_t channel;
    int8_t rssi;
    uint8_t security;
    uint8_t pw_ccmp, pw_tkip, grp;         /* RSN ciphers in the beacon: pairwise has CCMP / TKIP; group suite type (4 CCMP, 2 TKIP, 0 unknown) */
    uint64_t seen;
    uint8_t rates[16];
    int nrates;
};

enum { S_IDLE, S_SCAN, S_AUTH, S_ASSOC, S_KEYS, S_UP };

static struct ar9285 hw;
static bool present;
static struct ar_desc *rxd, *txd;
static uint64_t rxd_phys, txd_phys;
static uint8_t *rxbuf[NRX], *txbuf[NTX];
static uint64_t rxbuf_phys[NRX], txbuf_phys[NTX];
static unsigned rx_next;
static unsigned tx_head, tx_hw_end, tx_tail;   /* [head, hw_end) with the chip, [hw_end, tail) waiting */
static uint64_t last_rx_tick;

static struct bss bsses[MAX_BSS];
static int nbss;

static int state, scan_ch, scan_return;        /* scan_return: go on connecting afterwards */
static uint64_t deadline, last_beacon;
static int tries;
static char want_ssid[33];
static uint8_t pmk[32];
static char last_ssid[33];                     /* WP-273: the network of the last WIFI_CONNECT, for WIFI_RECONNECT */
static bool radio_off;                         /* WP-273: airplane mode */
static bool secure;
static struct bss cur;
static uint16_t aid, seqno;
static char message[80];

/* keys */
static uint8_t anonce[32], snonce[32], kck[16], kek[16], tk[16], pending_tk[16], gtk[16];
static int gtk_id;
static bool have_ptk, have_gtk;
static uint8_t last_replay[8];
static bool replay_seen;
static uint64_t tx_pn;
static uint64_t rx_pn_min[16], rx_gpn_min[16];   /* per TID: the lowest PN still acceptable (IEEE 802.11-2016 12.5.3.4.4) */

/* data path counters for `wifi status` (reset on every connect) */
static struct {
    unsigned rx_data, rx_ucast, rx_group, rx_prot;
    unsigned dec_ok_p, dec_ok_g, dec_fail_p, dec_fail_g, replay, to_ip;
    unsigned tx_data, tx_acked;
    unsigned fail_logged;
} cnt;
static bool rx_pn_reset_pending;
static bool tx_next_data;                       /* the frame tx_frame() is about to queue is a data frame */
static bool txd_data[NTX];
static uint8_t rsn_ie[22];

/* rate control over the rates both sides support */
static const struct { uint8_t code, ieee; uint16_t kbps; } rates[] = {
    { AR_RATE_1M, 2, 1000 }, { AR_RATE_2M, 4, 2000 }, { AR_RATE_5_5M, 11, 5500 },
    { AR_RATE_6M, 12, 6000 }, { AR_RATE_11M, 22, 11000 }, { AR_RATE_12M, 24, 12000 },
    { AR_RATE_18M, 36, 18000 }, { AR_RATE_24M, 48, 24000 }, { AR_RATE_36M, 72, 36000 },
    { AR_RATE_48M, 96, 48000 }, { AR_RATE_54M, 108, 54000 },
};
static bool rate_ok[ARRAY_SIZE(rates)];
static int rate_idx, rate_fail, rate_good;

static struct netdev wdev;

/* ---- link supervision state and the link event ring (WP-265) ---- */
static struct wsup sup;
static struct wsnd snd;
static bool pending_user;                      /* the connect in progress was asked for by a WIFI_CONNECT call */
static bool auto_active;                       /* recovering from a drop on our own */
static bool auto_fast;                         /* first attempt: straight back to the known AP, no scan */
static unsigned auto_tries;
static uint64_t auto_at;                       /* when the next automatic attempt starts (0 = none) */
static unsigned lk_tx_fail, lk_dec_fail, lk_probe_ack, lk_deauth, lk_assoc_ok;
static bool tx_next_probe;
static bool txd_probe[NTX];
static unsigned tx_fail_run;

#define WLOG_LINES 64
#define WLOG_W     100
static char wlog_buf[WLOG_LINES][WLOG_W];
static unsigned wlog_seq;

static void wlog(const char *fmt, ...) __attribute__((format(printf, 1, 2)));
static void wlog(const char *fmt, ...)
{
    char *line = wlog_buf[wlog_seq % WLOG_LINES];
    uint64_t t = timer_ticks();
    int n = ksnprintf(line, WLOG_W, "[%u.%03u] ", (unsigned)(t / 1000), (unsigned)(t % 1000));
    if (n < 0 || n >= WLOG_W)
        n = 0;
    va_list ap;
    va_start(ap, fmt);
    kvsnprintf(line + n, (size_t)(WLOG_W - n), fmt, ap);
    va_end(ap);
    wlog_seq++;
}

/* the last link events, oldest first, then the counters; for `wifi log` */
size_t wifi_log_dump(char *buf, size_t cap)
{
    size_t n = 0;
    unsigned first = wlog_seq > WLOG_LINES ? wlog_seq - WLOG_LINES : 0;
    for (unsigned q = first; q < wlog_seq; q++) {
        const char *l = wlog_buf[q % WLOG_LINES];
        size_t len = strlen(l);
        if (n + len + 2 > cap)
            break;
        memcpy(buf + n, l, len);
        n += len;
        buf[n++] = '\n';
    }
    char tail[256];
    ksnprintf(tail, sizeof tail,
              "counters: beacons %u missed %u losses %u deauths %u assoc ok %u tx fail %u decrypt fail %u probe acks %u\n"
              "polls %u, max poll gap %u ms, gaps over %d ms: %u\n",
              sup.beacons, sup.missed, sup.losses, lk_deauth, lk_assoc_ok, lk_tx_fail, lk_dec_fail, lk_probe_ack,
              sup.polls, sup.max_gap, WSUP_POLL_CAP_MS, sup.long_gaps);
    size_t tl = strlen(tail);
    if (n + tl < cap) {
        memcpy(buf + n, tail, tl);
        n += tl;
        buf[n] = 0;
    }
    return n;
}

void net_dhcp_counts(unsigned *discover, unsigned *offer, unsigned *ack);   /* net.c */

static void set_state(int s, const char *msg)
{
    state = s;
    if (s != S_UP)
        sup.armed = false;
    if (msg) {
        strlcpy(message, msg, sizeof message);
        kprintf("wifi: %s\n", msg);
        wlog("%s", msg);
    }
    /* WP-265: no toast and no sound here any more. Link loss is silent, and connected() decides whether
     * the "Wi-Fi connected" sound plays (user connects only, 10 minute debounce). */
}

static int freq_of(int ch)
{
    return ch == 14 ? 2484 : 2407 + 5 * ch;
}

static uint16_t be16(const uint8_t *p)
{
    return (uint16_t)(p[0] << 8 | p[1]);
}

static void put_be16(uint8_t *p, uint16_t v)
{
    p[0] = (uint8_t)(v >> 8);
    p[1] = (uint8_t)v;
}

static void random_bytes(uint8_t *p, size_t n)
{
    for (size_t i = 0; i < n; i++)
        p[i] = (uint8_t)(net_random() >> 8);
}

/* ---- DMA rings ---- */

static uint32_t rxd_addr(unsigned i) { return (uint32_t)(rxd_phys + i * sizeof(struct ar_desc)); }
static uint32_t txd_addr(unsigned i) { return (uint32_t)(txd_phys + i * sizeof(struct ar_desc)); }

/* after every chip reset: all receive descriptors armed in a circle, transmit ring empty */
static void rings_start(void)
{
    for (unsigned i = 0; i < NRX; i++)
        ar9285_rx_desc_init(&rxd[i], rxd_addr((i + 1) % NRX), (uint32_t)rxbuf_phys[i], BUFSZ);
    rx_next = 0;
    tx_head = tx_hw_end = tx_tail = 0;
    ar9285_rx_start(&hw, rxd_addr(0));
    last_rx_tick = timer_ticks();
}

static bool tune(int ch)
{
    if (use_iwl)
        return iwl_tune_channel((uint8_t)ch, cur.bssid) == 0;
    if (ar9285_reset(&hw, freq_of(ch)) < 0) {
        kprintf("wifi: reset to channel %d failed: %s\n", ch, hw.err);
        return false;
    }
    rings_start();
    return true;
}

static void tx_kick(void)
{
    if (tx_head != tx_hw_end || tx_hw_end == tx_tail || ar9285_tx_busy(&hw))
        return;
    unsigned first = tx_hw_end;
    for (unsigned i = tx_hw_end; i != tx_tail; i = (i + 1) % NTX) {
        unsigned next = (i + 1) % NTX;
        txd[i].link = next == tx_tail ? 0 : txd_addr(next);
    }
    tx_hw_end = tx_tail;
    __asm__ volatile("" ::: "memory");
    ar9285_tx_start(&hw, txd_addr(first));
}

static void rate_feedback(bool acked)
{
    if (acked) {
        rate_fail = 0;
        if (++rate_good >= 30) {
            rate_good = 0;
            for (int i = rate_idx + 1; i < (int)ARRAY_SIZE(rates); i++)
                if (rate_ok[i]) {
                    rate_idx = i;
                    break;
                }
        }
    } else {
        rate_good = 0;
        if (++rate_fail >= 3) {
            rate_fail = 0;
            for (int i = rate_idx - 1; i >= 0; i--)
                if (rate_ok[i]) {
                    rate_idx = i;
                    break;
                }
        }
    }
}

static void tx_reap(void)
{
    while (tx_head != tx_hw_end) {
        int acked;
        if (!ar9285_tx_desc_done(&txd[tx_head], &acked))
            break;
        if (acked)
            hw.tx_ok++;
        if (txd_data[tx_head] && acked)
            cnt.tx_acked++;
        if (txd_probe[tx_head] && acked) {
            lk_probe_ack++;
            if (state == S_UP)
                wsup_heard(&sup, false);       /* the AP acknowledged our null frame: it is there */
        }
        if ((txd_data[tx_head] || txd_probe[tx_head]) && !acked) {
            lk_tx_fail++;
            if (++tx_fail_run == 8)
                wlog("tx: 8 frames in a row not acked (rate %u kbps)", rates[rate_idx].kbps);
        } else if (acked) {
            tx_fail_run = 0;
        }
        if (state == S_UP)
            rate_feedback(acked);
        tx_head = (tx_head + 1) % NTX;
    }
    tx_kick();
}

static int tx_frame(const void *frame, size_t len, int rate, bool noack)
{
    if (len > BUFSZ)
        return -EMSGSIZE;
    if (use_iwl) {
        (void)rate; (void)noack;
        hw.tx_tries++;
        int rc = iwl_tx_frame(frame, len);
        if (rc == 0) {
            hw.tx_ok++;
            if (tx_next_data)
                cnt.tx_data++;
        }
        tx_next_data = false;
        tx_next_probe = false;
        return rc;
    }
    tx_reap();
    unsigned next = (tx_tail + 1) % NTX;
    if (next == tx_head) {
        tx_next_data = false;
        tx_next_probe = false;
        return -EAGAIN;
    }
    memcpy(txbuf[tx_tail], frame, len);
    hw.tx_tries++;
    txd_data[tx_tail] = tx_next_data;
    txd_probe[tx_tail] = tx_next_probe;
    tx_next_probe = false;
    if (tx_next_data)
        cnt.tx_data++;
    tx_next_data = false;
    ar9285_tx_desc_fill(&txd[tx_tail], (uint32_t)txbuf_phys[tx_tail], (uint32_t)len, rate, noack);
    tx_tail = next;
    tx_kick();
    return 0;
}

/* ---- management frames ---- */

static size_t mgmt_header(uint8_t *f, uint16_t subtype, const uint8_t *da, const uint8_t *bssid)
{
    struct hdr80211 *h = (struct hdr80211 *)f;
    h->fc = FC_MGMT | subtype;
    h->dur = 0;
    memcpy(h->a1, da, 6);
    memcpy(h->a2, hw.mac, 6);
    memcpy(h->a3, bssid, 6);
    h->seq = (uint16_t)((seqno++ & 0xFFF) << 4);
    return sizeof *h;
}

static size_t put_rates(uint8_t *p)
{
    static const uint8_t supp[] = { 0x82, 0x84, 0x8B, 0x96, 0x0C, 0x12, 0x18, 0x24 };
    static const uint8_t ext[] = { 0x30, 0x48, 0x60, 0x6C };
    size_t n = 0;
    p[n++] = 1;
    p[n++] = sizeof supp;
    memcpy(p + n, supp, sizeof supp);
    n += sizeof supp;
    p[n++] = 50;
    p[n++] = sizeof ext;
    memcpy(p + n, ext, sizeof ext);
    return n + sizeof ext;
}

static void send_probe(void)
{
    static const uint8_t bcast[6] = { 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF };
    uint8_t f[128];
    size_t n = mgmt_header(f, ST_PROBE_REQ, bcast, bcast);
    f[n++] = 0;                                /* wildcard SSID */
    f[n++] = 0;
    n += put_rates(f + n);
    tx_frame(f, n, AR_RATE_1M, true);
}

static void send_auth(void)
{
    uint8_t f[64];
    size_t n = mgmt_header(f, ST_AUTH, cur.bssid, cur.bssid);
    memset(f + n, 0, 6);                       /* open system, sequence 1, status 0 */
    f[n + 2] = 1;
    tx_frame(f, n + 6, AR_RATE_1M, false);
}

static void build_rsn_ie(void)
{
    static const uint8_t ie[22] = {
        48, 20, 1, 0,
        0x00, 0x0F, 0xAC, 4,                   /* group cipher: CCMP */
        1, 0, 0x00, 0x0F, 0xAC, 4,             /* pairwise: CCMP */
        1, 0, 0x00, 0x0F, 0xAC, 2,             /* AKM: PSK */
        0, 0,                                  /* capabilities */
    };
    memcpy(rsn_ie, ie, sizeof ie);
}

static void send_assoc(void)
{
    uint8_t f[256];
    size_t n = mgmt_header(f, ST_ASSOC_REQ, cur.bssid, cur.bssid);
    uint16_t cap = 0x0001 | 0x0020 | 0x0400 | (secure ? 0x0010 : 0);   /* ESS, short preamble/slot, privacy */
    f[n++] = (uint8_t)cap;
    f[n++] = (uint8_t)(cap >> 8);
    f[n++] = 10;                               /* listen interval */
    f[n++] = 0;
    size_t sl = strlen(cur.ssid);
    f[n++] = 0;
    f[n++] = (uint8_t)sl;
    memcpy(f + n, cur.ssid, sl);
    n += sl;
    n += put_rates(f + n);
    if (secure) {
        memcpy(f + n, rsn_ie, sizeof rsn_ie);
        n += sizeof rsn_ie;
    }
    tx_frame(f, n, AR_RATE_1M, false);
}

static void send_deauth(void)
{
    uint8_t f[40];
    size_t n = mgmt_header(f, ST_DEAUTH, cur.bssid, cur.bssid);
    f[n++] = 3;                                /* reason: leaving */
    f[n++] = 0;
    tx_frame(f, n, AR_RATE_1M, false);
}

/* a directed probe of the AP we are associated with: a null data frame (acked by the AP's MAC) and a
 * directed probe request (answered with a probe response); either one counts as "heard" */
static void probe_ap(void)
{
    uint8_t f[40];
    struct hdr80211 *h = (struct hdr80211 *)f;
    h->fc = FC_DATA | 0x0040 | FC_TODS;
    h->dur = 0;
    memcpy(h->a1, cur.bssid, 6);
    memcpy(h->a2, hw.mac, 6);
    memcpy(h->a3, cur.bssid, 6);
    h->seq = (uint16_t)((seqno++ & 0xFFF) << 4);
    tx_next_probe = true;
    tx_frame(f, sizeof *h, AR_RATE_1M, false);
    uint8_t g[96];
    size_t n = mgmt_header(g, ST_PROBE_REQ, cur.bssid, cur.bssid);
    size_t sl = strlen(cur.ssid);
    g[n++] = 0;
    g[n++] = (uint8_t)sl;
    memcpy(g + n, cur.ssid, sl);
    n += sl;
    n += put_rates(g + n);
    tx_frame(g, n, AR_RATE_1M, false);
}

/* ---- scanning ---- */

static void parse_beacon(const struct hdr80211 *h, const uint8_t *body, size_t len, int rssi, int ch_heard, bool is_beacon)
{
    if (len < 12)
        return;
    uint16_t cap = (uint16_t)(body[10] | body[11] << 8);
    struct bss b;
    memset(&b, 0, sizeof b);
    memcpy(b.bssid, h->a3, 6);
    b.channel = (uint8_t)ch_heard;
    b.rssi = (int8_t)(rssi > 127 ? 127 : rssi);
    bool rsn = false, wpa1 = false, rsn_ok = false;
    for (size_t i = 12; i + 2 <= len;) {
        uint8_t id = body[i], l = body[i + 1];
        const uint8_t *v = body + i + 2;
        if (i + 2 + l > len)
            break;
        if (id == 0 && l <= 32) {
            memcpy(b.ssid, v, l);
            b.ssid[l] = 0;
        } else if ((id == 1 || id == 50) && b.nrates + l <= 16) {
            memcpy(b.rates + b.nrates, v, l);
            b.nrates += l;
        } else if (id == 3 && l >= 1) {
            b.channel = v[0];
        } else if (id == 48 && l >= 2) {
            rsn = true;
            /* group CCMP, a CCMP pairwise suite and a PSK AKM are what we speak */
            bool group_ccmp = l >= 6 && !memcmp(v + 2, "\x00\x0F\xAC\x04", 4);
            bool pair_ccmp = false, psk = false;
            size_t p = 6;
            if (l >= 6 && !memcmp(v + 2, "\x00\x0F\xAC", 3))
                b.grp = v[5];
            if (l >= p + 2) {
                size_t n = (size_t)(v[p] | v[p + 1] << 8);
                p += 2;
                for (size_t k = 0; k < n && p + 4 <= l; k++, p += 4) {
                    if (!memcmp(v + p, "\x00\x0F\xAC\x04", 4)) {
                        b.pw_ccmp = true;
                        pair_ccmp = true;
                    } else if (!memcmp(v + p, "\x00\x0F\xAC\x02", 4))
                        b.pw_tkip = true;
                }
            }
            if (l >= p + 2) {
                size_t n = (size_t)(v[p] | v[p + 1] << 8);
                p += 2;
                for (size_t k = 0; k < n && p + 4 <= l; k++, p += 4)
                    if (!memcmp(v + p, "\x00\x0F\xAC\x02", 4))
                        psk = true;
            }
            rsn_ok = group_ccmp && pair_ccmp && psk;
        } else if (id == 221 && l >= 4 && !memcmp(v, "\x00\x50\xF2\x01", 4)) {
            wpa1 = true;
        }
        i += 2u + l;
    }
    if (!(cap & 0x0010))
        b.security = WIFI_OPEN;
    else if (rsn && rsn_ok)
        b.security = WIFI_WPA2;
    else
        b.security = WIFI_UNSUPPORTED;
    (void)wpa1;
    b.seen = timer_ticks();
    if (!b.ssid[0])
        return;                                /* hidden networks are not supported */
    int slot = -1;
    for (int i = 0; i < nbss; i++)
        if (!memcmp(bsses[i].bssid, b.bssid, 6))
            slot = i;
    if (slot < 0) {
        if (nbss < MAX_BSS) {
            slot = nbss++;
        } else {                               /* replace the oldest */
            slot = 0;
            for (int i = 1; i < nbss; i++)
                if (bsses[i].seen < bsses[slot].seen)
                    slot = i;
        }
    }
    bsses[slot] = b;
    if (state >= S_AUTH && !memcmp(b.bssid, cur.bssid, 6)) {
        last_beacon = b.seen;
        if (state == S_UP) {
            wsup_set_beacon_interval(&sup, (uint32_t)(body[8] | body[9] << 8));
            wsup_heard(&sup, is_beacon);
        }
    }
}

/* One line of receive/transmit statistics, shown by `wifi status` (in the
 * message line) and written to the kernel log around every scan, so one
 * photographed screen tells whether the radio hears anything at all. */
static void debug_line(char *buf, size_t n)
{
    if (use_iwl) {
        ksnprintf(buf, n, "rx %u tx %u/%u (AX201)", hw.rx_frames, hw.tx_ok, hw.tx_tries);
        return;
    }
    int nf = ar9285_read_nf(&hw);
    const char *cal = hw.last_cal == 0 ? "ok" : hw.last_cal == -1 ? "offset-cal-timeout" : "nf-load-timeout";
    ksnprintf(buf, n, "rx %u crc %u phy %u tx %u/%u cal %s nf %d", hw.rx_frames, hw.rx_crc, hw.rx_phy,
              hw.tx_ok, hw.tx_tries, cal, nf);
}

static uint32_t scan_rx0, scan_crc0, scan_phy0;   /* statistics at the start of the current channel */

/* what the radio heard on the channel just finished */
static void scan_log_channel(int ch)
{
    kprintf("wifi: scan ch %d: %u frames received, %u CRC errors, %u PHY errors, %d networks known\n", ch,
            hw.rx_frames - scan_rx0, hw.rx_crc - scan_crc0, hw.rx_phy - scan_phy0, nbss);
}

static void scan_next(uint64_t now)
{
    if (scan_ch > 0)
        scan_log_channel(scan_ch);
    if (++scan_ch > 13) {
        scan_ch = 0;
        char msg[48];
        char dbg[96];
        ksnprintf(msg, sizeof msg, "scan finished, %d networks", nbss);
        set_state(S_IDLE, msg);
        debug_line(dbg, sizeof dbg);
        kprintf("wifi: scan totals: %s\n", dbg);
        if (scan_return)
            deadline = now;                    /* connect() picks it up below */
        return;
    }
    scan_rx0 = hw.rx_frames;
    scan_crc0 = hw.rx_crc;
    scan_phy0 = hw.rx_phy;
    if (tune(scan_ch)) {
        ar9285_set_rx_filter(&hw, AR_FILTER_UCAST | AR_FILTER_BCAST | AR_FILTER_BEACON);
        send_probe();
    }
    /* the retune (reset and calibration) takes a good while: the dwell is
     * counted from after it, so beacons are caught passively even if the
     * probe request never gets out */
    deadline = timer_ticks() + SCAN_DWELL;
}

static void start_scan(void)
{
    for (int i = 0; i < nbss; i++)             /* forget networks not heard for a minute */
        if (timer_ticks() - bsses[i].seen > 60000)
            bsses[i--] = bsses[--nbss];
    set_state(S_SCAN, "scanning");
    if (use_iwl) {
        scan_ch = 1;
        if (iwl_start_scan() != 0) {
            scan_return = 0;
            set_state(S_IDLE, "scan failed");
            return;
        }
        deadline = timer_ticks() + 4500;
        return;
    }
    scan_ch = 0;
    scan_next(timer_ticks());
}

/* ---- connecting ---- */

static void auto_schedule(uint64_t now)
{
    if (!want_ssid[0] || !auto_active)
        return;
    if (++auto_tries > WSUP_AUTO_MAX) {
        auto_active = false;
        auto_at = 0;
        wlog("autoconnect: giving up after %u attempts", WSUP_AUTO_MAX);
        return;
    }
    auto_fast = auto_tries == 1;
    auto_at = now + wsup_backoff_ms(auto_tries);
    wlog("autoconnect: attempt %u in %u ms%s", auto_tries, wsup_backoff_ms(auto_tries), auto_fast ? " (same AP, no scan)" : "");
}

static void fail(const char *why)
{
    have_ptk = have_gtk = false;
    set_state(S_IDLE, why);
    persist_mark_logs_dirty();
    auto_schedule(timer_ticks());
}

/* the link went away without the user asking: remember to come back, silently */
static void link_drop(const char *why)
{
    if (state == S_UP)
        pending_user = false;
    auto_active = true;
    auto_tries = 0;
    fail(why);
}

static bool pick_bss(void)
{
    int best = -1;
    for (int i = 0; i < nbss; i++)
        if (!strcmp(bsses[i].ssid, want_ssid) && (best < 0 || bsses[i].rssi > bsses[best].rssi))
            best = i;
    if (best < 0)
        return false;
    cur = bsses[best];
    return true;
}

static void begin_connect(uint64_t now)
{
    if (!pick_bss()) {
        fail("network not found");
        return;
    }
    if (cur.security == WIFI_UNSUPPORTED) {
        fail("this network's security (WEP, WPA1, WPA3-only or enterprise) is not supported");
        return;
    }
    if ((cur.security == WIFI_WPA2) != secure) {
        fail(secure ? "this network is open: connect without a password" : "this network needs a password");
        return;
    }
    memset(rate_ok, 0, sizeof rate_ok);
    for (int i = 0; i < cur.nrates; i++)
        for (size_t k = 0; k < ARRAY_SIZE(rates); k++)
            if ((cur.rates[i] & 0x7F) == rates[k].ieee)
                rate_ok[k] = true;
    rate_ok[0] = true;
    rate_idx = 0;
    for (int i = 0; i < (int)ARRAY_SIZE(rates); i++)       /* start at 12 Mbit/s or below */
        if (rate_ok[i] && rates[i].kbps <= 12000)
            rate_idx = i;
    rate_fail = rate_good = 0;
    have_ptk = have_gtk = replay_seen = false;
    tx_pn = 1;
    memset(rx_pn_min, 0, sizeof rx_pn_min);
    memset(rx_gpn_min, 0, sizeof rx_gpn_min);
    memset(&cnt, 0, sizeof cnt);
    rx_pn_reset_pending = false;
    if (!tune(cur.channel)) {
        wlog("tune failed on ch %d (use_iwl=%d)", cur.channel, use_iwl ? 1 : 0);
        fail("the radio failed to tune");
        return;
    }
    if (!use_iwl) {
        ar9285_set_bssid(&hw, cur.bssid, 0);
        ar9285_set_rx_filter(&hw, AR_FILTER_UCAST | AR_FILTER_BCAST | AR_FILTER_MCAST | AR_FILTER_BEACON);
    }
    char msg[80];
    ksnprintf(msg, sizeof msg, "connecting to %s (channel %d)", cur.ssid, cur.channel);
    set_state(S_AUTH, msg);
    tries = 0;
    last_beacon = now;
    send_auth();
    deadline = now + 300;
}

static void connected(void)
{
    if (state == S_UP) {                       /* a repeated message 3 or a PTK rekey: the link stayed up */
        wlog("keys installed again (rekey)");
        return;
    }
    char msg[80];
    ksnprintf(msg, sizeof msg, "connected to %s", cur.ssid);
    set_state(S_UP, msg);
    persist_mark_logs_dirty();
    wsup_arm(&sup, true);
    ksnprintf(wdev.name, sizeof wdev.name, "Wi-Fi %s", cur.ssid);
    net_set_active(&wdev);
    bool user = pending_user, was_auto = auto_active;
    (void)user; (void)was_auto;
    pending_user = false;
    auto_active = false;
    auto_at = 0;
    auto_tries = 0;
    bool play = wsnd_decide(&snd, user, timer_ticks());
    (void)play;
    wlog("keys installed, link up (silent update, like Windows)");
}

/* ---- CCMP ---- */

static size_t hdr_len(uint16_t fc)
{
    size_t n = 24;
    if ((fc & 0x000C) == FC_DATA && (fc & 0x0080))
        n += 2;                                /* QoS control */
    if ((fc & (FC_TODS | FC_FROMDS)) == (FC_TODS | FC_FROMDS))
        n += 6;
    if ((fc & 0x000C) == FC_DATA && (fc & 0x0080) && (fc & 0x8000))
        n += 4;                                /* HT control (QoS + order) */
    return n;
}

static void ccmp_params(const uint8_t *f, size_t hl, const uint8_t pn[6], uint8_t nonce[13], uint8_t *aad, size_t *alen)
{
    uint16_t fc = (uint16_t)(f[0] | f[1] << 8);
    bool qos = (fc & 0x000C) == FC_DATA && (fc & 0x0080);
    size_t qc = (fc & (FC_TODS | FC_FROMDS)) == (FC_TODS | FC_FROMDS) ? 30 : 24;
    nonce[0] = qos ? (f[qc] & 0x0F) : 0;
    memcpy(nonce + 1, f + 10, 6);              /* A2 */
    for (int i = 0; i < 6; i++)
        nonce[7 + i] = pn[5 - i];
    uint16_t mfc = (uint16_t)((fc & ~(0x0070 | 0x0800 | 0x1000 | 0x2000)) | FC_PROTECTED);
    if (qos)
        mfc &= (uint16_t)~0x8000;
    size_t n = 0;
    aad[n++] = (uint8_t)mfc;
    aad[n++] = (uint8_t)(mfc >> 8);
    memcpy(aad + n, f + 4, 18);                /* A1 A2 A3 */
    n += 18;
    aad[n++] = f[22] & 0x0F;                   /* sequence control: fragment number only */
    aad[n++] = 0;
    if (hl >= 30 && (fc & (FC_TODS | FC_FROMDS)) == (FC_TODS | FC_FROMDS)) {
        memcpy(aad + n, f + 24, 6);
        n += 6;
    }
    if (qos) {
        aad[n++] = f[qc] & 0x0F;
        aad[n++] = 0;
    }
    *alen = n;
}

/* decrypts in place; returns the plaintext length after the MAC header, or
 * -1 (replayed / malformed / MIC failure; *why says which, for the log).
 * The key id in the CCMP header is ignored: pairwise frames use the PTK,
 * group frames the one GTK. The PN replay counter is per TID (the QoS TC
 * is nonce[0]; 0 for non-QoS frames). */
static long ccmp_decrypt(uint8_t *f, size_t len, size_t hl, bool group, const char **why)
{
    *why = "short or no ExtIV";
    if (len < hl + 8 + 8 || !(f[hl + 3] & 0x20))
        return -1;
    uint8_t pn[6] = { f[hl], f[hl + 1], f[hl + 4], f[hl + 5], f[hl + 6], f[hl + 7] };
    uint64_t pnv = 0;
    for (int i = 5; i >= 0; i--)
        pnv = pnv << 8 | pn[i];
    uint8_t nonce[13], aad[32];
    size_t alen;
    ccmp_params(f, hl, pn, nonce, aad, &alen);
    uint64_t *min = (group ? rx_gpn_min : rx_pn_min) + (nonce[0] & 15);
    if (pnv < *min) {
        cnt.replay++;
        *why = "replay";
        return -1;
    }
    size_t clen = len - hl - 8 - 8;
    uint8_t *ct = f + hl + 8;
    *why = "MIC mismatch";
    if (aes_ccm_open(group ? gtk : tk, nonce, aad, alen, ct, clen, ct + clen, ct))
        return -1;
    *min = pnv + 1;
    memmove(f + hl, ct, clen);
    return (long)clen;
}

/* ---- sending data ---- */

static int send_data(const uint8_t *da, uint16_t ethertype, const void *payload, size_t plen, bool encrypt)
{
    uint8_t f[BUFSZ];
    if (24 + 8 + 8 + plen + 8 > sizeof f)
        return -EMSGSIZE;
    struct hdr80211 *h = (struct hdr80211 *)f;
    h->fc = FC_DATA | FC_TODS | (encrypt ? FC_PROTECTED : 0);
    h->dur = 0;
    memcpy(h->a1, cur.bssid, 6);
    memcpy(h->a2, hw.mac, 6);
    memcpy(h->a3, da, 6);
    h->seq = (uint16_t)((seqno++ & 0xFFF) << 4);
    size_t n = 24, body = n + (encrypt ? 8 : 0);
    static const uint8_t snap[6] = { 0xAA, 0xAA, 0x03, 0, 0, 0 };
    memcpy(f + body, snap, 6);
    put_be16(f + body + 6, ethertype);
    memcpy(f + body + 8, payload, plen);
    size_t blen = 8 + plen;
    if (encrypt) {
        uint8_t pn[6];
        for (int i = 0; i < 6; i++)
            pn[i] = (uint8_t)(tx_pn >> (8 * i));
        tx_pn++;
        f[n] = pn[0];
        f[n + 1] = pn[1];
        f[n + 2] = 0;
        f[n + 3] = 0x20;                       /* ExtIV, key id 0 */
        memcpy(f + n + 4, pn + 2, 4);
        uint8_t nonce[13], aad[32];
        size_t alen;
        ccmp_params(f, 24, pn, nonce, aad, &alen);
        aes_ccm_seal(tk, nonce, aad, alen, f + body, blen, f + body, f + body + blen);
        blen += 8;
    }
    tx_next_data = true;
    return tx_frame(f, body + blen, rates[rate_idx].code, false);
}

/* ---- WPA2 4-way handshake ---- */

static void eapol_mic(uint8_t *frame, size_t len, uint8_t mic[16])
{
    struct eapol_key *k = (struct eapol_key *)frame;
    uint8_t full[20];
    memset(k->mic, 0, 16);
    hmac_sha1(kck, 16, frame, len, full);
    memcpy(mic, full, 16);
}

static void send_eapol(uint16_t info, const uint8_t replay[8], const uint8_t *nonce, const uint8_t *data, size_t dlen, uint16_t keylen)
{
    uint8_t f[sizeof(struct eapol_key) + 64];
    memset(f, 0, sizeof f);
    struct eapol_key *k = (struct eapol_key *)f;
    size_t total = sizeof *k + dlen;
    k->ver = 1;
    k->type = 3;
    put_be16(k->len, (uint16_t)(total - 4));
    k->desc = 2;
    put_be16(k->info, info);
    put_be16(k->keylen, keylen);
    memcpy(k->replay, replay, 8);
    if (nonce)
        memcpy(k->nonce, nonce, 32);
    put_be16(k->datalen, (uint16_t)dlen);
    if (dlen)
        memcpy(f + sizeof *k, data, dlen);
    uint8_t mic[16];
    eapol_mic(f, total, mic);
    memcpy(k->mic, mic, 16);
    send_data(cur.bssid, 0x888E, f, total, have_ptk);
}

static void derive_ptk(void)
{
    uint8_t data[76], ptk[48];
    bool mine_first = memcmp(hw.mac, cur.bssid, 6) < 0;
    memcpy(data, mine_first ? hw.mac : cur.bssid, 6);
    memcpy(data + 6, mine_first ? cur.bssid : hw.mac, 6);
    bool snonce_first = memcmp(snonce, anonce, 32) < 0;
    memcpy(data + 12, snonce_first ? snonce : anonce, 32);
    memcpy(data + 44, snonce_first ? anonce : snonce, 32);
    ieee80211_prf(pmk, 32, "Pairwise key expansion", data, sizeof data, ptk, sizeof ptk);
    memcpy(kck, ptk, 16);
    memcpy(kek, ptk + 16, 16);
    memcpy(pending_tk, ptk + 32, 16);
    if (!have_ptk)
        memcpy(tk, pending_tk, 16);
}

/* finds the GTK key data encapsulation in decrypted key data */
static bool take_gtk(const uint8_t *d, size_t n)
{
    for (size_t i = 0; i + 2 <= n;) {
        uint8_t id = d[i], l = d[i + 1];
        if (id == 0xDD && l == 0 && i + 2 == n)
            break;                             /* padding */
        if (i + 2 + l > n)
            break;
        if (id == 0xDD && l >= 6 + 16 && !memcmp(d + i + 2, "\x00\x0F\xAC\x01", 4)) {
            gtk_id = d[i + 6] & 3;
            memcpy(gtk, d + i + 8, 16);
            have_gtk = true;
            memset(rx_gpn_min, 0, sizeof rx_gpn_min);   /* new GTK: the AP restarts its group PN */
            return true;
        }
        i += 2u + l;
    }
    return false;
}

static void eapol_input(uint8_t *f, size_t len)
{
    if (len < sizeof(struct eapol_key) || f[1] != 3)
        return;
    struct eapol_key *k = (struct eapol_key *)f;
    size_t total = 4u + be16(k->len);
    size_t dlen = be16(k->datalen);
    if (total > len || sizeof *k + dlen > total || k->desc != 2)
        return;
    uint16_t info = be16(k->info);
    if ((info & KI_VERSION) != 2)
        return;                                /* only HMAC-SHA1 / AES key wrap */
    if (replay_seen && memcmp(k->replay, last_replay, 8) <= 0)
        return;
    uint8_t *data = f + sizeof *k;
    if ((info & KI_PAIRWISE) && (info & KI_ACK) && !(info & KI_MIC)) {          /* message 1 */
        memcpy(anonce, k->nonce, 32);
        random_bytes(snonce, 32);
        derive_ptk();
        memcpy(last_replay, k->replay, 8);
        replay_seen = true;
        if (state == S_UP) {
            wlog("PTK rekey message 1: link kept up");
            rx_pn_reset_pending = true;
        } else {
            set_state(S_KEYS, "authenticating (WPA2)");
            deadline = timer_ticks() + 3000;
        }
        send_eapol(KI_PAIRWISE | KI_MIC | 2, k->replay, snonce, rsn_ie, sizeof rsn_ie, be16(k->keylen));
        return;
    }
    if (!(info & KI_MIC))
        return;
    uint8_t mic[16], got[16];
    memcpy(got, k->mic, 16);
    eapol_mic(f, total, mic);
    if (crypto_memcmp(mic, got, 16)) {
        kprintf("wifi: EAPOL-Key MIC mismatch\n");
        wlog("handshake: EAPOL-Key MIC mismatch");
        return;
    }
    memcpy(last_replay, k->replay, 8);
    uint8_t plain[256];
    size_t plen = 0;
    if ((info & KI_ENCDATA) && dlen >= 16 && dlen <= sizeof plain + 8 && dlen % 8 == 0) {
        if (aes_key_unwrap(kek, data, dlen, plain)) {
            wlog("handshake: key data unwrap failed");
            return;
        }
        plen = dlen - 8;
    }
    if ((info & KI_PAIRWISE) && (info & KI_INSTALL) && (info & KI_ACK)) {      /* message 3 */
        if (!take_gtk(plain, plen)) {
            kprintf("wifi: message 3 carried no group key\n");
            wlog("handshake: message 3 carried no group key");
        }
        send_eapol(KI_PAIRWISE | KI_MIC | KI_SECURE | 2, k->replay, NULL, NULL, 0, 0);
        memcpy(tk, pending_tk, 16);
        have_ptk = true;
        if (rx_pn_reset_pending) {             /* a rekeyed PTK restarts the AP's packet numbers */
            rx_pn_reset_pending = false;
            tx_pn = 1;
            memset(rx_pn_min, 0, sizeof rx_pn_min);
        }
        connected();
    } else if (!(info & KI_PAIRWISE) && (info & KI_ACK)) {                    /* group key update */
        if (take_gtk(plain, plen)) {
            send_eapol(KI_MIC | KI_SECURE | 2, k->replay, NULL, NULL, 0, 0);
            wlog("group key update ok (id %d)", gtk_id);
        } else {
            wlog("handshake: group key update carried no key");
        }
    }
}

/* ---- receiving ---- */

static void data_input(uint8_t *f, size_t len)
{
    uint16_t fc = (uint16_t)(f[0] | f[1] << 8);
    if ((fc & (FC_TODS | FC_FROMDS)) != FC_FROMDS || memcmp(f + 10, cur.bssid, 6))
        return;
    if (state == S_UP)
        wsup_heard(&sup, false);               /* any data frame from the AP proves it is there */
    if ((fc & 0x00F0) & 0x0040)
        return;                                /* null (no data) frames */
    size_t hl = hdr_len(fc);
    if (len < hl + 8)
        return;
    bool group = f[4] & 1;                     /* A1 multicast */
    size_t blen = len - hl;
    cnt.rx_data++;
    if (group)
        cnt.rx_group++;
    else
        cnt.rx_ucast++;
    if (fc & FC_PROTECTED) {
        cnt.rx_prot++;
        if (!(group ? have_gtk : have_ptk))
            return;
        const char *why;
        long n = ccmp_decrypt(f, len, hl, group, &why);
        if (n < 0) {
            if (group)
                cnt.dec_fail_g++;
            else
                cnt.dec_fail_p++;
            if (++lk_dec_fail % 32 == 1)
                wlog("decrypt fail #%u (%s, %s)", lk_dec_fail, group ? "group" : "pairwise", why);
            if (cnt.fail_logged < 3) {
                cnt.fail_logged++;
                uint64_t pnv = (uint64_t)f[hl] | (uint64_t)f[hl + 1] << 8 | (uint64_t)f[hl + 4] << 16 |
                               (uint64_t)f[hl + 5] << 24 | (uint64_t)f[hl + 6] << 32 | (uint64_t)f[hl + 7] << 40;
                kprintf("wifi: decrypt fail #%u (%s, %s): fc %04x hdrlen %u keyid %u pn %012lx len %u\n",
                        cnt.fail_logged, group ? "group" : "pairwise", why, fc, (unsigned)hl,
                        (f[hl + 3] >> 6) & 3, (unsigned long)pnv, (unsigned)len);
            }
            return;
        }
        if (group)
            cnt.dec_ok_g++;
        else
            cnt.dec_ok_p++;
        blen = (size_t)n;
    } else if (secure && have_ptk) {
        /* cleartext after keys are set: only the handshake may pass */
        if (blen < 8 || be16(f + hl + 6) != 0x888E)
            return;
    }
    uint8_t *b = f + hl;
    if (blen < 8 || b[0] != 0xAA || b[1] != 0xAA || b[2] != 0x03)
        return;
    uint16_t type = be16(b + 6);
    if (type == 0x888E) {
        eapol_input(b + 8, blen - 8);
        return;
    }
    if (state != S_UP || net_active() != &wdev)
        return;
    /* rebuild an Ethernet frame in front of the payload: DA = A1, SA = A3 */
    uint8_t *eth = b + 8 - 14;
    uint8_t da[6], sa[6];
    memcpy(da, f + 4, 6);
    memcpy(sa, f + 16, 6);
    memcpy(eth, da, 6);
    memcpy(eth + 6, sa, 6);
    put_be16(eth + 12, type);
    cnt.to_ip++;
    net_rx(eth, blen - 8 + 14);
}

static void mgmt_input(uint8_t *f, size_t len, int rssi, uint64_t now)
{
    const struct hdr80211 *h = (const struct hdr80211 *)f;
    uint16_t st = h->fc & 0x00F0;
    const uint8_t *body = f + 24;
    size_t blen = len - 24;
    int ch = state == S_SCAN ? scan_ch : cur.channel;
    if (st == ST_BEACON || st == ST_PROBE_RESP) {
        parse_beacon(h, body, blen, rssi, ch, st == ST_BEACON);
        return;
    }
    if (state < S_AUTH || memcmp(h->a3, cur.bssid, 6) || memcmp(h->a1, hw.mac, 6))
        return;
    if (state == S_UP)
        wsup_heard(&sup, false);
    if (st == ST_AUTH && state == S_AUTH && blen >= 6) {
        uint16_t seq = (uint16_t)(body[2] | body[3] << 8), status = (uint16_t)(body[4] | body[5] << 8);
        if (seq != 2)
            return;
        if (status) {
            char msg[48];
            ksnprintf(msg, sizeof msg, "authentication refused (status %u)", status);
            fail(msg);
            return;
        }
        set_state(S_ASSOC, "associating");
        tries = 0;
        send_assoc();
        deadline = now + 300;
    } else if (st == ST_ASSOC_RESP && state == S_ASSOC && blen >= 6) {
        uint16_t status = (uint16_t)(body[2] | body[3] << 8);
        if (status) {
            char msg[64];
            ksnprintf(msg, sizeof msg, "association refused (status %u)", status);
            fail(msg);
            return;
        }
        aid = (uint16_t)((body[4] | body[5] << 8) & 0x3FFF);
        lk_assoc_ok++;
        wlog("assoc ok, aid %u, %s", aid, secure ? "waiting for keys" : "open network");
        if (use_iwl)
            iwl_set_assoc(cur.bssid, aid);
        else
            ar9285_set_bssid(&hw, cur.bssid, aid);
        if (secure) {
            set_state(S_KEYS, "waiting for the access point's keys");
            deadline = now + 4000;
        } else {
            connected();
        }
    } else if (st == ST_DEAUTH || st == ST_DISASSOC) {
        uint16_t reason = blen >= 2 ? (uint16_t)(body[0] | body[1] << 8) : 0;
        char msg[64];
        lk_deauth++;
        wlog("%s rx, reason %u, was state %d, %u ms since beacon", st == ST_DEAUTH ? "deauth" : "disassoc", reason,
             state, (unsigned)(now - last_beacon));
        ksnprintf(msg, sizeof msg, "disconnected by the access point (reason %u)", reason);
        link_drop(msg);
    }
}

void wifi_rx_mpdu(const uint8_t *mpdu, size_t len, int rssi, uint8_t channel)
{
    (void)channel;
    if (!use_iwl || len < 24 || len > BUFSZ)
        return;
    uint8_t buf[BUFSZ];
    memcpy(buf, mpdu, len);
    hw.rx_frames++;
    uint64_t now = timer_ticks();
    last_rx_tick = now;
    uint16_t fc = (uint16_t)(buf[0] | buf[1] << 8);
    if ((fc & 0x000C) == FC_MGMT)
        mgmt_input(buf, len, rssi, now);
    else if ((fc & 0x000C) == FC_DATA && state >= S_ASSOC)
        data_input(buf, len);
}

static void rx_poll(uint64_t now)
{
    if (use_iwl)
        return;
    for (int budget = 0; budget < NRX; budget++) {
        struct ar_desc *d = &rxd[rx_next];
        int len, rssi, rate, ok;
        if (!ar9285_rx_desc_done(d, &len, &rssi, &rate, &ok))
            break;
        hw.rx_frames++;
        {
            unsigned errs = ar9285_rx_desc_errors(d);
            if (errs & 1)
                hw.rx_crc++;
            if (errs & 2)
                hw.rx_phy++;
        }
        last_rx_tick = now;
        (void)rate;
        if (ok && len >= 24 + 4 && len <= BUFSZ) {
            uint8_t *f = rxbuf[rx_next];
            size_t flen = (size_t)len - 4;     /* the chip leaves the FCS on */
            uint16_t fc = (uint16_t)(f[0] | f[1] << 8);
            if ((fc & 0x000C) == FC_MGMT)
                mgmt_input(f, flen, rssi, now);
            else if ((fc & 0x000C) == FC_DATA && state >= S_ASSOC) {
                /* The MAC pads a header whose length is not a multiple of 4
                 * (QoS data: 26 bytes) with 2 bytes before the body, as
                 * ath9k_cmn_rx_skb_postprocess describes ("Remove pad"; padsize =
                 * padpos & 3, only when a payload follows). Close the gap. */
                size_t hl = hdr_len(fc), pad = hl & 3;
                if (pad && flen >= hl + pad) {
                    memmove(f + hl, f + hl + pad, flen - hl - pad);
                    flen -= pad;
                }
                data_input(f, flen);
            }
        }
        ar9285_rx_desc_init(d, rxd_addr((rx_next + 1) % NRX), (uint32_t)rxbuf_phys[rx_next], BUFSZ);
        rx_next = (rx_next + 1) % NRX;
    }
    if (now - last_rx_tick > 3000 && state != S_IDLE) {   /* receiver stalled: restart it */
        last_rx_tick = now;
        ar9285_rx_start(&hw, rxd_addr(rx_next));
    }
}

/* ---- the state machine, every timer tick ---- */

void wifi_poll(void)
{
    iwl_poll();
    if (!present)
        return;
    uint64_t now = timer_ticks();
    rx_poll(now);
    tx_reap();
    /* link supervision: counts only time in which this function ran (see wifi_sup.h) */
    int sv = wsup_poll(&sup, now);
    if (state == S_UP) {
        if (sv == WSUP_PROBE) {
            wlog("silent %u ms (%u beacon intervals), max poll gap %u: probe %u", sup.silent_ms,
                 sup.silent_ms / sup.beacon_ms, sup.max_gap, sup.probes);
            probe_ap();
        } else if (sv == WSUP_LOST) {
            wlog("beacon loss: %u ms silent, %u ms since beacon (wall), %u ms since poll, %u probes unanswered",
                 sup.silent_ms, (unsigned)(now - last_beacon), (unsigned)(now - sup.last_poll), sup.probes);
            link_drop("connection lost (no beacons)");
            return;
        }
    }
    {
        static unsigned d0, o0, a0;
        unsigned d, o, a;
        net_dhcp_counts(&d, &o, &a);
        if (d != d0 || o != o0 || a != a0) {
            wlog("dhcp: discover %u offer %u ack %u", d, o, a);
            d0 = d;
            o0 = o;
            a0 = a;
        }
    }
    if (use_iwl && state == S_SCAN && (iwl_scan_done() || now >= deadline)) {
        char msg[48];
        ksnprintf(msg, sizeof msg, "scan finished, %d networks", nbss);
        set_state(S_IDLE, msg);
        if (scan_return)
            deadline = now;
        else
            return;
    }
    if (now < deadline)
        return;
    switch (state) {
    case S_SCAN:
        if (use_iwl)
            break;
        scan_next(now);
        break;
    case S_IDLE:
        deadline = now + 1000;
        if (scan_return) {
            scan_return = 0;
            begin_connect(now);
        } else if (auto_at && now >= auto_at && want_ssid[0]) {
            auto_at = 0;
            wlog("autoconnect: attempt %u starts", auto_tries);
            if (auto_fast && pick_bss()) {
                begin_connect(now);
            } else {
                scan_return = 1;
                start_scan();
            }
        }
        if (state == S_IDLE && auto_at)
            deadline = auto_at > now ? auto_at : now + 100;
        break;
    case S_AUTH:
        if (++tries > 4) {
            fail("the access point does not answer (authentication)");
            break;
        }
        send_auth();
        deadline = now + 300;
        break;
    case S_ASSOC:
        if (++tries > 4) {
            fail("the access point does not answer (association)");
            break;
        }
        send_assoc();
        deadline = now + 300;
        break;
    case S_KEYS:
        fail(replay_seen ? "the WPA2 handshake did not finish: wrong password?" :
                           "the access point did not start the WPA2 handshake");
        break;
    case S_UP:
        deadline = now + 1000;
        break;
    }
}

/* ---- network device ---- */

static bool wdev_link(struct netdev *d)
{
    (void)d;
    return state == S_UP;
}

static int wdev_send(struct netdev *d, const void *frame, size_t len)
{
    (void)d;
    if (state != S_UP)
        return -ENETDOWN;
    if (len < 14)
        return -EINVAL;
    const uint8_t *e = frame;
    return send_data(e, be16(e + 12), e + 14, len - 14, secure);
}

static void wdev_poll(struct netdev *d)
{
    (void)d;                                   /* wifi_poll() does the work */
}

/* ---- system call ---- */

int wifi_ctl(int op, void *arg, size_t count)
{
    if (iwl_seen() && !use_iwl)
        return iwl_ctl(op, arg, count);
    if (!present)
        return -ENODEV;
    switch (op) {
    case WIFI_STATUS: {
        struct wifi_status *s = arg;
        memset(s, 0, sizeof *s);
        s->state = state == S_IDLE ? WIFI_S_IDLE : state == S_SCAN ? WIFI_S_SCANNING :
                   state == S_UP ? WIFI_S_CONNECTED : WIFI_S_CONNECTING;
        if (state >= S_AUTH) {
            strlcpy(s->ssid, cur.ssid, sizeof s->ssid);
            memcpy(s->bssid, cur.bssid, 6);
            s->channel = cur.channel;
            s->rssi = cur.rssi;
        }
        for (int i = 0; i < nbss; i++)
            if (state >= S_AUTH && !memcmp(bsses[i].bssid, cur.bssid, 6))
                s->rssi = bsses[i].rssi;
        s->rate_kbps = state == S_UP ? rates[rate_idx].kbps : 0;
        if (state == S_UP) {
            strlcpy(s->message, message, sizeof s->message);
        } else {                               /* `wifi status` doubles as `wifi debug`: add the counters */
            char dbg[96];
            debug_line(dbg, sizeof dbg);
            ksnprintf(s->message, sizeof s->message, "%s | %s", message, dbg);
        }
        strlcpy(s->chip, use_iwl ? "Intel AX201" : "Atheros AR9285", sizeof s->chip);
        {
            unsigned disc, offer, ack;
            net_dhcp_counts(&disc, &offer, &ack);
            const char *pw = cur.pw_ccmp && cur.pw_tkip ? "CCMP+TKIP" : cur.pw_ccmp ? "CCMP" :
                             cur.pw_tkip ? "TKIP" : "?";
            const char *gr = cur.grp == 4 ? "CCMP" : cur.grp == 2 ? "TKIP" : "?";
            ksnprintf(s->counters, sizeof s->counters,
                      "rx data %u (unicast %u, group %u), protected %u\n"
                      "decrypt ok %u pairwise %u group, fail %u pairwise %u group, replay %u\n"
                      "to IP stack %u, tx data %u, acked %u\n"
                      "AP ciphers %s/%s (pairwise/group), GTK id %d %s\n"
                      "DHCP discover %u, offer %u, ack %u\n"
                      "max poll gap %u ms, beacons %u missed %u, losses %u, deauths %u\n"
                      "last link event: %s\n",
                      cnt.rx_data, cnt.rx_ucast, cnt.rx_group, cnt.rx_prot,
                      cnt.dec_ok_p, cnt.dec_ok_g, cnt.dec_fail_p, cnt.dec_fail_g, cnt.replay,
                      cnt.to_ip, cnt.tx_data, cnt.tx_acked,
                      state >= S_AUTH ? pw : "-", state >= S_AUTH ? gr : "-", gtk_id,
                      have_gtk ? "installed" : "not installed", disc, offer, ack,
                      sup.max_gap, sup.beacons, sup.missed, sup.losses, lk_deauth,
                      wlog_seq ? wlog_buf[(wlog_seq - 1) % WLOG_LINES] : "(none)");
        }
        return 0;
    }
    case WIFI_SCAN:
        if (radio_off)
            return -ENETDOWN;
        if (state == S_SCAN)
            return 0;
        if (state != S_IDLE)
            return -EBUSY;
        start_scan();
        return 0;
    case WIFI_RESULTS: {
        struct wifi_bss *out = arg;
        size_t n = 0;
        for (int i = 0; i < nbss && n < count; i++, n++) {
            memset(&out[n], 0, sizeof out[n]);
            strlcpy(out[n].ssid, bsses[i].ssid, sizeof out[n].ssid);
            memcpy(out[n].bssid, bsses[i].bssid, 6);
            out[n].channel = bsses[i].channel;
            out[n].rssi = bsses[i].rssi;
            out[n].security = bsses[i].security;
        }
        return (int)n;
    }
    case WIFI_CONNECT: {
        const struct wifi_connect *c = arg;
        if (radio_off)
            return -ENETDOWN;
        if (state != S_IDLE && state != S_UP)
            return -EBUSY;
        if (state == S_UP)
            send_deauth();
        auto_active = false;
        auto_at = 0;
        pending_user = true;
        wlog("user connect to %s", c->ssid);
        strlcpy(want_ssid, c->ssid, sizeof want_ssid);
        strlcpy(last_ssid, c->ssid, sizeof last_ssid);
        size_t plen = strnlen(c->passphrase, sizeof c->passphrase);
        secure = plen > 0;
        if (secure) {
            if (plen < 8 || plen > 63)
                return -EINVAL;
            set_state(S_IDLE, "preparing the key");
            pbkdf2_sha1(c->passphrase, plen, (const uint8_t *)want_ssid, strlen(want_ssid), 4096, pmk, 32);
        }
        build_rsn_ie();
        tries = 0;
        if (pick_bss()) {
            begin_connect(timer_ticks());
        } else {
            scan_return = 1;
            start_scan();
        }
        return 0;
    }
    case WIFI_RECONNECT:
        if (radio_off)
            return -ENETDOWN;
        if (!last_ssid[0])
            return -ENOENT;
        if (state != S_IDLE)
            return -EBUSY;
        wlog("user reconnect to %s", last_ssid);
        auto_active = false;
        auto_at = 0;
        pending_user = true;
        strlcpy(want_ssid, last_ssid, sizeof want_ssid);
        build_rsn_ie();
        tries = 0;
        if (pick_bss()) {
            begin_connect(timer_ticks());
        } else {
            scan_return = 1;
            start_scan();
        }
        return 0;
    case WIFI_RADIO: {
        bool off = !*(const int *)arg;
        if (off == radio_off)
            return 0;
        radio_off = off;
        if (off) {
            if (state >= S_AUTH)
                send_deauth();
            wlog("radio off (airplane mode)");
            want_ssid[0] = 0;
            scan_return = 0;
            auto_active = false;
            auto_at = 0;
            pending_user = false;
            fail("airplane mode");
        } else {
            wlog("radio on");
        }
        return 0;
    }
    case WIFI_DISCONNECT: {
        bool was_up = state == S_UP;
        if (state >= S_AUTH)
            send_deauth();
        wlog("user disconnect");
        want_ssid[0] = 0;
        scan_return = 0;
        auto_active = false;
        auto_at = 0;
        pending_user = false;
        fail("disconnected");
        (void)was_up;
        return 0;
    }
    }
    return -EINVAL;
}

/* ---- start-up ---- */

/* why there is no Wi-Fi, in words; shown by `wifi status` when there is no card */
static char diag[96] = "wifi: not initialised";

const char *wifi_diag(void)
{
    return iwl_seen() ? iwl_diag() : diag;
}

static const char *vendor_name(uint16_t v)
{
    switch (v) {
    case 0x8086: return "Intel";
    case 0x168C: return "Atheros/Qualcomm";
    case 0x14E4: return "Broadcom";
    case 0x10EC: return "Realtek";
    case 0x1814: return "Ralink/MediaTek";
    case 0x11AB: return "Marvell";
    case 0x1969: return "Atheros/Qualcomm";
    default:     return "unknown vendor";
    }
}

static void diag_fail(const char *fmt, ...) __attribute__((format(printf, 1, 2)));
static void diag_fail(const char *fmt, ...)
{
    va_list ap;
    va_start(ap, fmt);
    kvsnprintf(diag, sizeof diag, fmt, ap);
    va_end(ap);
    boot_warn("%s", diag);
}

/* PCIe Link Control register (capability 0x10, offset 0x10) or -1 if the
 * function has no PCI Express capability. */
static int pcie_link_control(const struct pci_dev *p)
{
    if (!(pci_read16(p, 0x06) & 0x10))
        return -1;
    uint8_t cap = pci_read8(p, 0x34) & 0xfc;
    for (int n = 0; cap && n < 48; n++) {
        if (pci_read8(p, cap) == 0x10)
            return pci_read16(p, cap + 0x10);
        cap = pci_read8(p, cap + 1) & 0xfc;
    }
    return -1;
}

/* ath_pci_aspm_init (ath9k pci.c:819-875): ASPM counts as enabled when the
 * parent bridge's Link Control has L0s or L1 on. The parent is the PCI
 * bridge whose secondary bus is the card's bus; if it cannot be found the
 * card's own Link Control is used instead. */
static int aspm_enabled_on_link(const struct pci_dev *p)
{
    int lc = -1;
    for (int i = 0; i < pci_count(); i++) {
        const struct pci_info *e = pci_info_at(i);
        if (e->dev.class_code == 0x06 && e->dev.subclass == 0x04 &&
            pci_read8(&e->dev, 0x19) == p->bus) {
            lc = pcie_link_control(&e->dev);
            kprintf("wifi: parent bridge %02x:%02x.%x PCIe Link Control %#x\n", e->dev.bus, e->dev.slot,
                    e->dev.func, lc < 0 ? 0 : lc);
            break;
        }
    }
    if (lc < 0) {
        lc = pcie_link_control(p);
        kprintf("wifi: no parent bridge found, own PCIe Link Control %#x\n", lc < 0 ? 0 : lc);
    }
    return lc >= 0 && (lc & 0x3) != 0;
}

void wifi_init(void)
{
    /* any 0x0280 function ("other network controller") is a wireless card */
    const struct pci_info *wl = NULL;
    /* WP-295: pick by id first (an Intel Wi-Fi id of any class), then by class 0280; if the port scan found
     * neither, look through the ECAM window as well before giving up */
    for (int pass = 0; pass < 2 && !wl; pass++) {
        for (int i = 0; i < pci_count() && !wl; i++) {
            const struct pci_info *e = pci_info_at(i);
            if (iwl_match(e->dev.vendor, e->dev.device))
                wl = e;
        }
        for (int i = 0; i < pci_count() && !wl; i++) {
            const struct pci_info *e = pci_info_at(i);
            if (e->dev.class_code == 0x02 && e->dev.subclass == 0x80)
                wl = e;
        }
        if (!wl && pass == 0) {
            int added = pci_scan_ecam();
            kprintf("wifi: no wireless function in the port scan; ECAM pass added %d function(s)\n", added);
            if (!added)
                break;
        }
    }
    if (!wl) {
        diag_fail("wifi: no wireless PCI device in %d PCI functions (check Fn+F2 / BIOS WLAN switch)", pci_count());
        return;
    }
    if (iwl_candidate(wl)) {                              /* Intel AX200/AX201/AX211 ...: kernel/net/iwlwifi */
        iwl_probe(wl);
        if (iwl_running()) {
            use_iwl = true;
            memcpy(hw.mac, iwl_mac(), 6);
            memcpy(wdev.mac, iwl_mac(), 6);
            strlcpy(wdev.name, "Wi-Fi (not connected)", sizeof wdev.name);
            wdev.link_up = wdev_link;
            wdev.send = wdev_send;
            wdev.poll = wdev_poll;
            present = true;
            set_state(S_IDLE, "ready");
            boot_ok("Wi-Fi: Intel AX201, MAC %02x:%02x:%02x:%02x:%02x:%02x", hw.mac[0], hw.mac[1], hw.mac[2],
                    hw.mac[3], hw.mac[4], hw.mac[5]);
        }
        return;
    }
    if (wl->dev.vendor != 0x168C || wl->dev.device != 0x002B) {
        diag_fail("wifi: found %04x:%04x %s, no Monis driver for this chip", wl->dev.vendor,
                  wl->dev.device, vendor_name(wl->dev.vendor));
        return;
    }
    struct pci_dev dev = wl->dev, *p = &dev;
    uint32_t raw0 = pci_read32(p, 0x10), raw1 = pci_read32(p, 0x14);
    uint64_t bar = pci_bar(p, 0);
    kprintf("wifi: Atheros AR9285 %04x:%04x at %02x:%02x.%x, class %02x%02x%02x, BAR0 raw %#x BAR1 raw %#x "
            "-> address %#lx, PCI command %#x\n", dev.vendor, dev.device, dev.bus, dev.slot, dev.func,
            dev.class_code, dev.subclass, dev.prog_if, raw0, raw1, (unsigned long)bar, pci_read16(p, 0x04));
    pci_claim(p, "ar9285");
    if (!bar) {
        diag_fail("wifi: AR9285 BAR0 empty (raw %#x): BIOS did not assign it", raw0);
        return;
    }
    if (raw0 & 1) {
        diag_fail("wifi: AR9285 BAR0 is an I/O port BAR (raw %#x), expected memory", raw0);
        return;
    }
    pci_enable_dma(p);
    kprintf("wifi: PCI command after enable: %#x\n", pci_read16(p, 0x04));
    /* pci_enable_device: make sure the function is in D0 (PM capability). */
    if (pci_read16(p, 0x06) & 0x10) {
        uint8_t cap = pci_read8(p, 0x34) & 0xfc;
        for (int n = 0; cap && n < 48; n++) {
            if (pci_read8(p, cap) == 0x01) {
                uint16_t pmcsr = pci_read16(p, cap + 4);
                kprintf("wifi: PCI power state D%u\n", pmcsr & 3);
                if (pmcsr & 3) {
                    pci_write16(p, cap + 4, pmcsr & ~3);
                    mdelay(10);
                }
                break;
            }
            cap = pci_read8(p, cap + 1) & 0xfc;
        }
    }
    /* ath_pci_probe: clear the RETRY_TIMEOUT byte (config 0x41) so PCI
     * retries do not interfere with C3 CPU state. */
    {
        uint32_t v = pci_read32(p, 0x40);
        if (v & 0x0000ff00)
            pci_write32(p, 0x40, v & 0xffff00ff);
    }
    volatile uint8_t *regs = mmio_map(bar, 0x10000);
    kprintf("wifi: mmio_map(%#lx, 64K) -> %p\n", (unsigned long)bar, (void *)regs);
    if (!regs) {
        diag_fail("wifi: AR9285 mmio_map(%#lx) failed (cannot map the registers)", (unsigned long)bar);
        return;
    }
    if (ar9285_attach(&hw, regs, aspm_enabled_on_link(p)) < 0) {
        diag_fail("wifi: AR9285 init failed: %s", hw.err);
        return;
    }
    rxd_phys = dma_alloc_page();
    txd_phys = dma_alloc_page();
    if (!rxd_phys || !txd_phys) {
        diag_fail("wifi: Atheros AR9285 init failed: out of DMA memory for descriptors");
        return;
    }
    rxd = P2V(rxd_phys);
    txd = P2V(txd_phys);
    for (int i = 0; i < NRX; i += 2) {
        uint64_t a = dma_alloc_page();
        if (!a) {
            diag_fail("wifi: Atheros AR9285 init failed: out of DMA memory for RX buffers");
            return;
        }
        rxbuf_phys[i] = a;
        rxbuf_phys[i + 1] = a + BUFSZ;
        rxbuf[i] = P2V(a);
        rxbuf[i + 1] = P2V(a + BUFSZ);
    }
    for (int i = 0; i < NTX; i += 2) {
        uint64_t a = dma_alloc_page();
        if (!a) {
            diag_fail("wifi: Atheros AR9285 init failed: out of DMA memory for TX buffers");
            return;
        }
        txbuf_phys[i] = a;
        txbuf_phys[i + 1] = a + BUFSZ;
        txbuf[i] = P2V(a);
        txbuf[i + 1] = P2V(a + BUFSZ);
    }
    memcpy(wdev.mac, hw.mac, 6);
    strlcpy(wdev.name, "Wi-Fi (not connected)", sizeof wdev.name);
    wdev.link_up = wdev_link;
    wdev.send = wdev_send;
    wdev.poll = wdev_poll;
    present = true;
    set_state(S_IDLE, "ready");
    boot_ok("Wi-Fi: Atheros AR9285, MAC %02x:%02x:%02x:%02x:%02x:%02x", hw.mac[0], hw.mac[1], hw.mac[2],
            hw.mac[3], hw.mac[4], hw.mac[5]);
    if (!tune(6))
        boot_warn("Wi-Fi: the radio did not start: %s", hw.err);
}
