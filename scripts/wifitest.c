/* Host-side test of the Wi-Fi link supervision logic (WP-265): kernel/net/wifi/wifi_sup.h driven with
 * simulated event sequences. Build and run (WSL):
 *   gcc -std=gnu11 -Wall -Wextra -fsanitize=address,undefined -Ikernel/net/wifi scripts/wifitest.c -o build/wifitest && build/wifitest
 */
#include <stdio.h>
#include <stdlib.h>
#include "wifi_sup.h"

static int fails;
#define CHECK(c, ...) do { if (!(c)) { fails++; printf("FAIL line %d: ", __LINE__); printf(__VA_ARGS__); printf("\n"); } } while (0)

/* poll every `step` ms from t0 to t1; beacons every 102 ms until `beacons_until`. Returns the first
 * non-OK verdict (and its time via *when), or WSUP_OK. */
static int run(struct wsup *s, uint64_t t0, uint64_t t1, unsigned step, uint64_t beacons_until, uint64_t *when,
               unsigned *probes)
{
    uint64_t next_b = (t0 / 102 + 1) * 102;
    for (uint64_t t = t0; t <= t1; t += step) {
        while (next_b <= t && next_b <= beacons_until) {
            wsup_heard(s, true);
            next_b += 102;
        }
        int v = wsup_poll(s, t);
        if (v == WSUP_PROBE && probes)
            (*probes)++;
        if (v == WSUP_LOST) {
            if (when)
                *when = t;
            return v;
        }
    }
    return WSUP_OK;
}

int main(void)
{
    struct wsup s;
    uint64_t when = 0;
    unsigned probes;

    /* 1. a healthy link polled every ms never probes or drops */
    wsup_init(&s);
    wsup_arm(&s, true);
    probes = 0;
    CHECK(run(&s, 1000, 60000, 1, 1ull << 62, &when, &probes) == WSUP_OK && probes == 0, "healthy link must stay quiet");

    /* 2. a starved poll: 500 ms, then 2 s, then 12 s gaps with beacons waiting in the ring (the drain calls
     *    wsup_heard before the poll) must not be loss */
    wsup_init(&s);
    wsup_arm(&s, true);
    wsup_poll(&s, 1000);
    wsup_heard(&s, true);
    CHECK(wsup_poll(&s, 1500) == WSUP_OK, "500 ms gap");
    CHECK(s.silent_ms <= WSUP_POLL_CAP_MS, "500 ms gap counted as %u ms of silence", s.silent_ms);
    wsup_heard(&s, true);
    CHECK(wsup_poll(&s, 3500) == WSUP_OK, "2 s gap");
    wsup_heard(&s, true);
    CHECK(wsup_poll(&s, 15500) == WSUP_OK, "12 s gap");
    CHECK(s.max_gap == 12000 && s.long_gaps == 3, "gap statistics: max %u long %u", s.max_gap, s.long_gaps);

    /* 3. even with NO frame heard across a huge gap, the gap itself is never counted as silence */
    wsup_init(&s);
    wsup_arm(&s, true);
    wsup_poll(&s, 1000);
    CHECK(wsup_poll(&s, 31000) == WSUP_OK, "30 s gap alone must not drop the link");
    CHECK(s.silent_ms == WSUP_POLL_CAP_MS, "silence after 30 s gap: %u", s.silent_ms);

    /* 4. genuine beacon loss: the AP goes away at t=10000; detected after probes, within a bound */
    wsup_init(&s);
    wsup_arm(&s, true);
    probes = 0;
    int v = run(&s, 1000, 40000, 1, 10000, &when, &probes);
    CHECK(v == WSUP_LOST, "genuine loss must be detected");
    CHECK(probes >= WSUP_PROBES, "expected at least %d probes, got %u", WSUP_PROBES, probes);
    CHECK(when - 10000 >= 3000 + 1000 + 1, "loss declared too early: %llu ms after the last beacon",
          (unsigned long long)(when - 10000));
    CHECK(when - 10000 <= 10500, "loss declared too late: %llu ms", (unsigned long long)(when - 10000));
    printf("genuine loss detected %llu ms after the last beacon (%u probes)\n", (unsigned long long)(when - 10000), probes);

    /* 5. a probe ack (null frame acked) rescues a link whose beacons are missing */
    wsup_init(&s);
    wsup_arm(&s, true);
    probes = 0;
    for (uint64_t t = 1000; t < 60000; t++) {
        if (t < 5000 && t % 102 == 0)
            wsup_heard(&s, true);
        if (wsup_poll(&s, t) == WSUP_PROBE)
            wsup_heard(&s, false);             /* acked */
        if (s.losses) {
            CHECK(0, "acked probes must keep the link");
            break;
        }
    }

    /* 6. 500 ms starved gap in the middle of a normal link while beacons keep arriving */
    wsup_init(&s);
    wsup_arm(&s, true);
    probes = 0;
    run(&s, 1000, 5000, 1, 1ull << 62, &when, &probes);
    wsup_heard(&s, true);
    wsup_poll(&s, 5500);
    CHECK(run(&s, 5501, 20000, 1, 1ull << 62, &when, &probes) == WSUP_OK && probes == 0, "no probe after a starved gap");

    /* 7. sound rules */
    struct wsnd w = { 0 };
    uint64_t T = 5000;
    CHECK(wsnd_decide(&w, true, T) == true, "first user/boot connect plays");
    CHECK(wsnd_decide(&w, false, T + 20000) == false, "automatic reconnect is silent");
    CHECK(wsnd_decide(&w, false, T + 700000) == false, "automatic reconnect is silent even after 10 minutes");
    CHECK(wsnd_decide(&w, true, T + 60000) == false, "manual connect within 10 minutes is silent");
    CHECK(wsnd_decide(&w, true, T + 599999) == false, "just under 10 minutes");
    CHECK(wsnd_decide(&w, true, T + 600000) == true, "manual connect after 10 minutes plays");
    CHECK(wsnd_decide(&w, true, T + 600001) == false, "and the timer restarts");
    /* repeated reconnects: 50 drops, all automatic, none plays */
    struct wsnd w2 = { 0 };
    int played = wsnd_decide(&w2, true, 1000) ? 1 : 0;
    for (int i = 0; i < 50; i++)
        played += wsnd_decide(&w2, false, 1000 + 30000ull * (i + 1)) ? 1 : 0;
    CHECK(played == 1, "50 automatic reconnects played %d sounds", played);

    /* 8. backoff */
    CHECK(wsup_backoff_ms(1) == 300 && wsup_backoff_ms(2) == 2000 && wsup_backoff_ms(40) == 15000, "backoff");

    /* 9. disarm/re-arm (deauth then reconnect) resets the silence */
    wsup_init(&s);
    wsup_arm(&s, true);
    run(&s, 1000, 4500, 1, 1000, &when, NULL);
    wsup_arm(&s, false);
    wsup_arm(&s, true);
    CHECK(s.silent_ms == 0 && s.probes == 0, "re-arm resets");

    if (fails) {
        printf("wifitest: %d FAILED\n", fails);
        return 1;
    }
    printf("wifitest: PASS\n");
    return 0;
}
