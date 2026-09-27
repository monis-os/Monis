/* See schedule.h. Callbacks are kept in a simple unsorted array; the list is
 * expected to stay small (NetSurf schedules a handful of housekeeping
 * callbacks -- fetch polling, animation timers, reflow -- not per-frame
 * work), so linear scans are fine. */
#include <stdlib.h>
#include <string.h>
#include <stdbool.h>
#include <stdint.h>
#include <monis.h>
#include "schedule.h"

struct sched_entry {
    int64_t deadline_ms;             /* absolute, from uptime_ms() */
    void (*callback)(void *p);
    void *p;
    bool used;
};

#define MAX_SCHED 128
static struct sched_entry entries[MAX_SCHED];

#define ns_uptime_ms() uptime_ms()

static int find_entry(void (*callback)(void *p), void *p)
{
    for (int i = 0; i < MAX_SCHED; i++) {
        if (entries[i].used && entries[i].callback == callback && entries[i].p == p)
            return i;
    }
    return -1;
}

nserror ns_schedule(int t, void (*callback)(void *p), void *p)
{
    int idx = find_entry(callback, p);

    if (t < 0) {
        if (idx >= 0)
            entries[idx].used = false;
        return NSERROR_OK;
    }

    if (idx < 0) {
        for (int i = 0; i < MAX_SCHED; i++) {
            if (!entries[i].used) {
                idx = i;
                break;
            }
        }
        if (idx < 0)
            return NSERROR_NOMEM;
    }

    entries[idx].used = true;
    entries[idx].callback = callback;
    entries[idx].p = p;
    entries[idx].deadline_ms = ns_uptime_ms() + t;
    return NSERROR_OK;
}

int schedule_run(void)
{
    int64_t now = ns_uptime_ms();
    int next = -1;

    /* Run everything already due. A callback may itself call ns_schedule()
     * (including rescheduling itself), so re-scan from the top each pass
     * and cap the number of passes to avoid ever looping forever on a
     * callback that keeps rescheduling itself for "now". */
    for (int pass = 0; pass < MAX_SCHED; pass++) {
        int fire = -1;
        now = ns_uptime_ms();
        for (int i = 0; i < MAX_SCHED; i++) {
            if (entries[i].used && entries[i].deadline_ms <= now) {
                fire = i;
                break;
            }
        }
        if (fire < 0)
            break;
        void (*cb)(void *p) = entries[fire].callback;
        void *pp = entries[fire].p;
        entries[fire].used = false;
        cb(pp);
    }

    now = ns_uptime_ms();
    for (int i = 0; i < MAX_SCHED; i++) {
        if (!entries[i].used)
            continue;
        int rem = (int)(entries[i].deadline_ms - now);
        if (rem < 0)
            rem = 0;
        if (next < 0 || rem < next)
            next = rem;
    }
    return next;
}
