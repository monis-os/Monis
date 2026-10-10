/* WP-292: autosave scheduling, pure logic (no kernel dependencies) so a host test can run it.
 * Policy: save about 2 s after the LAST change, never later than 10 s after the FIRST unsaved
 * change, never more often than once per 3 s; after a failed save keep the data dirty and retry
 * after 5 s, 15 s, 60 s, then every 60 s.  All times are milliseconds. */
#ifndef PERSIST_SCHED_H
#define PERSIST_SCHED_H
#include <stdint.h>
#include <stdbool.h>

#define PS_DEBOUNCE_MS   2000
#define PS_MAX_DELAY_MS  10000
#define PS_MIN_GAP_MS    3000

struct psched {
    uint64_t seen_gen;      /* last generation observed                    */
    uint64_t saved_gen;     /* generation stored on the stick              */
    uint64_t first_ms;      /* time of the first unsaved change            */
    uint64_t last_ms;       /* time of the latest change                   */
    uint64_t last_save_ms;  /* end of the latest save attempt              */
    uint64_t retry_ms;      /* no attempt before this time (after failure) */
    uint32_t fails;         /* consecutive failed attempts                 */
    bool dirty;
};

static inline void ps_init(struct psched *p, uint64_t gen, uint64_t now)
{
    p->seen_gen = p->saved_gen = gen;
    p->first_ms = p->last_ms = 0;
    p->last_save_ms = now;
    p->retry_ms = 0;
    p->fails = 0;
    p->dirty = false;
}

static inline void ps_observe(struct psched *p, uint64_t gen, uint64_t now)
{
    if (gen == p->saved_gen) {
        p->dirty = false;
        p->seen_gen = gen;
        return;
    }
    if (!p->dirty) {
        p->dirty = true;
        p->first_ms = now;
        p->last_ms = now;
        p->seen_gen = gen;
    } else if (gen != p->seen_gen) {
        p->seen_gen = gen;
        p->last_ms = now;
    }
}

static inline bool ps_due(const struct psched *p, uint64_t now)
{
    if (!p->dirty || now < p->retry_ms || now - p->last_save_ms < PS_MIN_GAP_MS)
        return false;
    return now - p->last_ms >= PS_DEBOUNCE_MS || now - p->first_ms >= PS_MAX_DELAY_MS;
}

/* A save attempt finished.  gen is the generation that was written (valid when ok). */
static inline void ps_result(struct psched *p, bool ok, uint64_t gen, uint64_t now)
{
    p->last_save_ms = now;
    if (ok) {
        p->saved_gen = gen;
        p->fails = 0;
        p->retry_ms = 0;
        p->dirty = gen != p->seen_gen;
        if (p->dirty)
            p->first_ms = p->last_ms = now;
    } else {
        static const uint32_t back[] = { 5000, 15000, 60000 };
        p->retry_ms = now + back[p->fails < 3 ? p->fails : 2];
        p->fails++;
    }
}

/* What the UI shows: 0 saved, 1 saving, 2 failed (at least one retry has been needed). */
static inline uint32_t ps_state(const struct psched *p)
{
    if (!p->dirty)
        return 0;
    return p->fails >= 2 ? 2 : 1;
}
#endif
