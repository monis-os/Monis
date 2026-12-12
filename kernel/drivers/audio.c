/* Audio core (WP-215, mixer WP-228).  See audio.h.
 *
 * The driver's DMA ring is played in a loop by the hardware.  Up to AUDIO_NSTREAMS client
 * streams (each with its own ring of stereo s16 frames at its own sample rate, or a static
 * one-shot buffer for the system sounds) are mixed by audio_poll(), which runs from the 1 kHz
 * timer tick: every tick it mixes enough frames into the DMA ring to stay LEAD_FRAMES (40 ms)
 * ahead of the hardware's play position, resampling each stream to 48 kHz (linear), applying
 * the per-stream and the master gain and clipping.  The 40 ms lead is the worst-case latency of
 * a new sound once the DMA is running (a cold start mixes before it starts the DMA).
 * Invariant: every DMA byte the hardware has consumed is zeroed again, so an underrun plays
 * silence, not stale audio.  `wr` of a stream counts frames ever queued, `rd` frames consumed.
 * System calls and the tick both run with interrupts off, so there is no locking. */
#include "audio.h"
#include "lib.h"
#include "arch.h"
#include "sched.h"
#include "fs.h"
#include "mm.h"

#define LEAD_MIN    2880u           /* mixed ahead of the DMA position: 60 ms to start with ... */
#define LEAD_MAX    7680u           /* ... growing by 10 ms per underrun up to 160 ms */
#define LEAD_B      (lead_frames * 4u)
#define IDLE_MS     4000u           /* stop the DMA after this long without any stream data */
#define STALL_MS    2000u           /* a writer gives up if the hardware does not advance */
#define SRC_FRAMES  32768u          /* ring per client stream (power of two): 682 ms at 48 kHz */
#define OUT_RATE    48000u
#define MIXCHUNK    240u

struct stream {
    bool used, is_static, legacy, closing, paused;
    uint8_t ch;                     /* channels of the stored source: 1 (static only) or 2 */
    uint8_t in_ch;                  /* channels the writer sends (explicit streams: 1 or 2) */
    int owner;                      /* pid, 0 for the kernel's own sounds */
    int snd;                        /* SND_* for bank sounds, else -1 */
    uint32_t gen, rate, cap;
    int vol;                        /* 0..100 */
    int16_t *src;                   /* ring (cap frames, stereo) or the static PCM */
    int16_t *ring;                  /* the kmalloc'd ring kept across slot reuse */
    uint64_t wr, rd;
    uint32_t frac;
    uint64_t last_tick;
};

static const struct audio_ops *ops;
static bool running;
static uint64_t mixed, hw;          /* DMA bytes: mixed into the ring / consumed by the hardware */
static uint64_t last_data_tick, last_hw_tick;
static int master = 70;
static bool muted;
static bool syssnd = true;
static int sndscheme = SNDSCHEME_STANDARD;  /* WP-293 */
static int sndvol = 100;                    /* WP-293: system sound volume, relative to the master */
static bool ui_ready;                       /* WP-293: the boot sequence is over: routine UI sounds may play */
static int32_t master_gain;         /* Q15 */
static uint32_t lead_frames = LEAD_MIN;
static int ks_pollers;              /* ALSA emulation: wake poll() waiters every tick while > 0 */
static uint64_t stat_under, stat_start_tick;
static int stat_maxact;             /* most streams that played at the same time since boot */
static struct stream streams[AUDIO_NSTREAMS];
static bool cfg_dirty;
static uint64_t cfg_dirty_tick;

/* ---- sound bank ---- */
struct bank_snd { int16_t *pcm; uint32_t frames, rate; uint8_t ch; };
static struct bank_snd bank[SND_COUNT];
static bool startup_pending, cfg_done;
static bool warm_hold;              /* WP-238: keep the stream running on silence until the boot sequence is over */
static uint64_t warm_t0;
#define WARM_SETTLE_B  (14400u * 4u) /* 300 ms of keep-alive noise flowing: the speaker amp is awake */
#define WARM_MAX_MS    30000u
static uint64_t startup_t0;
static const char *const snd_names[SND_COUNT] = {
    "startup", "unlock", "lock", "notify", "error", "tick", "trash", "usb_in", "usb_out", "wifi", "shot", "lowbat",
    "boot_chime", "boot_whoosh",
    "shutdown", "win_open", "win_close", "win_min", "win_restore", "menu_open", "menu_select",
    "click", "warning", "question", "info", "wifi_off", "complete"
};

static int32_t gain_q15(int v)
{
    if (v < 0) v = 0;
    if (v > 100) v = 100;
    return (int32_t)(((uint32_t)v * (uint32_t)v * 32768u) / 10000u);
}

static void master_update(void)
{
    master_gain = muted ? 0 : gain_q15(master);
}

static void cfg_changed(void)
{
    cfg_dirty = true;
    cfg_dirty_tick = timer_ticks();
}

void audio_register(const struct audio_ops *o)
{
    ops = o;
    warm_hold = true;                                   /* WP-238: start the stream now, not on the first sound */
    warm_t0 = timer_ticks();
    memset(o->ring, 0, o->ring_size);
    if (o->set_volume)
        o->set_volume(100);                             /* hardware amp fixed; master is software */
    master_update();
    audio_sound_load();
}

static void ring_zero(uint64_t from, uint64_t to)       /* absolute positions, from <= to */
{
    uint64_t len = to - from;
    if (len >= ops->ring_size) {
        memset(ops->ring, 0, ops->ring_size);
        return;
    }
    uint32_t pos = (uint32_t)(from % ops->ring_size);
    uint32_t first = MIN((uint32_t)len, ops->ring_size - pos);
    memset(ops->ring + pos, 0, first);
    memset(ops->ring, 0, (uint32_t)len - first);
}

/* ---- the mixer ---- */

static inline void fetch(const struct stream *s, uint64_t idx, int32_t *l, int32_t *r)
{
    if (s->is_static) {
        if (s->ch == 1) {
            *l = *r = s->src[idx];
        } else {
            *l = s->src[2 * idx];
            *r = s->src[2 * idx + 1];
        }
    } else {
        uint32_t k = (uint32_t)idx & (s->cap - 1);
        *l = s->src[2 * k];
        *r = s->src[2 * k + 1];
    }
}

static bool stream_has_data(const struct stream *s)
{
    return s->used && !s->paused && s->rd < s->wr;
}

/* Mixes `n` (<= MIXCHUNK) frames into `out` (interleaved stereo). */
static void mix_chunk(int16_t *out, uint32_t n)
{
    int32_t acc[MIXCHUNK * 2];
    memset(acc, 0, n * 8);
    for (int si = 0; si < AUDIO_NSTREAMS; si++) {
        struct stream *s = &streams[si];
        if (!stream_has_data(s))
            continue;
        int32_t g = (int32_t)(((int64_t)gain_q15(s->vol) * master_gain) >> 15);
        for (uint32_t i = 0; i < n; i++) {
            int32_t l, r;
            if (s->rd >= s->wr)
                break;
            if (s->rate == OUT_RATE) {
                fetch(s, s->rd, &l, &r);
                s->rd++;
            } else {
                if (!s->is_static && s->rd + 1 >= s->wr)
                    break;                              /* the interpolation partner is not there yet */
                int32_t al, ar, bl, br;
                fetch(s, s->rd, &al, &ar);
                fetch(s, s->rd + 1 < s->wr ? s->rd + 1 : s->rd, &bl, &br);
                l = al + (int32_t)((int64_t)(bl - al) * (int32_t)s->frac / (int32_t)OUT_RATE);
                r = ar + (int32_t)((int64_t)(br - ar) * (int32_t)s->frac / (int32_t)OUT_RATE);
                s->frac += s->rate;
                while (s->frac >= OUT_RATE) {
                    s->frac -= OUT_RATE;
                    s->rd++;
                }
                if (s->rd > s->wr)
                    s->rd = s->wr;
            }
            acc[2 * i] += (int32_t)(((int64_t)l * g) >> 15);
            acc[2 * i + 1] += (int32_t)(((int64_t)r * g) >> 15);
        }
    }
    for (uint32_t i = 0; i < n * 2; i++) {
        int32_t v = acc[i];
        out[i] = (int16_t)(v > 32767 ? 32767 : v < -32768 ? -32768 : v);
    }
}

static void mix_to(uint64_t target)                     /* absolute DMA byte position */
{
    int16_t tmp[MIXCHUNK * 2];
    while (mixed < target) {
        uint32_t n = (uint32_t)MIN((target - mixed) / 4, (uint64_t)MIXCHUNK);
        if (!n)
            break;
        mix_chunk(tmp, n);
        if (warm_hold) {
            /* Laptop speaker amps (Tulpar ALC274) sleep on pure digital silence and swallow the first note
             * while waking up: keep them awake with inaudible +-4 LSB noise (about -78 dBFS). */
            static uint32_t seed = 0x4C554D4Fu;
            for (uint32_t i = 0; i < n * 2; i++) {
                seed = seed * 1664525u + 1013904223u;
                int v = tmp[i] + (int)((seed >> 24) % 9u) - 4;
                tmp[i] = (int16_t)(v > 32767 ? 32767 : v < -32768 ? -32768 : v);
            }
        }
        uint32_t pos = (uint32_t)(mixed % ops->ring_size);
        uint32_t bytes = n * 4;
        uint32_t first = MIN(bytes, ops->ring_size - pos);
        memcpy(ops->ring + pos, tmp, first);
        memcpy(ops->ring, (uint8_t *)tmp + first, bytes - first);
        mixed += bytes;
    }
}

static void streams_reap(uint64_t now)
{
    for (int i = 0; i < AUDIO_NSTREAMS; i++) {
        struct stream *s = &streams[i];
        if (!s->used)
            continue;
        if (s->is_static) {
            if (s->rd >= s->wr)
                s->used = false;                        /* one-shot finished */
        } else if (s->rd >= s->wr && (s->closing || (now - s->last_tick > 1000 && s->owner && !task_find(s->owner)))) {
            s->used = false;                            /* closed and drained, or the owner is gone */
            s->gen++;
        }
    }
}

void audio_poll(void)
{
    if (!ops)
        return;
    uint64_t now = timer_ticks();
    if (warm_hold && now - warm_t0 > WARM_MAX_MS) {
        warm_hold = false;                              /* no GUI boot sequence came: idle-stop as usual */
        ui_ready = true;
    }
    if (startup_pending && (cfg_done || now - startup_t0 > 1500))
        startup_pending = false;                        /* WP-232: the GUI boot sequence plays the chime */
    if (running) {
        uint64_t pos = ops->position();
        if (pos > hw) {
            ring_zero(hw, pos);                         /* played: back to silence */
            hw = pos;
            last_hw_tick = now;
        }
    }
    bool active = false;
    int nact = 0;
    for (int i = 0; i < AUDIO_NSTREAMS; i++)
        if (stream_has_data(&streams[i]))
            nact++;
    active = nact > 0;
    if (nact > stat_maxact) {
        stat_maxact = nact;
        kprintf("audio: %d streams mixing at once\n", nact);
    }
    if (!running) {
        streams_reap(now);
        if (!active && !warm_hold)
            return;
        memset(ops->ring, 0, ops->ring_size);           /* mix first, start with data in place */
        hw = mixed = 0;
        mix_to(LEAD_B);
        ops->start();
        kprintf("audio: stream started at %lu ms%s\n", (unsigned long)now, active ? "" : " (silent warm-up)");
        running = true;
        last_hw_tick = last_data_tick = now;
        stat_under = 0;
        stat_start_tick = now;
        return;
    }
    if (mixed < hw) {                                   /* underrun (a tick was late): resync */
        mixed = hw;
        stat_under++;
        if (lead_frames < LEAD_MAX)
            lead_frames += 480;                         /* a late tick: trade latency for safety */
    }
    if (active)
        last_data_tick = now;
    mix_to(hw + LEAD_B);
    streams_reap(now);
    if (ks_pollers > 0 && (now & 3) == 0)
        wakeup(&poll_chan);                             /* ALSA pollers re-check free space at 250 Hz (avoids 1 kHz poll storms) */
    if (!active && !warm_hold && now - last_data_tick > IDLE_MS) {
        kprintf("audio: idle-stop after %lu ms: mixed %lu bytes, played %lu, %lu underruns, lead %u ms, max %d streams\n", (unsigned long)(now - stat_start_tick), (unsigned long)mixed, (unsigned long)hw, (unsigned long)stat_under, lead_frames / 48, stat_maxact);
        ops->stop();
        running = false;
    }
}

/* ---- streams (syscall context) ---- */

static struct stream *stream_alloc(void)
{
    for (int i = 0; i < AUDIO_NSTREAMS; i++)
        if (!streams[i].used) {
            struct stream *s = &streams[i];
            uint32_t gen = s->gen + 1;
            int16_t *ring = s->ring;
            memset(s, 0, sizeof *s);
            s->gen = gen;
            s->ring = ring;
            s->snd = -1;
            return s;
        }
    return NULL;
}

static struct stream *stream_open(uint32_t rate, int in_ch, bool legacy)
{
    struct stream *s = stream_alloc();
    if (!s)
        return NULL;
    if (!s->ring) {
        s->ring = kmalloc((size_t)SRC_FRAMES * 4);
        if (!s->ring)
            return NULL;
    }
    s->src = s->ring;
    s->cap = SRC_FRAMES;
    s->ch = 2;
    s->in_ch = (uint8_t)in_ch;
    s->rate = rate;
    s->vol = 100;
    s->legacy = legacy;
    s->owner = current->pid;
    s->last_tick = timer_ticks();
    s->used = true;
    return s;
}

static uint32_t handle_of(const struct stream *s)
{
    return (s->gen << 8) | (uint32_t)(s - streams + 1);
}

static struct stream *stream_by_handle(uint32_t h)
{
    uint32_t idx = (h & 0xFF);
    if (idx < 1 || idx > AUDIO_NSTREAMS)
        return NULL;
    struct stream *s = &streams[idx - 1];
    return s->used && s->gen == (h >> 8) && !s->closing && !s->is_static ? s : NULL;
}

static int64_t stream_write(struct stream *s, const void *buf, size_t n)
{
    size_t fb = (size_t)s->in_ch * 2;
    if (n % fb)
        return -EINVAL;
    size_t frames = n / fb, done = 0;
    const int16_t *in = buf;
    uint32_t gen = s->gen;
    while (done < frames) {
        if (current->killed)
            return done ? (int64_t)(done * fb) : -EINTR;
        if (!s->used || s->gen != gen)
            return done ? (int64_t)(done * fb) : -EBADF;
        uint64_t freef = s->cap - (s->wr - s->rd);
        if (freef > s->cap)
            freef = 0;
        if (freef == 0) {
            if (running && timer_ticks() - last_hw_tick > STALL_MS)
                return done ? (int64_t)(done * fb) : -EIO;
            sleep_ms(1);
            continue;
        }
        size_t chunk = MIN((uint64_t)(frames - done), freef);
        for (size_t i = 0; i < chunk; i++) {
            uint32_t k = (uint32_t)(s->wr + i) & (s->cap - 1);
            if (s->in_ch == 2) {
                s->ring[2 * k] = in[2 * (done + i)];
                s->ring[2 * k + 1] = in[2 * (done + i) + 1];
            } else {
                s->ring[2 * k] = s->ring[2 * k + 1] = in[done + i];
            }
        }
        __asm__ volatile("" ::: "memory");
        s->wr += chunk;
        done += chunk;
        s->last_tick = timer_ticks();
    }
    return (int64_t)(frames * fb);
}

static void stream_drain(struct stream *s)
{
    uint32_t gen = s->gen;
    while (s->used && s->gen == gen && s->rd < s->wr && !current->killed)
        sleep_ms(2);
    uint64_t target = mixed;
    while (running && hw < target && !current->killed && s->gen == gen)
        sleep_ms(2);
}

static struct stream *legacy_stream(bool create)
{
    for (int i = 0; i < AUDIO_NSTREAMS; i++)
        if (streams[i].used && streams[i].legacy && !streams[i].closing && streams[i].owner == current->pid)
            return &streams[i];
    return create ? stream_open(OUT_RATE, 2, true) : NULL;
}

int64_t audio_write(const void *buf, size_t n)
{
    if (!ops)
        return -ENODEV;
    if (n & 3)
        return -EINVAL;
    struct stream *s = legacy_stream(true);
    if (!s)
        return -EBUSY;
    return stream_write(s, buf, n);
}

void audio_drain(void)
{
    if (!ops)
        return;
    struct stream *s = legacy_stream(false);
    if (!s)
        return;
    stream_drain(s);
    s->closing = true;                                  /* implicit stream ends with the drain */
}

void audio_stop(void)
{
    struct stream *s = legacy_stream(false);
    if (!s)
        return;
    s->rd = s->wr;
    s->used = false;
    s->gen++;
}

int64_t audio_stream_op(const struct audio_sreq *rq, const void *buf)
{
    if (!ops)
        return -ENODEV;
    if (rq->op == ASTREAM_OPEN) {
        if (rq->rate < 4000 || rq->rate > 96000 || (rq->channels != 1 && rq->channels != 2))
            return -EINVAL;
        struct stream *s = stream_open(rq->rate, (int)rq->channels, false);
        return s ? (int64_t)handle_of(s) : -EBUSY;
    }
    struct stream *s = stream_by_handle(rq->handle);
    if (!s)
        return -EBADF;
    switch (rq->op) {
    case ASTREAM_WRITE:
        return stream_write(s, buf, rq->len);
    case ASTREAM_CLOSE:
        s->closing = true;
        return 0;
    case ASTREAM_VOLUME:
        s->vol = rq->value > 100 ? 100 : (int)rq->value;
        return 0;
    case ASTREAM_DRAIN:
        stream_drain(s);
        return 0;
    case ASTREAM_FREE: {
        uint64_t freef = s->cap - (s->wr - s->rd);
        return (int64_t)(freef > s->cap ? 0 : freef) * s->in_ch * 2;
    }
    case ASTREAM_DELAY: {
        uint64_t q = s->wr - s->rd;
        uint64_t lead = running ? (mixed > hw ? (mixed - hw) / 4 : 0) : 0;
        return (int64_t)(q + lead) * s->in_ch * 2;
    }
    }
    return -EINVAL;
}

/* ---- kernel clients (the Linux ALSA emulation, kernel/linux/linux_snd.c): 48 kHz stereo ---- */

int audio_ks_open(void)
{
    if (!ops)
        return -ENODEV;
    struct stream *s = stream_open(OUT_RATE, 2, false);
    return s ? (int)handle_of(s) : -EBUSY;
}

int audio_ks_write(int h, const void *buf, size_t frames)        /* never blocks: frames accepted */
{
    struct stream *s = stream_by_handle((uint32_t)h);
    if (!s)
        return -EBADF;
    uint64_t freef = s->cap - (s->wr - s->rd);
    if (freef > s->cap)
        freef = 0;
    size_t n = MIN((uint64_t)frames, freef);
    const int16_t *in = buf;
    for (size_t i = 0; i < n; i++) {
        uint32_t k = (uint32_t)(s->wr + i) & (s->cap - 1);
        s->ring[2 * k] = in[2 * i];
        s->ring[2 * k + 1] = in[2 * i + 1];
    }
    __asm__ volatile("" ::: "memory");
    s->wr += n;
    s->last_tick = timer_ticks();
    return (int)n;
}

bool audio_ks_pos(int h, uint64_t *wr, uint64_t *rd, uint32_t *cap)
{
    struct stream *s = stream_by_handle((uint32_t)h);
    if (!s)
        return false;
    *wr = s->wr;
    *rd = s->rd;
    *cap = s->cap;
    return true;
}

void audio_ks_flush(int h)
{
    struct stream *s = stream_by_handle((uint32_t)h);
    if (s)
        s->rd = s->wr;
}

void audio_ks_pause(int h, bool on)
{
    struct stream *s = stream_by_handle((uint32_t)h);
    if (s)
        s->paused = on;
}

void audio_ks_close(int h)
{
    struct stream *s = stream_by_handle((uint32_t)h);
    if (s) {
        s->paused = false;
        s->closing = true;
    }
}

void audio_ks_pollers(int delta) { ks_pollers += delta; }

/* ---- controls ---- */

int audio_master(void) { return master; }

void audio_set_master(int v)
{
    v = v < 0 ? 0 : v > 100 ? 100 : v;
    if (v == master)
        return;
    master = v;
    master_update();
    cfg_changed();
}

bool audio_muted(void) { return muted; }

void audio_set_mute(int m)
{
    bool nm = m == 2 ? !muted : m != 0;
    if (nm == muted)
        return;
    muted = nm;
    master_update();
    cfg_changed();
}

bool audio_syssnd(void) { return syssnd; }

int audio_sndscheme(void) { return sndscheme; }

void audio_set_sndscheme(int v)
{
    if (v < SNDSCHEME_STANDARD || v > SNDSCHEME_OFF || v == sndscheme)
        return;
    sndscheme = v;
    cfg_changed();
}

int audio_sndvol(void) { return sndvol; }

void audio_set_sndvol(int v)
{
    v = v < 0 ? 0 : v > 100 ? 100 : v;
    if (v == sndvol)
        return;
    sndvol = v;
    cfg_changed();
}

void audio_set_syssnd(bool on)
{
    if (on == syssnd)
        return;
    syssnd = on;
    cfg_changed();
}

int audio_level(void) { return muted ? 0 : master; }

bool audio_cfg_take_dirty(uint64_t *since_tick)
{
    if (!cfg_dirty || timer_ticks() - cfg_dirty_tick < 700)
        return false;
    cfg_dirty = false;
    if (since_tick)
        *since_tick = cfg_dirty_tick;
    return true;
}

int64_t audio_volume(int64_t v)
{
    if (v >= 0 && v <= 100)
        audio_set_master((int)v);
    return master;
}

void audio_cfg_done(void)
{
    cfg_done = true;
    cfg_dirty = false;                                  /* what was just applied is what is on disk */
}

void audio_startup_arm(void)
{
    startup_pending = true;
    cfg_done = false;
    startup_t0 = timer_ticks();
    warm_hold = true;                                   /* WP-238: (re)start the silent warm-up stream if it idled out */
    warm_t0 = startup_t0;
}

void audio_warm_release(void)
{
    warm_hold = false;
    ui_ready = true;
}

/* WP-238: milliseconds from now until a sound queued now reaches the speaker (the mixer lead plus the
 * wait for the next mixer tick); 0 without a device. */
uint32_t audio_sound_start_delay_ms(void)
{
    if (!ops)
        return 0;
    if (!running)
        return lead_frames / 48 + 2;
    uint64_t ahead = mixed > hw ? mixed - hw : 0;
    return (uint32_t)(ahead / 192) + 1;
}

/* ---- Rail system sounds ---- */

static uint32_t le32(const uint8_t *p) { return p[0] | p[1] << 8 | p[2] << 16 | (uint32_t)p[3] << 24; }
static uint16_t le16(const uint8_t *p) { return (uint16_t)(p[0] | p[1] << 8); }

static void bank_load_one(int id)
{
    char path[64];
    ksnprintf(path, sizeof path, "/usr/share/sounds/rail/%s.wav", snd_names[id]);
    int err = 0;
    struct file *f = vfs_open(path, O_RDONLY, &err);
    if (!f)
        return;
    size_t cap = 65536, n = 0;
    uint8_t *buf = kmalloc(cap);
    ssize_t r;
    while (buf && (r = vfs_read(f, buf + n, cap - n)) > 0) {
        n += (size_t)r;
        if (n == cap) {
            if (cap >= (4u << 20))
                break;
            uint8_t *nb = krealloc(buf, cap * 2);
            if (!nb)
                break;
            buf = nb;
            cap *= 2;
        }
    }
    file_close(f);
    if (!buf || n < 44 || memcmp(buf, "RIFF", 4) || memcmp(buf + 8, "WAVE", 4)) {
        kfree(buf);
        return;
    }
    int ch = 0, bits = 0;
    uint32_t rate = 0;
    for (size_t o = 12; o + 8 <= n;) {
        uint32_t len = le32(buf + o + 4);
        if (!memcmp(buf + o, "fmt ", 4) && o + 24 <= n) {
            ch = le16(buf + o + 10);
            rate = le32(buf + o + 12);
            bits = le16(buf + o + 22);
        } else if (!memcmp(buf + o, "data", 4)) {
            size_t avail = n - o - 8;
            if (len > avail)
                len = (uint32_t)avail;
            if (bits != 16 || (ch != 1 && ch != 2) || rate < 4000 || rate > 96000 || ((o + 8) & 1))
                break;
            bank[id].pcm = (int16_t *)(buf + o + 8);
            bank[id].frames = len / (2u * (uint32_t)ch);
            bank[id].rate = rate;
            bank[id].ch = (uint8_t)ch;
            return;
        }
        o += 8 + (size_t)len + (len & 1);
    }
    kfree(buf);
}

void audio_sound_load(void)
{
    int ok = 0;
    for (int i = 0; i < SND_COUNT; i++) {
        bank_load_one(i);
        ok += bank[i].pcm != NULL;
    }
    kprintf("audio: %d of %d Rail system sounds loaded\n", ok, SND_COUNT);
}

/* WP-293: the sound scheme.  Every request goes through one cheap gate (no allocation, no sleeping, no
 * waiting, safe from interrupt context and under the BKL):
 *  - the System sounds switch, the scheme (Standard / Quiet / Off), the master mute;
 *  - routine UI sounds wait for the end of the boot sequence;
 *  - the same sound is not restarted inside its minimum gap, routine sounds are coalesced (one per 40 ms);
 *  - a quieter class never starts while a more important sound is still sounding (it is dropped, never queued);
 *  - at most SND_MAX_LIVE sound streams, so the other mixer slots stay free for applications;
 *  - the volume is the system sound volume, lowered in the Quiet scheme and ducked while an application
 *    (Firefox, a game, a player) is playing through the mixer.
 * Dropped requests are counted next to played ones (struct audio_info snd_req / snd_played). */
enum { P_ROUTINE, P_NOTICE, P_ALERT, P_SESSION };
#define SND_MAX_LIVE   3
#define ROUTINE_GAP_MS 40
#define QUIET_PCT      55           /* Quiet scheme: volume factor */
#define DUCK_PCT       65           /* while an application plays audio */
static const struct { uint8_t prio, quiet; uint16_t gap; } snd_meta[SND_COUNT] = {
    [SND_STARTUP] = { P_SESSION, 1, 0 },    [SND_UNLOCK] = { P_SESSION, 1, 500 },  [SND_LOCK] = { P_SESSION, 1, 500 },
    [SND_NOTIFY] = { P_NOTICE, 1, 250 },    [SND_ERROR] = { P_ALERT, 1, 350 },     [SND_TICK] = { P_ROUTINE, 0, 120 },
    [SND_TRASH] = { P_NOTICE, 0, 250 },     [SND_USB_IN] = { P_NOTICE, 1, 400 },   [SND_USB_OUT] = { P_NOTICE, 1, 400 },
    [SND_WIFI] = { P_NOTICE, 1, 500 },      [SND_SHOT] = { P_NOTICE, 0, 250 },     [SND_LOWBAT] = { P_ALERT, 1, 2000 },
    [SND_BOOT_CHIME] = { P_SESSION, 1, 0 }, [SND_BOOT_WHOOSH] = { P_SESSION, 1, 0 },
    [SND_SHUTDOWN] = { P_SESSION, 1, 0 },
    [SND_WIN_OPEN] = { P_ROUTINE, 0, 120 }, [SND_WIN_CLOSE] = { P_ROUTINE, 0, 120 }, [SND_WIN_MIN] = { P_ROUTINE, 0, 120 },
    [SND_WIN_RESTORE] = { P_ROUTINE, 0, 120 }, [SND_MENU_OPEN] = { P_ROUTINE, 0, 100 }, [SND_MENU_SELECT] = { P_ROUTINE, 0, 100 },
    [SND_CLICK] = { P_ROUTINE, 0, 60 },     [SND_WARNING] = { P_ALERT, 1, 350 },   [SND_QUESTION] = { P_NOTICE, 0, 350 },
    [SND_INFO] = { P_NOTICE, 0, 300 },      [SND_WIFI_OFF] = { P_NOTICE, 1, 500 }, [SND_COMPLETE] = { P_NOTICE, 0, 400 },
};
static uint16_t snd_req[SND_MAX], snd_played[SND_MAX];
static uint64_t snd_last[SND_COUNT];                /* tick of the last start, per sound */
static uint64_t prio_until[4];                      /* tick until which a sound of that class is sounding */
static uint64_t routine_last;

static void snd_count(uint16_t *c)
{
    if (*c != 0xFFFF)
        ++*c;
}

bool audio_sound_busy(void)
{
    for (int i = 0; i < AUDIO_NSTREAMS; i++)
        if (streams[i].used && streams[i].is_static && streams[i].rd < streams[i].wr)
            return true;
    return false;
}

void audio_sound(int id)
{
    if (id < 0 || id >= SND_COUNT)
        return;
    snd_count(&snd_req[id]);
    /* Only the boot sequence (chime and whoosh) is audible. Every other system sound is silent: toasts and
     * notifications, errors, lock/unlock, USB plug/unplug, Wi-Fi, volume tick, trash, screenshot, low battery,
     * shutdown, window and menu sounds. Every caller (the compositor, the USB driver, apps through
     * AUDIO_PLAY / sound_play()) comes through here, so one gate covers them all. Application audio streams
     * (Minecraft, Firefox, the player) are separate streams and are not affected. */
    if (id != SND_BOOT_CHIME && id != SND_BOOT_WHOOSH)
        return;
    if (!ops || !syssnd || muted || sndscheme == SNDSCHEME_OFF || sndvol == 0 || !bank[id].pcm)
        return;
    int prio = snd_meta[id].prio;
    if (sndscheme == SNDSCHEME_QUIET && !snd_meta[id].quiet)
        return;
    if (!ui_ready && prio != P_SESSION)             /* USB devices found while booting, windows of the boot sequence ... */
        return;
    uint64_t now = timer_ticks();
    if (snd_last[id] && now - snd_last[id] < snd_meta[id].gap)
        return;                                     /* the same sound again too soon: coalesce */
    if (prio == P_ROUTINE && routine_last && now - routine_last < ROUTINE_GAP_MS)
        return;
    for (int q = prio + 1; q <= P_SESSION; q++)
        if (prio_until[q] > now)
            return;                                 /* a more important sound is sounding: drop, never queue */
    struct stream *s = NULL;
    int live = 0, apps = 0;
    for (int i = 0; i < AUDIO_NSTREAMS; i++) {
        if (!streams[i].used)
            continue;
        if (streams[i].is_static) {
            live += streams[i].rd < streams[i].wr;
            if (streams[i].snd == id)               /* retrigger instead of stacking */
                s = &streams[i];
        } else if (!streams[i].closing && !streams[i].paused && streams[i].rd < streams[i].wr) {
            apps++;
        }
    }
    if (!s && live >= SND_MAX_LIVE && prio != P_SESSION)
        return;
    if (!s) {
        s = stream_alloc();
        if (!s)
            return;                                 /* all slots busy: drop it */
    }
    int vol = sndvol;
    if (sndscheme == SNDSCHEME_QUIET)
        vol = vol * QUIET_PCT / 100;
    if (apps && prio != P_SESSION)
        vol = vol * DUCK_PCT / 100;                 /* mix under the application's audio, do not cover it */
    s->is_static = true;
    s->snd = id;
    s->src = bank[id].pcm;
    s->ch = bank[id].ch;
    s->rate = bank[id].rate;
    s->vol = vol < 1 ? 1 : vol;
    s->wr = bank[id].frames;
    s->rd = 0;
    s->frac = 0;
    s->cap = bank[id].frames;
    s->owner = 0;
    s->used = true;
    snd_last[id] = now ? now : 1;
    if (prio == P_ROUTINE)
        routine_last = now ? now : 1;
    uint64_t dur = (uint64_t)bank[id].frames * 1000 / (bank[id].rate ? bank[id].rate : 48000);
    if (prio_until[prio] < now + dur)
        prio_until[prio] = now + dur;
    snd_count(&snd_played[id]);
}

void audio_get_info(struct audio_info *ai)
{
    memset(ai, 0, sizeof *ai);
    ai->nslots = AUDIO_NSTREAMS;
    ai->muted = muted;
    ai->syssnd = syssnd;
    ai->scheme = (uint32_t)sndscheme;
    ai->sysvol = (uint32_t)sndvol;
    for (int i = 0; i < SND_COUNT && i < SND_MAX; i++) {
        ai->snd_req[i] = snd_req[i];
        ai->snd_played[i] = snd_played[i];
    }
    ai->volume = (uint32_t)master;
    if (!ops) {
        ai->state = AUDIO_S_NONE;
        strlcpy(ai->name, "none", sizeof ai->name);
        return;
    }
    strlcpy(ai->name, ops->name, sizeof ai->name);
    strlcpy(ai->codec, ops->codec, sizeof ai->codec);
    if (ops->describe)
        ops->describe(ai->detail, sizeof ai->detail);
    ai->rate = 48000;
    ai->channels = 2;
    ai->bits = 16;
    ai->state = running ? AUDIO_S_PLAYING : AUDIO_S_IDLE;
    for (int i = 0; i < AUDIO_NSTREAMS; i++)
        ai->nstreams += streams[i].used;
    ai->buffered = running && mixed > hw ? (uint32_t)(mixed - hw) : 0;
    ai->played = hw;
}

/* WP-232/238: true once the saved sound settings are applied (or 1.5 s passed) AND the silent warm-up stream
 * is running with 150 ms of samples consumed by the DMA, or when there is no audio device at all; the boot sequence starts its timeline (and the chime) then. */
/* WP-238: the audio clock.  audio_clock_ms: ms of output the hardware has consumed since the stream started;
 * audio_next_start_ms: the clock value at which a sound queued right now begins.  False without a running stream. */
bool audio_clock_ms(uint64_t *ms)
{
    if (!ops || !running)
        return false;
    *ms = hw / 192;
    return true;
}

bool audio_next_start_ms(uint64_t *ms)
{
    if (!ops || !running)
        return false;
    *ms = (mixed > hw ? mixed : hw) / 192;
    return true;
}

bool audio_boot_ready(void)
{
    return !ops || (!startup_pending && running && hw >= WARM_SETTLE_B);
}
