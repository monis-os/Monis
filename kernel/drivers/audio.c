/* Audio core (WP-215).  See audio.h.
 *
 * The driver's DMA ring is played in a loop by the hardware.  `wr` counts the
 * bytes ever queued, `hw` the bytes the hardware has consumed (refreshed by
 * audio_poll() from the timer tick).  Invariant: every ring byte that has been
 * consumed is zeroed again, so an underrun plays silence, not stale audio.
 * System calls and the tick both run with interrupts off, so no locking. */
#include "audio.h"
#include "lib.h"
#include "arch.h"
#include "sched.h"

#define LEAD       2048u            /* silence kept ahead of the hardware after an underrun */
#define IDLE_MS    500u             /* stop the stream after this long without data */
#define STALL_MS   2000u            /* writer gives up if the hardware does not advance */
#define FLUSH_PAD  8192u            /* drain waits this much silence past the last frame */

static const struct audio_ops *ops;
static bool running;
static uint64_t wr, hw, data_end;
static uint64_t last_data_tick, last_hw_tick;
static int volume = 80;
static uint64_t stat_under, stat_start_tick;

void audio_register(const struct audio_ops *o)
{
    ops = o;
    memset(o->ring, 0, o->ring_size);
    if (o->set_volume)
        o->set_volume(volume);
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

void audio_poll(void)
{
    if (!ops || !running)
        return;
    uint64_t now = timer_ticks();
    uint64_t pos = ops->position();
    if (pos > hw) {
        ring_zero(hw, pos);                             /* played: back to silence */
        hw = pos;
        last_hw_tick = now;
    }
    if (wr < hw)
        wr = hw + LEAD, stat_under++;                   /* underrun: resume ahead of the DMA */
    if (wr - hw <= LEAD && now - last_data_tick > IDLE_MS) {
        kprintf("audio: stream idle-stop after %lu ms: queued %lu bytes, played %lu, %lu underruns\n", (unsigned long)(now - stat_start_tick), (unsigned long)data_end, (unsigned long)hw, (unsigned long)stat_under);
        ops->stop();
        running = false;
    }
}


int64_t audio_write(const void *buf, size_t n)
{
    if (!ops)
        return -ENODEV;
    if (n & 3)
        return -EINVAL;
    const uint8_t *src = buf;
    size_t done = 0;
    bool fresh = !running;
    if (fresh) {                                        /* queue first, start with data in place */
        memset(ops->ring, 0, ops->ring_size);
        wr = hw = data_end = 0;
    }
    while (done < n) {
        if (current->killed)
            return done ? (int64_t)done : -EINTR;
        uint64_t free_b = ops->ring_size - (wr - hw);
        if (free_b > ops->ring_size)
            free_b = 0;
        if (running && free_b == 0 && timer_ticks() - last_hw_tick > STALL_MS)
            return done ? (int64_t)done : -EIO;
        if (free_b == 0) {
            sleep_ms(1);
            continue;
        }
        size_t chunk = MIN((uint64_t)(n - done), free_b);
        uint32_t pos = (uint32_t)(wr % ops->ring_size);
        size_t first = MIN(chunk, (size_t)(ops->ring_size - pos));
        memcpy(ops->ring + pos, src + done, first);
        memcpy(ops->ring, src + done + first, chunk - first);
        wr += chunk;
        done += chunk;
        data_end = wr;
        last_data_tick = timer_ticks();
        if (!running) {
            last_hw_tick = last_data_tick;
            ops->start();
            stat_under = 0;
            stat_start_tick = last_data_tick;
            running = true;
            hw = 0;
        }
    }
    return (int64_t)done;
}

int64_t audio_volume(int64_t v)
{
    if (v >= 0 && v <= 100) {
        volume = (int)v;
        if (ops && ops->set_volume)
            ops->set_volume(volume);
    }
    return volume;
}

void audio_drain(void)
{
    if (!ops)
        return;
    while (running && hw < data_end + FLUSH_PAD && !current->killed)
        sleep_ms(2);
    if (running && hw >= data_end + FLUSH_PAD) {        /* played out: never let the DMA loop stale audio */
        ops->stop();
        running = false;
    }
}

void audio_stop(void)
{
    if (!ops || !running)
        return;
    ops->stop();
    running = false;
    wr = hw = data_end = 0;
    memset(ops->ring, 0, ops->ring_size);
}

void audio_get_info(struct audio_info *ai)
{
    memset(ai, 0, sizeof *ai);
    if (!ops) {
        ai->state = AUDIO_S_NONE;
        strlcpy(ai->name, "none", sizeof ai->name);
        return;
    }
    strlcpy(ai->name, ops->name, sizeof ai->name);
    strlcpy(ai->codec, ops->codec, sizeof ai->codec);
    ai->rate = 48000;
    ai->channels = 2;
    ai->bits = 16;
    ai->volume = (uint32_t)volume;
    ai->state = running ? AUDIO_S_PLAYING : AUDIO_S_IDLE;
    ai->buffered = running && wr > hw ? (uint32_t)(wr - hw) : 0;
    ai->played = hw;
}
