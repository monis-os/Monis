/* Intel High Definition Audio (WP-215): controller, codec walk, one output
 * stream.  Polled (no interrupts), like the network drivers.
 *
 * Bring-up: reset the link, set up the CORB/RIRB command rings (falling back
 * to the Immediate Command registers), find the codecs in STATESTS, walk the
 * audio function group, and for every usable output pin (default config says
 * line-out / speaker / headphone, not "not connected") find a path
 * pin -> [selector/mixer]* -> DAC by depth-first search over the connection
 * lists.  Every node on the path is powered, its amps unmuted at 0 dB, its
 * selector pointed along the path, EAPD switched on, and every DAC on a path is
 * bound to stream tag 1 with format 48 kHz/16 bit/stereo.  The master volume
 * is the DAC output amp (or the first amp on the path).
 *
 * The output stream plays a 4 x 4 KiB cyclic buffer described by a BDL. */
#include "hda.h"
#include "audio.h"
#include "pci.h"
#include "hw.h"
#include "lib.h"
#include "mm.h"
#include "arch.h"

/* ---- controller registers ---- */
#define GCAP     0x00
#define GCTL     0x08
#define STATESTS 0x0E
#define INTCTL   0x20
#define INTSTS   0x24
#define CORBLBASE 0x40
#define CORBUBASE 0x44
#define CORBWP   0x48
#define CORBRP   0x4A
#define CORBCTL  0x4C
#define CORBSIZE 0x4E
#define RIRBLBASE 0x50
#define RIRBUBASE 0x54
#define RIRBWP   0x58
#define RIRBCTL  0x5C
#define RIRBSIZE 0x5E
#define ICW      0x60
#define IRR      0x64
#define ICS      0x68
#define SD_BASE  0x80
#define SD_STRIDE 0x20
#define SD_CTL   0x00           /* 8-bit at +0: SRST(0) RUN(1); 8-bit at +2: tag<<4 */
#define SD_STS   0x03
#define SD_LPIB  0x04
#define SD_CBL   0x08
#define SD_LVI   0x0C
#define SD_FMT   0x12
#define SD_BDPL  0x18
#define SD_BDPU  0x1C

#define STREAM_TAG 1
#define STREAM_FMT 0x0011       /* 48 kHz base, x1 /1, 16 bit, 2 channels */
#define NBUF       8
#define BUFSZ      4096

/* ---- codec verbs ---- */
#define V_GET_PARAM     0xF00
#define V_GET_CONN_SEL  0xF01
#define V_GET_CONN_LIST 0xF02
#define V_GET_PINCFG    0xF1C
#define V_GET_SUBSYS    0xF20
#define V_SET_CONN_SEL  0x701
#define V_SET_POWER     0x705
#define V_SET_STREAM    0x706
#define V_SET_PINCTL    0x707
#define V_SET_EAPD      0x70C
#define V_GET_PINSENSE  0xF09
#define V_GET_GPIO_DATA 0xF15
#define V_GET_GPIO_MASK 0xF16
#define V_GET_GPIO_DIR  0xF17
#define V_SET_GPIO_DATA 0x715
#define V_SET_GPIO_MASK 0x716
#define V_SET_GPIO_DIR  0x717
#define V_SET_PINCFG0   0x71C   /* ..0x71F: bytes 0..3 of the default config */
#define V_SET_COEFIDX   0x500   /* 16-bit verbs below are sent through v4() */
#define V_SET_COEF      0x400
#define V4_SET_FORMAT   0x2
#define V4_SET_AMP      0x3

#define P_VENDOR   0x00
#define P_NODES    0x04
#define P_FGTYPE   0x05
#define P_WCAPS    0x09
#define P_PINCAPS  0x0C
#define P_AMPIN    0x0D
#define P_CONNLEN  0x0E
#define P_AMPOUT   0x12
#define P_GPIOCNT  0x11

#define W_OUT   0x0
#define W_IN    0x1
#define W_MIX   0x2
#define W_SEL   0x3
#define W_PIN   0x4

#define MAXNID 256
#define MAXCONN 32

struct widget {
    bool     valid;
    uint8_t  type;
    uint32_t caps, pincaps, pincfg, ampout, ampin;
    uint8_t  nconn;
    uint16_t conn[MAXCONN];
};

static volatile uint8_t *regs;
static struct pci_dev pdev;
static uint32_t *corb;
static uint64_t *rirb;
static unsigned corb_n, rirb_n, corb_wp, rirb_rp;
static bool use_corb, skl_plus;
static uint32_t sd;                         /* register offset of the output stream */
static uint32_t *bdl;
static uint64_t bdl_phys;
static uint8_t *ring;
static uint64_t last_lpib, played;

static int cad;                             /* the codec we drive */
static struct widget wd[MAXNID];
static int afg, afg_start, afg_count;
static uint32_t vendor_id, subsys_id;
static uint8_t dac_list[8];
static int ndac;
static struct { uint8_t nid; int8_t amp_idx; bool out; } vol_amps[8];
static int nvol;
static uint8_t vol_off[8], vol_steps[8];
static bool vol_mute_cap[8];
static char codec_desc[64], devname[48], gpio_state[40];

static uint8_t r8(uint32_t o) { return *(volatile uint8_t *)(regs + o); }
static uint16_t r16(uint32_t o) { return *(volatile uint16_t *)(regs + o); }
static uint32_t r32(uint32_t o) { return *(volatile uint32_t *)(regs + o); }
static void w8(uint32_t o, uint8_t v) { *(volatile uint8_t *)(regs + o) = v; }
static void w16(uint32_t o, uint16_t v) { *(volatile uint16_t *)(regs + o) = v; }
static void w32(uint32_t o, uint32_t v) { *(volatile uint32_t *)(regs + o) = v; }

static bool wait_bit(uint32_t reg, uint32_t mask, uint32_t want, int us)
{
    for (int i = 0; i < us / 10 + 1; i++) {
        if ((r32(reg) & mask) == want)
            return true;
        udelay(10);
    }
    return false;
}

/* ---- command transport ---- */

static bool xfer_corb(uint32_t cmd, uint32_t *resp)
{
    unsigned wp = (corb_wp + 1) % corb_n;
    corb[wp] = cmd;
    corb_wp = wp;
    __asm__ volatile("" ::: "memory");
    w16(CORBWP, (uint16_t)wp);
    for (int i = 0; i < 10000; i++) {
        if ((r16(RIRBWP) & 0xFF) != rirb_rp) {
            rirb_rp = (rirb_rp + 1) % rirb_n;
            uint64_t e = rirb[rirb_rp];
            if ((e >> 32) & 0x10)               /* unsolicited event: skip */
                continue;
            *resp = (uint32_t)e;
            return true;
        }
        udelay(2);
    }
    return false;
}

static bool xfer_imm(uint32_t cmd, uint32_t *resp)
{
    for (int i = 0; i < 1000 && (r16(ICS) & 1); i++)
        udelay(10);
    if (r16(ICS) & 1)
        return false;
    w16(ICS, r16(ICS) | 2);                     /* clear IRV (write 1) */
    w32(ICW, cmd);
    w16(ICS, r16(ICS) | 1);                     /* ICB: go */
    for (int i = 0; i < 1000; i++) {
        if ((r16(ICS) & 3) == 2) {
            *resp = r32(IRR);
            return true;
        }
        udelay(10);
    }
    return false;
}

static bool codec_cmd(int nid, uint32_t cmd20, uint32_t *resp)
{
    uint32_t cmd = ((uint32_t)cad << 28) | ((uint32_t)nid << 20) | (cmd20 & 0xFFFFF);
    uint32_t dummy;
    if (!resp)
        resp = &dummy;
    *resp = 0;
    return use_corb ? xfer_corb(cmd, resp) : xfer_imm(cmd, resp);
}

static uint32_t v12(uint32_t verb, uint32_t p8) { return (verb << 8) | (p8 & 0xFF); }
static uint32_t v4(uint32_t verb, uint32_t p16) { return (verb << 16) | (p16 & 0xFFFF); }

static uint32_t get(int nid, uint32_t verb, uint32_t p)
{
    uint32_t r;
    return codec_cmd(nid, v12(verb, p), &r) ? r : 0;
}

static void set(int nid, uint32_t verb, uint32_t p) { codec_cmd(nid, v12(verb, p), NULL); }

static void set_amp(int nid, bool out, int idx, int gain, bool mute)
{
    uint32_t p = (out ? 0x8000u : 0x4000u) | 0x3000u | ((uint32_t)idx << 8) |
                 (mute ? 0x80u : 0) | (uint32_t)(gain & 0x7F);
    if (out)
        p &= ~0x0F00u;                          /* index field is for input amps only */
    codec_cmd(nid, v4(V4_SET_AMP, p), NULL);
}

/* ---- codec quirks ---------------------------------------------------------
 * Realtek ALC269/272/274 hooks.  Pin overrides are applied ONLY when the
 * BIOS left every output pin "not connected" (then the walk would find no
 * path); the coefficient list is for init sequences that the generic walk
 * cannot know.
 *
 * ALC274 (Monster Tulpar T5 V19.2, Tongfang GK5CN6Z, subsystem 1d05:1088).
 * Linux (sound/hda/codecs/realtek/alc269.c, current master) has NO pin fixup for
 * 1d05:1088: its 0x1d05 entries are at lines 8372-8388 (GMxMRxx, GKxNRxx, ... with
 * NO_SHUTUP / HEADSET_MIC / SET_COEF_DEFAULTS, none for 1088), so the BIOS pin
 * configs are used as they are.  What Linux does for every ALC274: alc269_probe
 * (lines 9281-9286) sets variant ALC294, coef 0x6b |= 0x18 (UAJ mic Vref by verb)
 * and init_hook alc294_init = alc294_hp_init (lines 845-886: mute the HP pin amp,
 * HP pin control 0, coef 0x6f &= ~0xf, HP depop start on nid 0x58 coef 0 bit 15,
 * wait for coef 1 bit 7 to clear, coef 0x6f = 0xb) plus the HP JD reset of
 * alc_combo_jack_hp_jd_restart (lines 2873-2880: coef 0x4a bit 15 pulse).
 * NOT VERIFIED on the real Tulpar: all of it is taken from those sources. */
struct pin_override { uint8_t nid; uint32_t cfg; };
struct coef_write { uint8_t nid; uint16_t idx, val; };
#define QF_ALC294_INIT 0x1          /* Linux alc294_init sequence + HP JD reset + UAJ vref */
#define QF_AUTOMUTE    0x2          /* headphone jack mutes the speakers */
struct quirk {
    uint32_t vendor;
    const char *name;
    const struct pin_override *fallback;        /* internal speaker / headphone jack */
    int nfallback;
    const struct coef_write *coefs;
    int ncoefs;
    unsigned flags;
};

static const struct pin_override alc269_fb[] = {
    { 0x14, 0x90170110 },       /* fixed, internal, speaker */
    { 0x15, 0x03211020 },       /* jack, headphone out */
    { 0x21, 0x03211020 },
};
static const struct pin_override alc274_fb[] = {
    { 0x17, 0x90170110 },       /* speaker (bass) */
    { 0x14, 0x90170110 },       /* speaker */
    { 0x21, 0x03211020 },       /* headphone jack */
};
static const struct quirk quirks[] = {
    { 0x10ec0269, "Realtek ALC269", alc269_fb, 3, NULL, 0, 0 },
    { 0x10ec0272, "Realtek ALC272", alc269_fb, 3, NULL, 0, 0 },
    { 0x10ec0274, "Realtek ALC274", alc274_fb, 3, NULL, 0, QF_ALC294_INIT | QF_AUTOMUTE },
};

/* Subsystem table (codec vendor + subsystem vendor/device; device 0 = any device).
 * Codec vendor 0x10ec0000 means any Realtek codec. */
#define FX_NONE  0
#define FX_GPIO1 1                  /* GPIO1 high = speaker amp on (Linux alc_fixup_gpio1) */
struct sub_quirk {
    uint32_t vendor;
    uint16_t sub_vendor, sub_device;
    const char *name;
    int fixup;
};
static const struct sub_quirk sub_quirks[] = {
    { 0x10ec0274, 0x1d05, 0x1088, "Tongfang GK5CN6Z: no Linux fixup, BIOS pins", FX_NONE },
    { 0x10ec0274, 0x1d05, 0, "Tongfang ALC274: no Linux fixup", FX_NONE },
    { 0x10ec0000, 0x1043, 0, "ASUS Realtek: GPIO1 amp on", FX_GPIO1 },
};

static const struct sub_quirk *sub_quirk_lookup(uint32_t vendor, uint32_t subsys)
{
    const struct sub_quirk *best = NULL;
    for (size_t i = 0; i < ARRAY_SIZE(sub_quirks); i++) {
        const struct sub_quirk *q = &sub_quirks[i];
        if (q->vendor != vendor && !(q->vendor == 0x10ec0000 && (vendor >> 16) == 0x10ec))
            continue;
        if (q->sub_vendor != (subsys >> 16))
            continue;
        if (q->sub_device && q->sub_device != (subsys & 0xFFFF))
            continue;
        if (!best || (q->sub_device && !best->sub_device))
            best = q;
    }
    return best;
}

static const struct quirk *find_quirk(void)
{
    for (size_t i = 0; i < ARRAY_SIZE(quirks); i++)
        if (quirks[i].vendor == vendor_id)
            return &quirks[i];
    return NULL;
}

/* Boot-time self-test of the table lookup (cheap; logs only on failure). */
static void quirk_selftest(void)
{
    const struct sub_quirk *a = sub_quirk_lookup(0x10ec0274, 0x1d051088);
    const struct sub_quirk *b = sub_quirk_lookup(0x10ec0269, 0x10431234);
    const struct sub_quirk *c = sub_quirk_lookup(0x10ec0274, 0x1d051234);
    const struct sub_quirk *d = sub_quirk_lookup(0x10ec0274, 0x17aa1234);
    if (!(a && a->sub_device == 0x1088 && b && b->fixup == FX_GPIO1 && c && !c->sub_device && !d))
        kprintf("hda: WARNING quirk table self-test FAILED\n");
}

/* Realtek processing-coefficient access (index verb 0x5, data verb 0x4, read 0xC00). */
static uint32_t coef_read(int nid, int idx)
{
    codec_cmd(nid, v4(0x5, (uint32_t)idx), NULL);
    return get(nid, 0xC00, 0) & 0xFFFF;
}

static void coef_write(int nid, int idx, uint32_t val)
{
    codec_cmd(nid, v4(0x5, (uint32_t)idx), NULL);
    codec_cmd(nid, v4(0x4, val), NULL);
}

static void coef_update(int nid, int idx, uint32_t mask, uint32_t bits)
{
    coef_write(nid, idx, (coef_read(nid, idx) & ~mask) | (bits & mask));
}

/* Linux alc294_hp_init + alc294_init prerequisites.  The HP pin may be 0 (no jack). */
static void alc294_init(int hp_pin)
{
    coef_update(0x20, 0x6b, 0x0018, 0x0018);                            /* UAJ mic Vref by verb */
    if (hp_pin) {
        set_amp(hp_pin, true, 0, 0, true);                              /* mute HP amp */
        mdelay(100);
        set(hp_pin, V_SET_PINCTL, 0);
        coef_update(0x20, 0x6f, 0x000f, 0);                             /* HP depop: manual */
        coef_update(0x58, 0x00, 0x8000, 0x8000);                        /* HP depop start */
        uint32_t val = coef_read(0x58, 0x01);
        for (int i = 0; i < 20 && val != 0xFFFF && (val & 0x0080); i++) {
            mdelay(50);
            val = coef_read(0x58, 0x01);
        }
        coef_update(0x20, 0x6f, 0x000f, 0x000b);                        /* HP depop: auto */
        mdelay(50);
    }
    coef_update(0x20, 0x4a, 0x8000, 0x8000);                            /* reset HP JD */
    coef_update(0x20, 0x4a, 0x8000, 0);
}

/* ---- codec walk ---- */

static void read_widget(int nid)
{
    struct widget *w = &wd[nid];
    memset(w, 0, sizeof *w);
    w->caps = get(nid, V_GET_PARAM, P_WCAPS);
    w->type = (uint8_t)((w->caps >> 20) & 0xF);
    w->valid = true;
    if (w->caps & 0x04)                               /* output amp present */
        w->ampout = get(nid, V_GET_PARAM, P_AMPOUT);
    if (w->caps & 0x02)
        w->ampin = get(nid, V_GET_PARAM, P_AMPIN);
    if (w->caps & 0x08) {                             /* amp param override */
        /* otherwise the AFG defaults apply; filled in by the caller */
    } else {
        w->ampout = wd[afg].ampout;
        w->ampin = wd[afg].ampin;
    }
    if (w->type == W_PIN) {
        w->pincaps = get(nid, V_GET_PARAM, P_PINCAPS);
        w->pincfg = get(nid, V_GET_PINCFG, 0);
    }
    if (w->caps & 0x100) {                            /* has a connection list */
        uint32_t cl = get(nid, V_GET_PARAM, P_CONNLEN);
        unsigned n = cl & 0x7F;
        bool lng = cl & 0x80;
        unsigned per = lng ? 2 : 4;
        int prev = -1;
        for (unsigned i = 0; i < n && w->nconn < MAXCONN; i += per) {
            uint32_t r = get(nid, V_GET_CONN_LIST, i);
            for (unsigned k = 0; k < per && i + k < n; k++) {
                unsigned v = lng ? (r >> (16 * k)) & 0xFFFF : (r >> (8 * k)) & 0xFF;
                bool range = lng ? (v & 0x8000) : (v & 0x80);
                v &= lng ? 0x7FFF : 0x7F;
                if (range && prev >= 0) {
                    for (int x = prev + 1; x <= (int)v && w->nconn < MAXCONN; x++)
                        w->conn[w->nconn++] = (uint16_t)x;
                } else {
                    w->conn[w->nconn++] = (uint16_t)v;
                }
                prev = (int)v;
            }
        }
    }
}

static const char *pin_dev_name(uint32_t cfg)
{
    static const char *n[] = { "line-out", "speaker", "headphone", "CD", "SPDIF-out", "digital-out",
                               "modem-line", "modem-handset", "line-in", "aux", "mic", "telephony",
                               "SPDIF-in", "digital-in", "reserved", "other" };
    return n[(cfg >> 20) & 0xF];
}

struct outpath {
    uint8_t pin;
    uint8_t nodes[6];                   /* pin first, DAC last */
    uint8_t sel[6];                     /* connection index used at nodes[i] */
    int n;
    int prio;
};
static struct outpath paths[8];
static int npaths;
static bool visiting[MAXNID];

static bool dfs(int nid, int depth, struct outpath *p)
{
    struct widget *w = &wd[nid];
    p->nodes[p->n] = (uint8_t)nid;
    if (w->type == W_OUT) {
        p->n++;
        return true;
    }
    if (depth == 0 || p->n >= 5)
        return false;
    visiting[nid] = true;
    for (int i = 0; i < w->nconn; i++) {
        int c = w->conn[i];
        if (c >= MAXNID || !wd[c].valid || visiting[c])
            continue;
        uint8_t t = wd[c].type;
        if (t != W_OUT && t != W_MIX && t != W_SEL)
            continue;
        p->sel[p->n] = (uint8_t)i;
        p->n++;
        if (dfs(c, depth - 1, p)) {
            visiting[nid] = false;
            return true;
        }
        p->n--;
    }
    visiting[nid] = false;
    return false;
}

static void scan_paths(void)
{
    npaths = 0;
    for (int nid = afg_start; nid < afg_start + afg_count && nid < MAXNID; nid++) {
        struct widget *w = &wd[nid];
        if (!w->valid || w->type != W_PIN || !(w->pincaps & 0x10))     /* output capable */
            continue;
        uint32_t cfg = w->pincfg;
        if (cfg == 0 || (cfg >> 30) == 1)                              /* none */
            continue;
        unsigned dev = (cfg >> 20) & 0xF;
        if (dev > 2)                                                    /* line-out, speaker, HP only */
            continue;
        if (npaths >= 8)
            break;
        struct outpath *p = &paths[npaths];
        memset(p, 0, sizeof *p);
        p->pin = (uint8_t)nid;
        if (!dfs(nid, 4, p))
            continue;
        p->prio = dev == 1 ? 3 : dev == 0 ? 2 : 1;                      /* speaker > line-out > HP */
        npaths++;
    }
}

static void gain_for(const struct widget *w, bool out, int *off, int *steps, bool *mute_cap)
{
    uint32_t a = out ? w->ampout : w->ampin;
    *off = a & 0x7F;
    *steps = (a >> 8) & 0x7F;
    *mute_cap = (a >> 31) & 1;
}

static void unmute_node(int nid, int sel_idx, bool is_dac)
{
    struct widget *w = &wd[nid];
    int off, steps;
    bool mc;
    set(nid, V_SET_POWER, 0);                                           /* D0 */
    if (w->caps & 0x04) {
        gain_for(w, true, &off, &steps, &mc);
        set_amp(nid, true, 0, off, false);
    }
    if (w->caps & 0x02) {
        gain_for(w, false, &off, &steps, &mc);
        if (w->type == W_MIX) {
            for (int i = 0; i < w->nconn; i++)                          /* mixers: open all inputs */
                set_amp(nid, false, i, off, false);
        } else if (sel_idx >= 0) {
            set_amp(nid, false, sel_idx, off, false);
        }
    }
    if (sel_idx >= 0 && w->nconn > 1 && w->type != W_MIX)
        set(nid, V_SET_CONN_SEL, (uint32_t)sel_idx);
}

static void apply_volume(int percent)
{
    for (int i = 0; i < nvol; i++) {
        int off = vol_off[i], steps = vol_steps[i];
        int gain = off ? off * percent / 100 : steps * percent / 100;
        bool mute = percent == 0 && vol_mute_cap[i];
        if (percent == 0 && !vol_mute_cap[i])
            gain = 0;
        set_amp(vol_amps[i].nid, true, 0, gain, mute);
    }
}

static void set_pincfg(int nid, uint32_t cfg)
{
    for (int b = 0; b < 4; b++)
        set(nid, V_SET_PINCFG0 + (uint32_t)b, (cfg >> (8 * b)) & 0xFF);
    wd[nid].pincfg = cfg;
}

static uint8_t spk_pins[4], hp_pins[2];
static int nspk, nhp;
static bool automute, hp_present;
static int8_t jack_state = -1;                  /* last applied: 0 speakers, 1 headphones, -1 none yet */
static char fixups[96];
static unsigned jack_poll;

static void fixup_note(const char *name)
{
    size_t l = strlen(fixups);
    if (l < sizeof fixups - 2)
        ksnprintf(fixups + l, sizeof fixups - l, "%s%s", l ? ", " : "", name);
}

/* Speaker / headphone selection by jack sense: with a headphone plugged in the speaker
 * pins are switched off (pin control 0, EAPD off).  Only when the quirk asks for it and the
 * headphone pin reports presence detect, so a missing/odd jack never silences the speakers. */
static void jack_update(bool force)
{
    if (!automute || !nhp)
        return;
    bool present = false;
    for (int i = 0; i < nhp; i++)
        if ((wd[hp_pins[i]].pincaps & 4) && (get(hp_pins[i], V_GET_PINSENSE, 0) >> 31))
            present = true;
    hp_present = present;
    int st = present ? 1 : 0;
    if (!force && st == jack_state)
        return;
    jack_state = (int8_t)st;
    for (int i = 0; i < nspk; i++) {
        set(spk_pins[i], V_SET_PINCTL, present ? 0x00 : 0x40);
        if (wd[spk_pins[i]].pincaps & (1u << 16))
            set(spk_pins[i], V_SET_EAPD, present ? 0x00 : 0x02);
    }
}

static void program_paths(void)
{
    char *d = codec_desc;
    size_t left = sizeof codec_desc;
    int best = -1;
    for (int i = 0; i < npaths; i++)
        if (best < 0 || paths[i].prio > paths[best].prio)
            best = i;
    ndac = 0;
    nvol = 0;
    nspk = nhp = 0;
    automute = false;
    fixups[0] = 0;
    const struct quirk *cq = find_quirk();
    const struct sub_quirk *sq = sub_quirk_lookup(vendor_id, subsys_id);
    if (cq && (cq->flags & QF_ALC294_INIT)) {
        int hpn = 0;
        for (int i = 0; i < npaths && !hpn; i++)
            if (((wd[paths[i].pin].pincfg >> 20) & 0xF) == 2)
                hpn = paths[i].pin;
        alc294_init(hpn);
        fixup_note("alc294-init");
    }
    if (cq && (cq->flags & QF_AUTOMUTE))
        automute = true;
    if (sq)
        fixup_note(sq->name);
    for (int i = 0; i < npaths; i++) {
        struct outpath *p = &paths[i];
        kprintf("hda: path (%s %s): ", pin_dev_name(wd[p->pin].pincfg), i == best ? "primary" : "extra");
        for (int k = 0; k < p->n; k++) {
            int nid = p->nodes[k];
            bool dac = wd[nid].type == W_OUT;
            kprintf("%s0x%02x(%s)", k ? " <- " : "", nid,
                    wd[nid].type == W_PIN ? "pin" : dac ? "DAC" : wd[nid].type == W_MIX ? "mixer" : "selector");
            unmute_node(nid, dac ? -1 : p->sel[k], dac);
            if (dac) {
                set(nid, V_SET_STREAM, (STREAM_TAG << 4) | 0);
                codec_cmd(nid, v4(V4_SET_FORMAT, STREAM_FMT), NULL);
                bool known = false;
                for (int j = 0; j < ndac; j++)
                    known |= dac_list[j] == nid;
                if (!known && ndac < 8)
                    dac_list[ndac++] = (uint8_t)nid;
                /* volume amp: the DAC output amp, else the first output amp on the path */
                if (nvol < 8) {
                    int vn = -1;
                    if (wd[nid].caps & 0x04)
                        vn = nid;
                    else
                        for (int j = 0; j < p->n && vn < 0; j++)
                            if (wd[p->nodes[j]].caps & 0x04)
                                vn = p->nodes[j];
                    bool dup = false;
                    for (int j = 0; j < nvol; j++)
                        dup |= vol_amps[j].nid == vn;
                    if (vn >= 0 && !dup) {
                        int off, steps;
                        bool mc;
                        gain_for(&wd[vn], true, &off, &steps, &mc);
                        vol_amps[nvol].nid = (uint8_t)vn;
                        vol_off[nvol] = (uint8_t)off;
                        vol_steps[nvol] = (uint8_t)steps;
                        vol_mute_cap[nvol] = mc;
                        nvol++;
                    }
                }
            }
        }
        kprintf("\n");
        struct widget *pw = &wd[p->pin];
        bool hp = ((pw->pincfg >> 20) & 0xF) == 2;
        set(p->pin, V_SET_PINCTL, hp ? 0xC0 : 0x40);                    /* HP amp + out enable */
        if (pw->pincaps & (1u << 16))                                    /* EAPD capable */
            set(p->pin, V_SET_EAPD, 0x02);
        if (hp && nhp < 2)
            hp_pins[nhp++] = p->pin;
        else if (((pw->pincfg >> 20) & 0xF) == 1 && nspk < 4)
            spk_pins[nspk++] = p->pin;
        if (i == best) {
            ksnprintf(d, left, "%s 0x%08x, %s pin 0x%02x", find_quirk() ? find_quirk()->name : "codec",
                      vendor_id, pin_dev_name(pw->pincfg), p->pin);
        }
    }
    /* ASUS notebooks with a Realtek codec (K52 series): GPIO1 high switches the speaker amplifier on
     * (Linux alc_fixup_gpio1).  Only touched on that exact combination; the result is shown by play -i. */
    gpio_state[0] = 0;
    if (sq && sq->fixup == FX_GPIO1) {
        uint32_t gc = get(afg, V_GET_PARAM, P_GPIOCNT) & 0xFF;
        if (gc >= 2) {
            set(afg, V_SET_GPIO_MASK, get(afg, V_GET_GPIO_MASK, 0) | 0x02);
            set(afg, V_SET_GPIO_DIR, get(afg, V_GET_GPIO_DIR, 0) | 0x02);
            set(afg, V_SET_GPIO_DATA, get(afg, V_GET_GPIO_DATA, 0) | 0x02);
            ksnprintf(gpio_state, sizeof gpio_state, "GPIO1 amp on (%u GPIOs)", gc);
            kprintf("hda: ASUS/Realtek: GPIO1 driven high (speaker amp enable), %u GPIOs\n", gc);
        }
    }
    const struct quirk *q = find_quirk();
    if (q)
        for (int i = 0; i < q->ncoefs; i++) {
            codec_cmd(q->coefs[i].nid, v4(0x5, q->coefs[i].idx), NULL);
            codec_cmd(q->coefs[i].nid, v4(0x4, q->coefs[i].val), NULL);
        }
    jack_state = -1;
    jack_update(true);
}

static bool codec_walk(void)
{
    uint32_t r;
    if (!codec_cmd(0, v12(V_GET_PARAM, P_VENDOR), &r) || r == 0 || r == 0xFFFFFFFF)
        return false;
    vendor_id = r;
    uint32_t sub = get(0, V_GET_PARAM, P_NODES);
    int start = (sub >> 16) & 0xFF, count = sub & 0xFF;
    afg = -1;
    for (int n = start; n < start + count; n++) {
        if ((get(n, V_GET_PARAM, P_FGTYPE) & 0xFF) == 1) {              /* audio function group */
            afg = n;
            break;
        }
    }
    if (afg < 0) {
        kprintf("hda: codec %d (%08x): no audio function group\n", cad, vendor_id);
        return false;
    }
    set(afg, V_SET_POWER, 0);
    mdelay(5);
    subsys_id = get(afg, V_GET_SUBSYS, 0);
    uint32_t wn = get(afg, V_GET_PARAM, P_NODES);
    afg_start = (wn >> 16) & 0xFF;
    afg_count = wn & 0xFF;
    memset(wd, 0, sizeof wd);
    wd[afg].ampout = get(afg, V_GET_PARAM, P_AMPOUT);
    wd[afg].ampin = get(afg, V_GET_PARAM, P_AMPIN);
    const struct quirk *q = find_quirk();
    kprintf("hda: codec %d: vendor 0x%08x%s%s, subsystem 0x%08x, AFG nid 0x%02x, %d widgets (0x%02x..0x%02x)\n",
            cad, vendor_id, q ? " " : "", q ? q->name : "", subsys_id, afg, afg_count, afg_start,
            afg_start + afg_count - 1);
    for (int n = afg_start; n < afg_start + afg_count && n < MAXNID; n++)
        read_widget(n);
    scan_paths();
    if (!npaths && q) {                                                 /* BIOS left all pins unset */
        kprintf("hda: no connected output pin; applying %s pin fallback\n", q->name);
        for (int i = 0; i < q->nfallback; i++) {
            int nid = q->fallback[i].nid;
            if (nid >= MAXNID || !wd[nid].valid || wd[nid].type != W_PIN)
                continue;
            if (wd[nid].pincfg == 0 || (wd[nid].pincfg >> 30) == 1)
                set_pincfg(nid, q->fallback[i].cfg);
        }
        scan_paths();
    }
    if (!npaths) {
        kprintf("hda: codec %d has no analog output path (HDMI/digital only?)\n", cad);
        return false;
    }
    program_paths();
    return true;
}

/* ---- controller ---- */

/* n physically contiguous pages below 4 GiB (the pmm hands out single pages,
 * so grab a batch and keep the first run). */
static uint64_t alloc_contig(int n)
{
    uint64_t pg[48];
    int got = 0;
    uint64_t base = 0;
    while (got < 48) {
        uint64_t p = dma_alloc_page();
        if (!p)
            break;
        pg[got++] = p;
    }
    for (int i = 0; i < got && !base; i++) {
        int run = 0;
        for (int k = 1; k < n; k++)
            for (int j = 0; j < got; j++)
                if (pg[j] == pg[i] + (uint64_t)k * PAGE_SIZE) {
                    run++;
                    break;
                }
        if (run == n - 1)
            base = pg[i];
    }
    for (int j = 0; j < got; j++)
        if (!base || pg[j] < base || pg[j] >= base + (uint64_t)n * PAGE_SIZE)
            pmm_free(pg[j]);
    return base;
}

/* Intel PCH generations that Linux drives as AZX_DRIVER_SKL (Skylake and later: Sunrise Point,
 * Kaby/Coffee/Comet/Ice/Tiger/Alder Lake ...).  Device ids ending in 0xC8 are the cAVS HDA
 * functions of the newer PCHs (e.g. 06c8 Comet Lake-H, 02c8 Comet Lake-LP, a3f0 Comet Lake-S). */
static bool is_skl_plus(const struct pci_dev *p)
{
    if (p->vendor != 0x8086)
        return false;
    uint16_t d = p->device;
    return d == 0x9d70 || d == 0x9d71 || d == 0xa170 || d == 0xa171 || d == 0xa2f0 || d == 0xa348 ||
           d == 0xa3f0 || d == 0x9dc8 || d == 0x02c8 || d == 0x06c8 || d == 0xa0c8 || d == 0x43c8 ||
           d == 0x51c8 || d == 0x51ca || d == 0x7ad0 || d == 0x7a50 || d == 0x34c8 || d == 0x38c8 ||
           d == 0x4dc8 || d == 0xa0c8 || d == 0x4b55 || d == 0x4b58 || d == 0x5a98 || d == 0x1a98 ||
           d == 0x3198;
}

/* Linux azx_init_chip / hda_intel_init_chip: on SKL+ the clock gating (CGCTL.MISCBDCGE,
 * PCI 0x48 bit 6) is cleared around the controller reset and restored after; then wait for
 * the codecs to show up in STATESTS (they need up to ~1 s after the link comes out of reset on
 * some laptops) and let a second codec appear before reading the mask. */
static bool ctrl_reset(void)
{
    uint32_t cg = 0;
    if (skl_plus) {
        cg = pci_read32(&pdev, 0x48);
        pci_write32(&pdev, 0x48, cg & ~(1u << 6));
    }
    bool ok = false;
    for (int attempt = 0; attempt < 2 && !ok; attempt++) {
        w32(GCTL, r32(GCTL) & ~1u);
        if (!wait_bit(GCTL, 1, 0, 100000))
            continue;
        udelay(600);
        w32(GCTL, r32(GCTL) | 1u);
        if (!wait_bit(GCTL, 1, 1, 100000))
            continue;
        for (int i = 0; i < 1000 && !ok; i++) {                         /* codecs announce themselves */
            if (r16(STATESTS) & 0x7FFF)
                ok = true;
            else
                mdelay(1);
        }
        if (!ok)
            kprintf("hda: no codec after reset (attempt %d)\n", attempt + 1);
    }
    if (ok)
        mdelay(10);
    if (skl_plus)
        pci_write32(&pdev, 0x48, cg | (1u << 6));
    return ok;
}

static bool rings_init(void)
{
    uint64_t cp = dma_alloc_page(), rp = dma_alloc_page();
    if (!cp || !rp)
        return false;
    corb = P2V(cp);
    rirb = P2V(rp);                                                     /* 2 KiB: 256 x 8 */
    w8(CORBCTL, 0);
    w8(RIRBCTL, 0);
    udelay(100);
    /* sizes: use 256 entries if offered, else 16, else 2 */
    uint8_t cs = r8(CORBSIZE), rs = r8(RIRBSIZE);
    corb_n = (cs & 0x40) ? 256 : (cs & 0x20) ? 16 : 2;
    rirb_n = (rs & 0x40) ? 256 : (rs & 0x20) ? 16 : 2;
    w8(CORBSIZE, (cs & ~3u) | (corb_n == 256 ? 2 : corb_n == 16 ? 1 : 0));
    w8(RIRBSIZE, (rs & ~3u) | (rirb_n == 256 ? 2 : rirb_n == 16 ? 1 : 0));
    w32(CORBLBASE, (uint32_t)cp);
    w32(CORBUBASE, 0);
    w32(RIRBLBASE, (uint32_t)rp);
    w32(RIRBUBASE, 0);
    w16(CORBRP, 0x8000);                                                /* reset read pointer */
    for (int i = 0; i < 1000 && !(r16(CORBRP) & 0x8000); i++)
        udelay(10);
    w16(CORBRP, 0);
    for (int i = 0; i < 1000 && (r16(CORBRP) & 0x8000); i++)
        udelay(10);
    corb_wp = 0;
    w16(CORBWP, 0);
    w16(RIRBWP, 0x8000);
    rirb_rp = 0;
    w8(RIRBCTL, 0x02);
    w8(CORBCTL, 0x02);
    for (int i = 0; i < 1000 && !((r8(CORBCTL) & 2) && (r8(RIRBCTL) & 2)); i++)
        udelay(10);
    return true;
}

static void rings_stop(void)
{
    w8(CORBCTL, 0);
    w8(RIRBCTL, 0);
}

/* ---- output stream ---- */

static void hda_stream_start(void)
{
    uint8_t ctl = r8(sd + SD_CTL);
    jack_update(false);
    w8(sd + SD_CTL, ctl & ~0x02);                                       /* stop */
    w8(sd + SD_CTL, 0x01);                                              /* SRST */
    for (int i = 0; i < 1000 && !(r8(sd + SD_CTL) & 1); i++)
        udelay(10);
    w8(sd + SD_CTL, 0);
    for (int i = 0; i < 1000 && (r8(sd + SD_CTL) & 1); i++)
        udelay(10);
    w8(sd + SD_STS, 0x1C);
    w8(sd + SD_CTL + 2, STREAM_TAG << 4);
    w32(sd + SD_CBL, NBUF * BUFSZ);
    w16(sd + SD_LVI, NBUF - 1);
    w16(sd + SD_FMT, STREAM_FMT);
    w32(sd + SD_BDPL, (uint32_t)bdl_phys);
    w32(sd + SD_BDPU, 0);
    last_lpib = 0;
    played = 0;
    __asm__ volatile("" ::: "memory");
    w8(sd + SD_CTL, 0x02);                                              /* RUN */
}

static void hda_stream_stop(void)
{
    w8(sd + SD_CTL, 0);
}

static uint64_t hda_position(void)
{
    if ((++jack_poll & 0xFF) == 0)                                      /* hot-plug: poll the jack now and then */
        jack_update(false);
    uint32_t lpib = r32(sd + SD_LPIB) % (NBUF * BUFSZ);
    uint32_t delta = (lpib + NBUF * BUFSZ - last_lpib) % (NBUF * BUFSZ);
    last_lpib = lpib;
    played += delta;
    return played;
}

static void hda_volume(int percent)
{
    apply_volume(percent);
}

#define APP(...) do { if (left > 1) { int w_ = ksnprintf(d, left, __VA_ARGS__); \
                      if (w_ > 0) { if ((size_t)w_ >= left) w_ = (int)left - 1; d += w_; left -= (size_t)w_; } } } while (0)

/* play -i: everything needed to tune the driver from a photo of the screen (WP-228, WP-234). */
static void hda_describe(char *buf, size_t n)
{
    uint32_t sub = pci_read32(&pdev, 0x2C);
    char *d = buf;
    size_t left = n;
    /* line 1: controller, line 2: codec ids */
    APP("pci %04x:%04x class %02x%02x%02x rev %02x sub %04x:%04x %s%s\n", pdev.vendor, pdev.device, pdev.class_code,
        pdev.subclass, pdev.prog_if, pci_read8(&pdev, 0x08), sub & 0xFFFF, sub >> 16, use_corb ? "CORB" : "immediate",
        skl_plus ? " SKL+" : "");
    APP("codec %d %08x sub %08x afg %02x\n", cad, vendor_id, subsys_id, afg);
    /* line 3: chosen pins; "+" = headphone sensed, "-" = not sensed */
    APP("out:");
    for (int i = 0; i < npaths; i++) {
        const struct outpath *p = &paths[i];
        const struct widget *pw = &wd[p->pin];
        unsigned dev = (pw->pincfg >> 20) & 0xF;
        uint32_t sense = (pw->pincaps & 4) ? get(p->pin, V_GET_PINSENSE, 0) : 0;
        APP(" %s%02x/dac%02x%s", dev == 2 ? "hp" : dev == 1 ? "spk" : "ln", p->pin, p->nodes[p->n - 1],
            (pw->pincaps & 4) ? ((sense >> 31) ? "+" : "-") : "");
    }
    APP("; mute:%s hp:%s\n", automute ? "auto" : "off", hp_present ? "in" : "out");
    /* line 4: pin configs and EAPD state */
    APP("cfg");
    for (int i = 0; i < npaths; i++)
        APP(" %02x=%08x", paths[i].pin, wd[paths[i].pin].pincfg);
    APP("; eapd");
    for (int i = 0; i < npaths; i++)
        if (wd[paths[i].pin].pincaps & (1u << 16))
            APP(" %02x=%x", paths[i].pin, (get(paths[i].pin, 0xF0C, 0) >> 1) & 1);
    APP("\n");
    /* line 5: fixups and GPIO */
    uint32_t gc = get(afg, V_GET_PARAM, P_GPIOCNT) & 0xFF;
    APP("fix: %s", fixups[0] ? fixups : "none");
    if (gc)
        APP("; gpio n=%u data=%02x dir=%02x", gc, get(afg, V_GET_GPIO_DATA, 0) & 0xFF,
            get(afg, V_GET_GPIO_DIR, 0) & 0xFF);
    if (gpio_state[0])
        APP("; %s", gpio_state);
}

static struct audio_ops hda_ops = {
    .name = devname,
    .codec = codec_desc,
    .ring_size = NBUF * BUFSZ,
    .start = hda_stream_start,
    .stop = hda_stream_stop,
    .position = hda_position,
    .set_volume = hda_volume,
    .describe = hda_describe,
};

static bool probe(const struct pci_dev *p)
{
    uint64_t bar = pci_bar(p, 0);
    if (!bar)
        return false;
    pdev = *p;
    skl_plus = is_skl_plus(p);
    use_corb = true;
    npaths = 0;
    nvol = ndac = 0;
    codec_desc[0] = 0;
    pci_enable_dma(p);
    if (p->vendor == 0x8086) {                                          /* Intel: traffic class 0 (Linux TCSEL) */
        pci_write8(p, 0x44, pci_read8(p, 0x44) & 0xF8);
        /* Linux hda_snoop = true: DEVC.NOSNOOP (0x78 bit 11) cleared; x86 DMA is coherent */
        uint16_t devc = pci_read16(p, 0x78);
        if (devc & (1u << 11))
            pci_write16(p, 0x78, devc & ~(1u << 11));
    }
    regs = mmio_map(bar, 0x4000);
    if (!regs || r16(GCAP) == 0xFFFF) {
        kprintf("hda: %04x:%04x registers read as all ones, controller unusable\n", p->vendor, p->device);
        return false;
    }
    kprintf("hda: %04x:%04x class %02x%02x%02x subsys %08x%s, 64-bit DMA %s (buffers kept below 4 GiB)\n", p->vendor,
            p->device, p->class_code, p->subclass, p->prog_if, pci_read32(p, 0x2C), skl_plus ? ", SKL+ PCH" : "",
            (r16(GCAP) & 1) ? "capable" : "not supported");
    ksnprintf(devname, sizeof devname, "%s %04x:%04x", p->vendor == 0x8086 ? "Intel HDA" : "HD Audio",
              p->vendor, p->device);

    uint16_t gcap = r16(GCAP);
    int iss = (gcap >> 8) & 0xF, oss = (gcap >> 12) & 0xF;
    kprintf("hda: %s at %02x:%02x.%x, GCAP 0x%04x (%d in, %d out streams), version %u.%u\n", devname, p->bus,
            p->slot, p->func, gcap, iss, oss, r8(0x03), r8(0x02));
    if (!oss)
        return false;
    if (!ctrl_reset()) {
        kprintf("hda: controller reset failed or no codec present (STATESTS 0x%04x)\n", r16(STATESTS));
        return false;
    }
    uint16_t st = r16(STATESTS) & 0x7FFF;
    w16(STATESTS, st);
    if (!rings_init())
        return false;
    use_corb = true;

    bool ok = false;
    for (cad = 0; cad < 15 && !ok; cad++) {
        if (!(st & (1u << cad)))
            continue;
        uint32_t r = 0;
        bool answered = false;
        for (int t = 0; t < 3 && !answered; t++) {                       /* codec may still be waking up */
            answered = codec_cmd(0, v12(V_GET_PARAM, P_VENDOR), &r);
            if (!answered)
                mdelay(20);
        }
        if (!answered) {
            kprintf("hda: CORB/RIRB did not answer, trying immediate commands\n");
            use_corb = false;
            rings_stop();
        }
        if (codec_walk()) {
            ok = true;
            break;
        }
    }
    if (!ok) {
        rings_stop();
        return false;
    }
    /* output stream: first output stream descriptor, after the input ones */
    sd = SD_BASE + SD_STRIDE * (uint32_t)iss;
    uint64_t bp = dma_alloc_page();
    uint64_t rb0 = alloc_contig(NBUF);
    if (!bp || !rb0)
        return false;
    bdl_phys = bp;
    bdl = P2V(bp);
    for (int i = 0; i < NBUF; i++) {
        bdl[i * 4 + 0] = (uint32_t)(rb0 + (uint64_t)i * BUFSZ);
        bdl[i * 4 + 1] = 0;
        bdl[i * 4 + 2] = BUFSZ;
        bdl[i * 4 + 3] = 0;                                             /* no IOC: polled */
    }
    ring = P2V(rb0);
    hda_ops.ring = ring;
    w8(sd + SD_CTL, 0);
    kprintf("hda: output stream %d (descriptor 0x%x): %d x %d bytes, 48 kHz 16-bit stereo, tag %d\n", iss,
            sd, NBUF, BUFSZ, STREAM_TAG);
    return true;
}

void hda_init(void)
{
    struct pci_dev list[8];
    struct pci_dev other[4];
    quirk_selftest();
    int n = pci_find_class(0x04, 0x03, 0x00, list, 8);
    /* SKL+ PCHs report class 0403xx; prog-if 0x80 is the "DSP / vendor mode" variant, 0401xx the
     * Intel SST/cAVS DSP.  Plain HDA registers still work when firmware left the DSP in legacy
     * mode, so 0x80 is tried after the normal controllers; a DSP-only function cannot be used. */
    int m = pci_find_class(0x04, 0x03, 0x80, other, 4);
    for (int i = 0; i < m && n < 8; i++) {
        if (other[i].vendor == 0x8086) {
            kprintf("hda: %04x:%04x has class 040380 (Intel DSP mode); trying plain HDA registers\n",
                    other[i].vendor, other[i].device);
            list[n++] = other[i];
        }
    }
    int dsp = pci_find_class(0x04, 0x01, 0x00, other, 4);
    for (int i = 0; i < dsp; i++)
        if (other[i].vendor == 0x8086)
            kprintf("hda: %04x:%04x is an Intel audio DSP (class 0401), not usable by this driver\n",
                    other[i].vendor, other[i].device);
    if (n <= 0) {
        kprintf("hda: no High Definition Audio controller (sound disabled)\n");
        return;
    }
    for (int i = 1; i < n; i++)                                         /* Intel (analog codec) before GPU HDMI */
        if (list[i].vendor == 0x8086 && list[0].vendor != 0x8086) {
            struct pci_dev t = list[0];
            list[0] = list[i];
            list[i] = t;
            break;
        }
    for (int i = 0; i < n; i++) {
        pci_claim(&list[i], "hda");
        if (probe(&list[i])) {
            audio_register(&hda_ops);
            boot_ok("Audio: %s", codec_desc);
            return;
        }
    }
    boot_warn("audio: HD Audio controller found but no analog output could be set up");
}
