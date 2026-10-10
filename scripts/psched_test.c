/* WP-292: host-side test of the autosave scheduling policy (kernel/include/persist_sched.h).
 * Build and run: make test-psched */
#include <stdio.h>
#include "../kernel/include/persist_sched.h"

static int fails;
#define CHECK(c) do { if (!(c)) { printf("FAIL line %d: %s\n", __LINE__, #c); fails++; } } while (0)

int main(void)
{
    struct psched p;

    /* clean: never due */
    ps_init(&p, 5, 0);
    ps_observe(&p, 5, 100000);
    CHECK(!p.dirty && !ps_due(&p, 100000) && ps_state(&p) == 0);

    /* one change: due 2 s later, not before */
    ps_init(&p, 5, 0);
    ps_observe(&p, 6, 10000);
    CHECK(p.dirty && ps_state(&p) == 1);
    ps_observe(&p, 6, 11900);
    CHECK(!ps_due(&p, 11900));
    ps_observe(&p, 6, 12000);
    CHECK(ps_due(&p, 12000));
    ps_result(&p, true, 6, 12000);
    CHECK(!p.dirty && ps_state(&p) == 0);

    /* continuous changes every 500 ms: debounce keeps postponing, hard limit 10 s after the first */
    ps_init(&p, 0, 0);
    uint64_t t = 20000, gen = 0, saved_at = 0;
    for (; t < 40000; t += 500) {
        ps_observe(&p, ++gen, t);
        if (ps_due(&p, t)) {
            saved_at = t;
            break;
        }
    }
    CHECK(saved_at == 30000);

    /* min gap 3 s between saves even if the 10 s limit passed long ago */
    ps_result(&p, true, gen, 30000);
    ps_observe(&p, gen + 1, 30100);
    CHECK(!ps_due(&p, 32000));            /* debounce met, gap not met until 33000 */
    CHECK(ps_due(&p, 33000));

    /* failures: stay dirty, back off 5 s, 15 s, 60 s, 60 s ... */
    ps_init(&p, 0, 0);
    ps_observe(&p, 1, 100000);
    CHECK(ps_due(&p, 102000));
    ps_result(&p, false, 0, 102000);
    CHECK(p.dirty && ps_state(&p) == 1);   /* first failure: still the calm state */
    CHECK(!ps_due(&p, 106999) && ps_due(&p, 107000));
    ps_result(&p, false, 0, 107000);
    CHECK(ps_state(&p) == 2);              /* retried once: now reported */
    CHECK(!ps_due(&p, 121999) && ps_due(&p, 122000));
    ps_result(&p, false, 0, 122000);
    CHECK(!ps_due(&p, 181999) && ps_due(&p, 182000));
    ps_result(&p, false, 0, 182000);
    CHECK(!ps_due(&p, 241999) && ps_due(&p, 242000));
    /* recovery */
    ps_result(&p, true, 1, 242000);
    CHECK(!p.dirty && ps_state(&p) == 0 && p.fails == 0);

    /* a change made while failing does not reset the backoff */
    ps_init(&p, 0, 0);
    ps_observe(&p, 1, 50000);
    ps_result(&p, false, 0, 52000);
    ps_observe(&p, 2, 53000);
    CHECK(!ps_due(&p, 56999) && ps_due(&p, 57000));

    printf(fails ? "psched: %d FAILED\n" : "psched: all passed\n", fails);
    return fails != 0;
}
