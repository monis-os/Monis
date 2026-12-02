/* Wi-Fi link supervision decisions (WP-265), kept free of kernel calls so scripts/wifitest.c can
 * drive them on the host with simulated event sequences.
 *
 * Beacon loss counts only time during which wifi_poll() actually ran: every poll adds at most
 * WSUP_POLL_CAP_MS to the silence timer, however long the gap since the previous poll was. A
 * starved poll (BKL held for hundreds of ms, USB waits, tick deferral) therefore can never look
 * like a silent access point. Frames that queued up in the receive ring during the gap are drained
 * by rx_poll() before wsup_poll() runs, and any frame from the AP (beacon, data, management, or an
 * ack for our probe) resets the timer. Loss is declared only after ALL of: at least
 * WSUP_LOSS_MS of polled silence, at least WSUP_MIN_MISSED missed beacon intervals, and
 * WSUP_PROBES directed probes (null data + probe request) that nobody answered or acked.
 *
 * The connected sound plays only for a connection the user (or boot autoconnect) asked for, and
 * never twice within WSUP_SOUND_GAP_MS. Reconnects after a drop never play it. */
#pragma once
#include <stdint.h>
#include <stdbool.h>

#define WSUP_POLL_CAP_MS   50         /* one poll accounts for at most this much silence */
#define WSUP_PROBE_AT_MS   3000       /* start probing after this much polled silence */
#define WSUP_PROBE_EVERY   1000
#define WSUP_PROBES        2          /* unanswered probes before the link is declared lost */
#define WSUP_LOSS_MS       6000       /* polled silence needed (after the probes) */
#define WSUP_MIN_MISSED    5          /* beacon intervals that must have been missed */
#define WSUP_SOUND_GAP_MS  600000ull  /* 10 minutes */
#define WSUP_AUTO_MAX      20         /* automatic reconnect attempts per drop */

enum { WSUP_OK, WSUP_PROBE, WSUP_LOST };

struct wsup {
    bool armed;                       /* associated and keyed: supervise */
    uint64_t last_poll;
    uint32_t silent_ms;               /* polled ms since the AP was last heard */
    uint32_t beacon_ms;               /* beacon interval of the AP, ms */
    uint32_t probes;                  /* probes sent in the current silence */
    uint32_t next_probe_ms;           /* silent_ms at which the next probe goes out */
    /* counters (lifetime) */
    uint32_t polls, max_gap, long_gaps, beacons, missed, losses;
};

static inline void wsup_init(struct wsup *s)
{
    *s = (struct wsup){ .beacon_ms = 102 };
}

static inline void wsup_arm(struct wsup *s, bool on)
{
    s->armed = on;
    s->silent_ms = 0;
    s->probes = 0;
    s->next_probe_ms = WSUP_PROBE_AT_MS;
}

static inline void wsup_set_beacon_interval(struct wsup *s, uint32_t tu)
{
    uint32_t ms = tu * 1024 / 1000;
    s->beacon_ms = ms < 20 ? 20 : ms > 2000 ? 2000 : ms;
}

/* any frame from the AP, or an ack of a frame we sent it */
static inline void wsup_heard(struct wsup *s, bool beacon)
{
    if (beacon) {
        s->beacons++;
        s->missed += s->silent_ms / s->beacon_ms;
    }
    s->silent_ms = 0;
    s->probes = 0;
    s->next_probe_ms = WSUP_PROBE_AT_MS;
}

/* every wifi_poll(), after the receive ring was drained; now in ms */
static inline int wsup_poll(struct wsup *s, uint64_t now)
{
    uint32_t gap = s->last_poll ? (uint32_t)(now - s->last_poll) : 0;
    s->last_poll = now;
    s->polls++;
    if (gap > s->max_gap)
        s->max_gap = gap;
    if (gap > WSUP_POLL_CAP_MS)
        s->long_gaps++;
    if (!s->armed)
        return WSUP_OK;
    s->silent_ms += gap > WSUP_POLL_CAP_MS ? WSUP_POLL_CAP_MS : gap;
    if (s->probes >= WSUP_PROBES && s->silent_ms >= WSUP_LOSS_MS + WSUP_PROBE_AT_MS &&
        s->silent_ms / s->beacon_ms >= WSUP_MIN_MISSED) {
        s->losses++;
        s->armed = false;
        return WSUP_LOST;
    }
    if (s->silent_ms >= s->next_probe_ms && s->silent_ms / s->beacon_ms >= WSUP_MIN_MISSED) {
        s->probes++;
        s->next_probe_ms = s->silent_ms + WSUP_PROBE_EVERY;
        return WSUP_PROBE;
    }
    return WSUP_OK;
}

/* delay before automatic reconnect attempt n (1 = the first, immediate-ish one) */
static inline uint32_t wsup_backoff_ms(unsigned n)
{
    if (n <= 1)
        return 300;
    uint32_t d = 1000u * n;
    return d > 15000 ? 15000 : d;
}

struct wsnd {
    bool played;
    uint64_t last;
};

/* user_initiated: this connection was asked for by `wifi connect`, Settings or the boot autoconnect
 * (a WIFI_CONNECT call), not by the driver's own recovery after a drop */
static inline bool wsnd_decide(struct wsnd *w, bool user_initiated, uint64_t now)
{
    if (!user_initiated)
        return false;
    if (w->played && now - w->last < WSUP_SOUND_GAP_MS)
        return false;
    w->played = true;
    w->last = now;
    return true;
}
