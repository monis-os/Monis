/* ALSA PCM emulation for the Linux personality (WP-228): /dev/snd/controlC0 and
 * /dev/snd/pcmC0D0p, just enough of the kernel UAPI (sound/asound.h, protocol 2.0.15) for
 * alsa-lib's "hw" plugin doing plain interleaved s16 playback (Firefox's cubeb ALSA backend,
 * aplay).  One card (0), one playback device (0).  The device is fixed at S16_LE, 2 channels,
 * 48 kHz; alsa-lib's "plug" layer converts everything else.  Playback frames go into a Monis
 * mixer stream (kernel/drivers/audio.c), so Linux apps mix with the system sounds.
 *
 * Opens are intercepted by path (like the pty files); the device nodes in /dev/snd exist only
 * so that stat() works.  mmap of the status/control pages is refused (-ENODEV): alsa-lib then
 * falls back to the SYNC_PTR ioctl, which is implemented here. */
#include "arch.h"
#include "lib.h"
#include "sched.h"
#include "fs.h"
#include "mm.h"
#include "linux.h"
#include "linux_abi.h"
#include "linux_ext.h"
#include "audio.h"
#include "monis/abi.h"

#define SND_LOG 1

/* ---- ioctl numbers (matched by type and number; the size field is not checked) ---- */
#define IO_TYPE(r) (((r) >> 8) & 0xFF)
#define IO_NR(r)   ((r) & 0xFF)

/* ---- UAPI structs (x86_64 layout) ---- */
struct snd_mask { uint32_t bits[8]; };
struct snd_interval { uint32_t min, max, flags; };       /* flags: 1 openmin, 2 openmax, 4 integer, 8 empty */
struct snd_pcm_hw_params {
    uint32_t flags;
    struct snd_mask masks[3];
    struct snd_mask mres[5];
    struct snd_interval intervals[12];
    struct snd_interval ires[9];
    uint32_t rmask, cmask, info, msbits, rate_num, rate_den;
    uint64_t fifo_size;
    uint8_t reserved[64];
};
struct snd_pcm_sw_params {
    int32_t tstamp_mode;
    uint32_t period_step, sleep_min;
    uint64_t avail_min, xfer_align, start_threshold, stop_threshold, silence_threshold, silence_size, boundary;
    uint32_t proto, tstamp_type;
    uint8_t reserved[56];
};
struct snd_timespec { int64_t sec, nsec; };
struct snd_pcm_status {
    int32_t state;
    struct snd_timespec trigger_tstamp, tstamp;
    uint64_t appl_ptr, hw_ptr;
    int64_t delay;
    uint64_t avail, avail_max, overrange;
    int32_t suspended_state;
    uint32_t audio_tstamp_data;
    struct snd_timespec audio_tstamp, driver_tstamp;
    uint32_t audio_tstamp_accuracy;
    uint8_t reserved[20];
};
struct snd_pcm_sync_ptr {
    uint32_t flags;
    struct { int32_t state; int32_t pad1; uint64_t hw_ptr; struct snd_timespec tstamp; int32_t suspended_state; int32_t pad2;
             struct snd_timespec audio_tstamp; uint8_t pad[64 - 56]; } s;
    struct { uint64_t appl_ptr, avail_min; uint8_t pad[64 - 16]; } c;
};
struct snd_xferi { int64_t result; uint64_t buf; uint64_t frames; };
struct snd_pcm_info {
    uint32_t device, subdevice;
    int32_t stream, card;
    uint8_t id[64], name[80], subname[32];
    int32_t dev_class, dev_subclass;
    uint32_t subdevices_count, subdevices_avail;
    uint8_t sync[16];
    uint8_t reserved[64];
};
struct snd_ctl_card_info {
    int32_t card, pad;
    uint8_t id[16], driver[16], name[32], longname[80], reserved[16], mixername[80], components[128];
};
_Static_assert(sizeof(struct snd_pcm_hw_params) == 608, "hw_params");
_Static_assert(sizeof(struct snd_pcm_sw_params) == 136, "sw_params");
_Static_assert(sizeof(struct snd_pcm_status) == 152, "status");
_Static_assert(sizeof(struct snd_pcm_sync_ptr) == 136, "sync_ptr");
_Static_assert(sizeof(struct snd_pcm_info) == 288, "pcm_info");
_Static_assert(sizeof(struct snd_ctl_card_info) == 376, "card_info");

enum { MASK_ACCESS = 0, MASK_FORMAT = 1, MASK_SUBFORMAT = 2 };
enum { IV_SAMPLE_BITS = 0, IV_FRAME_BITS, IV_CHANNELS, IV_RATE, IV_PERIOD_TIME, IV_PERIOD_SIZE, IV_PERIOD_BYTES,
       IV_PERIODS, IV_BUFFER_TIME, IV_BUFFER_SIZE, IV_BUFFER_BYTES, IV_TICK_TIME };
enum { ST_OPEN, ST_SETUP, ST_PREPARED, ST_RUNNING, ST_XRUN, ST_DRAINING, ST_PAUSED, ST_SUSPENDED, ST_DISCONNECTED };

#define RATE         48000u
#define PS_MIN       32u
#define PS_MAX       8192u
#define BS_MAX       16384u            /* the mixer ring holds 16384 frames */
#define PERIODS_MAX  64u

struct snd_pcm {
    bool control;
    int stream;                        /* mixer stream handle, 0 if none */
    int state;
    uint32_t buffer_size, period_size, periods;
    uint64_t avail_min, start_threshold, stop_threshold, boundary;
    uint64_t base;                     /* mixer frame counters at the last PREPARE */
    uint64_t trigger_ns;
    bool polling;
};

static const struct fops snd_fops;

static uint64_t now_ns(void) { return timer_ticks() * 1000000ull; }

/* ---- hw_params refinement ---- */

static uint32_t cdiv(uint64_t a, uint64_t b) { return (uint32_t)((a + b - 1) / b); }

static void iv_norm(struct snd_interval *i)
{
    if ((i->flags & 1) && i->min != 0xFFFFFFFFu) { i->min++; }
    if ((i->flags & 2) && i->max != 0) { i->max--; }
    i->flags &= ~3u;
}

static bool iv_clamp(struct snd_interval *i, uint32_t lo, uint32_t hi)
{
    if (i->min < lo) i->min = lo;
    if (i->max > hi) i->max = hi;
    return i->min <= i->max;
}

static int hw_refine(struct snd_pcm_hw_params *p)
{
    struct snd_pcm_hw_params before = *p;
    p->masks[MASK_ACCESS].bits[0] &= 1u << 3;                 /* RW_INTERLEAVED */
    p->masks[MASK_FORMAT].bits[0] &= 1u << 2;                 /* S16_LE */
    p->masks[MASK_SUBFORMAT].bits[0] &= 1u;                   /* STD */
    for (int m = 0; m < 3; m++) {
        for (int k = 1; k < 8; k++)
            p->masks[m].bits[k] = 0;
        if (!p->masks[m].bits[0])
            return -EINVAL;
    }
    struct snd_interval *iv = p->intervals;
    for (int k = 0; k < 12; k++)
        iv_norm(&iv[k]);
    if (!iv_clamp(&iv[IV_SAMPLE_BITS], 16, 16) || !iv_clamp(&iv[IV_FRAME_BITS], 32, 32) ||
        !iv_clamp(&iv[IV_CHANNELS], 2, 2) || !iv_clamp(&iv[IV_RATE], RATE, RATE))
        return -EINVAL;
    if (!iv_clamp(&iv[IV_PERIOD_SIZE], PS_MIN, PS_MAX) || !iv_clamp(&iv[IV_BUFFER_SIZE], 2 * PS_MIN, BS_MAX) ||
        !iv_clamp(&iv[IV_PERIODS], 2, PERIODS_MAX))
        return -EINVAL;
    for (int pass = 0; pass < 4; pass++) {
        struct snd_interval *ps = &iv[IV_PERIOD_SIZE], *bs = &iv[IV_BUFFER_SIZE], *np = &iv[IV_PERIODS];
        /* buffer_size = periods * period_size */
        if (!iv_clamp(bs, np->min * ps->min, (uint32_t)MIN((uint64_t)np->max * ps->max, 0xFFFFFFFFull)))
            return -EINVAL;
        if (!iv_clamp(ps, cdiv(bs->min, np->max), bs->max / np->min))
            return -EINVAL;
        if (!iv_clamp(np, cdiv(bs->min, ps->max), bs->max / ps->min))
            return -EINVAL;
        /* bytes and time are derived from the sizes (4 bytes per frame, 48 kHz) and constrain them back */
        if (!iv_clamp(ps, cdiv(iv[IV_PERIOD_BYTES].min, 4), iv[IV_PERIOD_BYTES].max / 4) ||
            !iv_clamp(bs, cdiv(iv[IV_BUFFER_BYTES].min, 4), iv[IV_BUFFER_BYTES].max / 4))
            return -EINVAL;
        if (!iv_clamp(ps, cdiv((uint64_t)iv[IV_PERIOD_TIME].min * RATE, 1000000), (uint32_t)((uint64_t)iv[IV_PERIOD_TIME].max * RATE / 1000000)) ||
            !iv_clamp(bs, cdiv((uint64_t)iv[IV_BUFFER_TIME].min * RATE, 1000000), (uint32_t)((uint64_t)iv[IV_BUFFER_TIME].max * RATE / 1000000)))
            return -EINVAL;
        iv[IV_PERIOD_BYTES].min = ps->min * 4;
        iv[IV_PERIOD_BYTES].max = ps->max * 4;
        iv[IV_BUFFER_BYTES].min = bs->min * 4;
        iv[IV_BUFFER_BYTES].max = bs->max * 4;
        iv[IV_PERIOD_TIME].min = cdiv((uint64_t)ps->min * 1000000, RATE);
        iv[IV_PERIOD_TIME].max = (uint32_t)((uint64_t)ps->max * 1000000 / RATE);
        iv[IV_BUFFER_TIME].min = cdiv((uint64_t)bs->min * 1000000, RATE);
        iv[IV_BUFFER_TIME].max = (uint32_t)((uint64_t)bs->max * 1000000 / RATE);
    }
    iv[IV_TICK_TIME].min = 0;
    if (iv[IV_TICK_TIME].max < iv[IV_TICK_TIME].min)
        iv[IV_TICK_TIME].max = 0;
    for (int k = 0; k < 12; k++) {
        if (k != IV_PERIOD_TIME && k != IV_BUFFER_TIME && k != IV_TICK_TIME)
            iv[k].flags |= 4;                                   /* integer */
        iv[k].flags &= ~8u;
    }
    p->info = 0x100 | 0x10000;                                  /* INTERLEAVED | BLOCK_TRANSFER */
    p->msbits = 16;
    p->rate_num = RATE;
    p->rate_den = 1;
    p->fifo_size = 0;
    uint32_t cm = 0;
    for (int m = 0; m < 3; m++)
        if (memcmp(&p->masks[m], &before.masks[m], sizeof(struct snd_mask)))
            cm |= 1u << m;
    for (int k = 0; k < 12; k++)
        if (memcmp(&p->intervals[k], &before.intervals[k], sizeof(struct snd_interval)))
            cm |= 1u << (8 + k);
    p->cmask = cm;
    p->rmask = 0;
    return 0;
}

/* ---- PCM state ---- */

static void pcm_counters(struct snd_pcm *p, uint64_t *appl, uint64_t *hw, int64_t *queued)
{
    uint64_t wr = 0, rd = 0;
    uint32_t cap = 0;
    if (p->stream && audio_ks_pos(p->stream, &wr, &rd, &cap)) {
        *appl = wr - p->base;
        *hw = rd - p->base;
        *queued = (int64_t)(wr - rd);
    } else {
        *appl = *hw = 0;
        *queued = 0;
    }
}

static void pcm_update(struct snd_pcm *p)
{
    uint64_t a, h;
    int64_t q;
    pcm_counters(p, &a, &h, &q);
    if (p->state == ST_RUNNING && q == 0 && a > 0)
        p->state = ST_XRUN;                                     /* the mixer ran dry */
    else if (p->state == ST_DRAINING && q == 0)
        p->state = ST_SETUP;
}

static int64_t pcm_avail(struct snd_pcm *p)
{
    uint64_t a, h;
    int64_t q;
    pcm_counters(p, &a, &h, &q);
    int64_t av = (int64_t)p->buffer_size - q;
    return av < 0 ? 0 : av;
}

static void pcm_stop_stream(struct snd_pcm *p)
{
    if (p->stream) {
        audio_ks_close(p->stream);
        p->stream = 0;
    }
}

static int pcm_ensure_stream(struct snd_pcm *p)
{
    if (p->stream)
        return 0;
    int h = audio_ks_open();
    if (h < 0)
        return h;
    p->stream = h;
    uint64_t wr, rd;
    uint32_t cap;
    audio_ks_pos(h, &wr, &rd, &cap);
    p->base = wr;
    return 0;
}

static void ts_fill(struct snd_timespec *t, uint64_t ns)
{
    t->sec = (int64_t)(ns / 1000000000ull);
    t->nsec = (int64_t)(ns % 1000000000ull);
}

static void fill_pcm_info(struct snd_pcm_info *pi)
{
    memset(pi, 0, sizeof *pi);
    strlcpy((char *)pi->id, "Monis PCM", sizeof pi->id);
    strlcpy((char *)pi->name, "Monis HD Audio", sizeof pi->name);
    strlcpy((char *)pi->subname, "subdevice #0", sizeof pi->subname);
    pi->subdevices_count = 1;
    pi->subdevices_avail = 1;
}

static int64_t pcm_ioctl(struct file *f, struct snd_pcm *p, uint64_t req, uint64_t arg)
{
    switch (IO_NR(req)) {
    case 0x00: {                                                /* PVERSION */
        if (!lx_ok(arg, 4, true)) return -EFAULT;
        *(int *)arg = (2 << 16) | 15;
        return 0;
    }
    case 0x01: {                                                /* INFO */
        if (!lx_ok(arg, sizeof(struct snd_pcm_info), true)) return -EFAULT;
        fill_pcm_info((struct snd_pcm_info *)arg);
        return 0;
    }
    case 0x02: case 0x03: case 0x04:                            /* TSTAMP, TTSTAMP, USER_PVERSION */
        return 0;
    case 0x10: case 0x11: {                                     /* HW_REFINE, HW_PARAMS */
        if (!lx_ok(arg, sizeof(struct snd_pcm_hw_params), true)) return -EFAULT;
        struct snd_pcm_hw_params *hp = (struct snd_pcm_hw_params *)arg;
        struct snd_pcm_hw_params tmp = *hp;
        int r = hw_refine(&tmp);
        if (r < 0 && IO_NR(req) == 0x10)
            return r;
        if (r < 0)
            return r;
        if (IO_NR(req) == 0x11) {
            p->buffer_size = tmp.intervals[IV_BUFFER_SIZE].min;
            p->period_size = tmp.intervals[IV_PERIOD_SIZE].min;
            p->periods = p->buffer_size / p->period_size;
            p->avail_min = p->period_size;
            p->start_threshold = 1;
            p->stop_threshold = p->buffer_size;
            p->boundary = p->buffer_size;
            while (p->boundary * 2 <= 0x7FFFFFFFull - p->buffer_size)
                p->boundary *= 2;
            pcm_stop_stream(p);
            p->state = ST_SETUP;
#if SND_LOG
            kprintf("snd: hw_params buffer %u period %u\n", p->buffer_size, p->period_size);
#endif
        }
        *hp = tmp;
        return 0;
    }
    case 0x12:                                                  /* HW_FREE */
        pcm_stop_stream(p);
        p->state = ST_OPEN;
        return 0;
    case 0x13: {                                                /* SW_PARAMS */
        if (!lx_ok(arg, sizeof(struct snd_pcm_sw_params), true)) return -EFAULT;
        struct snd_pcm_sw_params *sp = (struct snd_pcm_sw_params *)arg;
        if (p->state == ST_OPEN)
            return -EINVAL;
        if (sp->avail_min) p->avail_min = sp->avail_min;
        p->start_threshold = sp->start_threshold;
        p->stop_threshold = sp->stop_threshold;
        sp->boundary = p->boundary;
        sp->proto = (2 << 16) | 15;
        return 0;
    }
    case 0x20: case 0x24: {                                     /* STATUS, STATUS_EXT */
        if (!lx_ok(arg, sizeof(struct snd_pcm_status), true)) return -EFAULT;
        pcm_update(p);
        uint64_t a, h;
        int64_t q;
        pcm_counters(p, &a, &h, &q);
        struct snd_pcm_status *st = (struct snd_pcm_status *)arg;
        memset(st, 0, sizeof *st);
        st->state = p->state;
        ts_fill(&st->trigger_tstamp, p->trigger_ns);
        ts_fill(&st->tstamp, now_ns());
        ts_fill(&st->driver_tstamp, now_ns());
        st->appl_ptr = p->boundary ? a % p->boundary : a;
        st->hw_ptr = p->boundary ? h % p->boundary : h;
        st->delay = q;
        st->avail = (uint64_t)pcm_avail(p);
        st->avail_max = st->avail;
        return 0;
    }
    case 0x21: {                                                /* DELAY */
        if (!lx_ok(arg, 8, true)) return -EFAULT;
        uint64_t a, h;
        int64_t q;
        pcm_counters(p, &a, &h, &q);
        *(int64_t *)arg = q;
        return 0;
    }
    case 0x22:                                                  /* HWSYNC */
        pcm_update(p);
        return 0;
    case 0x23: {                                                /* SYNC_PTR */
        if (!lx_ok(arg, sizeof(struct snd_pcm_sync_ptr), true)) return -EFAULT;
        struct snd_pcm_sync_ptr *sp = (struct snd_pcm_sync_ptr *)arg;
        if (sp->flags & 4)                                      /* AVAIL_MIN */
            p->avail_min = sp->c.avail_min ? sp->c.avail_min : p->avail_min;
        pcm_update(p);
        uint64_t a, h;
        int64_t q;
        pcm_counters(p, &a, &h, &q);
        sp->s.state = p->state;
        sp->s.hw_ptr = p->boundary ? h % p->boundary : h;
        ts_fill(&sp->s.tstamp, now_ns());
        sp->s.suspended_state = 0;
        ts_fill(&sp->s.audio_tstamp, now_ns());
        sp->c.appl_ptr = p->boundary ? a % p->boundary : a;
        sp->c.avail_min = p->avail_min;
        return 0;
    }
    case 0x40:                                                  /* PREPARE */
    case 0x41: {                                                /* RESET */
        if (p->state == ST_OPEN)
            return -EINVAL;
        int r = pcm_ensure_stream(p);
        if (r < 0)
            return r;
        audio_ks_flush(p->stream);
        audio_ks_pause(p->stream, false);
        uint64_t wr, rd;
        uint32_t cap;
        audio_ks_pos(p->stream, &wr, &rd, &cap);
        p->base = wr;
        p->state = ST_PREPARED;
        return 0;
    }
    case 0x42:                                                  /* START */
        if (p->state != ST_PREPARED)
            return -EINVAL;
        p->state = ST_RUNNING;
        p->trigger_ns = now_ns();
        return 0;
    case 0x43:                                                  /* DROP */
        if (p->stream)
            audio_ks_flush(p->stream);
        if (p->state != ST_OPEN)
            p->state = ST_SETUP;
        return 0;
    case 0x44: {                                                /* DRAIN */
        pcm_update(p);
        if (p->state == ST_PREPARED || p->state == ST_RUNNING || p->state == ST_DRAINING) {
            uint64_t a, h;
            int64_t q;
            pcm_counters(p, &a, &h, &q);
            if (q > 0) {
                p->state = ST_DRAINING;
                if (f->flags & O_NONBLOCK)
                    return -EAGAIN;
                while (q > 0 && !current->killed) {
                    sleep_ms(2);
                    pcm_counters(p, &a, &h, &q);
                }
            }
            p->state = ST_SETUP;
        }
        return 0;
    }
    case 0x45: {                                                /* PAUSE */
        if (!p->stream)
            return -EINVAL;
        bool on = arg != 0;
        if (on && p->state == ST_RUNNING) {
            audio_ks_pause(p->stream, true);
            p->state = ST_PAUSED;
        } else if (!on && p->state == ST_PAUSED) {
            audio_ks_pause(p->stream, false);
            p->state = ST_RUNNING;
        }
        return 0;
    }
    case 0x47:                                                  /* RESUME */
        return 0;
    case 0x48:                                                  /* XRUN */
        return 0;
    case 0x50: {                                                /* WRITEI_FRAMES */
        if (!lx_ok(arg, sizeof(struct snd_xferi), true)) return -EFAULT;
        struct snd_xferi *x = (struct snd_xferi *)arg;
        pcm_update(p);
        if (p->state == ST_XRUN)
            return -EPIPE;
        if (p->state != ST_PREPARED && p->state != ST_RUNNING)
            return -EINVAL;
        if (!lx_ok(x->buf, x->frames * 4, false)) return -EFAULT;
        uint64_t done = 0;
        while (done < x->frames) {
            int64_t av = pcm_avail(p);
            if (av <= 0) {
                if (f->flags & O_NONBLOCK) {
                    if (!done) { x->result = -EAGAIN; return -EAGAIN; }
                    break;
                }
                if (current->killed) { if (!done) return -EINTR; break; }
                sleep_ms(1);
                continue;
            }
            size_t n = (size_t)MIN((uint64_t)av, x->frames - done);
            int w = audio_ks_write(p->stream, (const uint8_t *)x->buf + done * 4, n);
            if (w < 0)
                return w;
            if (w == 0) {
                sleep_ms(1);
                continue;
            }
            done += (uint64_t)w;
            if (p->state == ST_PREPARED) {
                uint64_t a, h;
                int64_t q;
                pcm_counters(p, &a, &h, &q);
                if ((uint64_t)q >= p->start_threshold) {
                    p->state = ST_RUNNING;
                    p->trigger_ns = now_ns();
                }
            }
        }
        x->result = (int64_t)done;
        return 0;
    }
    case 0x60: case 0x61:                                       /* LINK, UNLINK */
        return 0;
    }
    return -ENOTTY;
}

static int64_t ctl_ioctl(struct snd_pcm *p, uint64_t req, uint64_t arg)
{
    (void)p;
    switch (IO_NR(req)) {
    case 0x00:
        if (!lx_ok(arg, 4, true)) return -EFAULT;
        *(int *)arg = (2 << 16) | 15;
        return 0;
    case 0x01: {
        if (!lx_ok(arg, sizeof(struct snd_ctl_card_info), true)) return -EFAULT;
        struct snd_ctl_card_info *ci = (struct snd_ctl_card_info *)arg;
        memset(ci, 0, sizeof *ci);
        strlcpy((char *)ci->id, "Monis", sizeof ci->id);
        strlcpy((char *)ci->driver, "monis-hda", sizeof ci->driver);
        strlcpy((char *)ci->name, "Monis HD Audio", sizeof ci->name);
        strlcpy((char *)ci->longname, "Monis HD Audio output (mixer)", sizeof ci->longname);
        strlcpy((char *)ci->mixername, "Monis mixer", sizeof ci->mixername);
        return 0;
    }
    case 0x10: {                                                /* ELEM_LIST: no mixer elements */
        if (!lx_ok(arg, 80, true)) return -EFAULT;
        uint32_t *l = (uint32_t *)arg;                          /* offset, space, used, count */
        l[2] = 0;
        l[3] = 0;
        return 0;
    }
    case 0x30: {                                                /* PCM_NEXT_DEVICE */
        if (!lx_ok(arg, 4, true)) return -EFAULT;
        int *d = (int *)arg;
        *d = *d < 0 ? 0 : -1;
        return 0;
    }
    case 0x31: {                                                /* PCM_INFO */
        if (!lx_ok(arg, sizeof(struct snd_pcm_info), true)) return -EFAULT;
        struct snd_pcm_info *pi = (struct snd_pcm_info *)arg;
        if (pi->device != 0 || pi->stream != 0)
            return -ENOENT;
        uint32_t dev = pi->device;
        fill_pcm_info(pi);
        pi->device = dev;
        return 0;
    }
    case 0x32:                                                  /* PCM_PREFER_SUBDEVICE */
    case 0x40:                                                  /* SUBSCRIBE_EVENTS */
        if (IO_NR(req) == 0x40 && lx_ok(arg, 4, true))
            *(int *)arg = 0;
        return 0;
    }
    return -ENOTTY;
}

static int64_t snd_ioctl1(struct file *f, uint64_t req, uint64_t arg)
{
    struct snd_pcm *p = f->priv;
    if (p->control)
        return IO_TYPE(req) == 'U' ? ctl_ioctl(p, req, arg) : -ENOTTY;
    if (IO_TYPE(req) != 'A')
        return -ENOTTY;
    return pcm_ioctl(f, p, req, arg);
}

int64_t snd_ioctl(struct file *f, uint64_t req, uint64_t arg)
{
    int64_t r = snd_ioctl1(f, req, arg);
#if SND_LOG
    struct snd_pcm *p = f->priv;
    if (r < 0 || IO_NR(req) == 0x11)
        kprintf("snd: %s ioctl %c/0x%02x -> %ld (state %d)\n", p->control ? "ctl" : "pcm", (char)IO_TYPE(req),
                (unsigned)IO_NR(req), (long)r, p->state);
#endif
    return r;
}

bool snd_is(const struct file *f)
{
    return f->fops == &snd_fops;
}

/* ---- file operations ---- */

static ssize_t snd_rw(struct file *f, void *buf, size_t n)
{
    (void)f; (void)buf; (void)n;
    return -EINVAL;
}

static ssize_t snd_wr(struct file *f, const void *buf, size_t n)
{
    (void)f; (void)buf; (void)n;
    return -EINVAL;
}

static uint32_t snd_poll(struct file *f)
{
    struct snd_pcm *p = f->priv;
    if (p->control)
        return 0;
    pcm_update(p);
    if (p->state == ST_XRUN)
        return K_POLLERR | K_POLLOUT;
    if ((p->state == ST_RUNNING || p->state == ST_PREPARED || p->state == ST_DRAINING) &&
        pcm_avail(p) >= (int64_t)p->avail_min)
        return K_POLLOUT;
    return 0;
}

static void snd_release(struct file *f)
{
    struct snd_pcm *p = f->priv;
    if (!p)
        return;
    if (p->polling)
        audio_ks_pollers(-1);
    pcm_stop_stream(p);
    kfree(p);
    f->priv = NULL;
}

static const struct fops snd_fops = { snd_rw, snd_wr, snd_poll, snd_release, S_IFCHR, NULL, NULL };

/* Intercepts opens of /dev/snd/controlC0 and /dev/snd/pcmC0D0p; NULL with *err == 0: not ours. */
struct file *snd_open(const char *path, int flags, int *err)
{
    bool ctl = !strcmp(path, "/dev/snd/controlC0");
    bool pcm = !strcmp(path, "/dev/snd/pcmC0D0p");
    if (!ctl && !pcm)
        return NULL;
    if (pcm) {
        struct audio_info ai;
        audio_get_info(&ai);
        if (ai.state == AUDIO_S_NONE) {
            *err = -ENODEV;
            return NULL;
        }
    }
#if SND_LOG
    kprintf("snd: open %s by pid %d\n", path, current->pid);
#endif
    struct snd_pcm *p = kzalloc(sizeof *p);
    struct file *f = kzalloc(sizeof *f);
    if (!p || !f) {
        kfree(p);
        kfree(f);
        *err = -ENOMEM;
        return NULL;
    }
    p->control = ctl;
    p->state = ST_OPEN;
    if (pcm) {
        p->polling = true;
        audio_ks_pollers(1);
    }
    f->fops = &snd_fops;
    f->priv = p;
    f->refs = 1;
    f->flags = O_RDWR | (flags & O_NONBLOCK);
    return f;
}

/* /dev/snd nodes so that stat()/access() succeed; open is intercepted by snd_open(). */
static const struct dev_ops snd_node_ops = { NULL, NULL, NULL, NULL };

void snd_dev_init(void)
{
    int err = 0;
    vfs_mkdir("/dev/snd");
    vfs_create("/dev/snd/controlC0", S_IFCHR | 0666, &snd_node_ops, &err);
    vfs_create("/dev/snd/pcmC0D0p", S_IFCHR | 0666, &snd_node_ops, &err);
}
