/* timesync (WP-223): SNTP client daemon. Waits for the network, asks pool.ntp.org (falling
 * back to time.google.com / time.cloudflare.com), steps the kernel wall clock and the RTC,
 * and repeats every 6 hours. One sample, round trip compensated. */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <netdb.h>
#include <sys/socket.h>
#include <arpa/inet.h>
#include <monis.h>
#include <monis/tz.h>
#include <http.h>
#include <monis/i18n.h>

#define NTP_UNIX_DELTA 2208988800ULL
#define RESYNC_MS      (6ULL * 3600 * 1000)

static uint32_t get32(const uint8_t *p)
{
    return (uint32_t)p[0] << 24 | (uint32_t)p[1] << 16 | (uint32_t)p[2] << 8 | p[3];
}

/* One query. Returns 0 and the corrected UTC time in seconds (rounded), -1 on failure. */
static int query(uint32_t ip, int64_t *utc)
{
    int fd = socket(AF_INET, SOCK_DGRAM, IPPROTO_UDP);
    if (fd < 0)
        return -1;
    sockopt(fd, SO_RCVTIMEO_MS, 2000);
    struct sockaddr_in dst;
    memset(&dst, 0, sizeof dst);
    dst.sin_family = AF_INET;
    dst.sin_port = (uint16_t)((123 << 8) | (123 >> 8));   /* htons(123) = 0x7B00 */
    dst.sin_port = 0x7B00;
    dst.sin_addr = ip;

    int rc = -1;
    for (int attempt = 0; attempt < 2 && rc < 0; attempt++) {
        uint8_t pkt[48];
        memset(pkt, 0, sizeof pkt);
        pkt[0] = (0 << 6) | (4 << 3) | 3;                  /* LI 0, version 4, mode 3 (client) */
        uint32_t nonce_hi = (uint32_t)rand() ^ (uint32_t)uptime_ms(), nonce_lo = (uint32_t)rand();
        for (int i = 0; i < 4; i++) {
            pkt[40 + i] = (uint8_t)(nonce_hi >> (24 - 8 * i));
            pkt[44 + i] = (uint8_t)(nonce_lo >> (24 - 8 * i));
        }
        int64_t t0 = uptime_ms();
        if (sendto(fd, pkt, sizeof pkt, 0, &dst) < 0)
            continue;
        uint8_t r[128];
        struct sockaddr_in from;
        ssize_t n = recvfrom(fd, r, sizeof r, 0, &from);
        int64_t t1 = uptime_ms();
        if (n < 48 || from.sin_addr != ip)
            continue;
        int li = r[0] >> 6, mode = r[0] & 7, stratum = r[1];
        if (li == 3 || mode != 4 || stratum < 1 || stratum > 15)
            continue;
        if (memcmp(r + 24, pkt + 40, 8) != 0)              /* origin must echo our transmit */
            continue;
        uint32_t sec = get32(r + 40), frac = get32(r + 44);
        if (sec == 0 && frac == 0)
            continue;
        if (sec < NTP_UNIX_DELTA)
            continue;
        int64_t ms = (int64_t)(((uint64_t)frac * 1000) >> 32);
        int64_t rtt = t1 - t0;
        int64_t unix_ms = ((int64_t)sec - (int64_t)NTP_UNIX_DELTA) * 1000 + ms + rtt / 2;
        *utc = (unix_ms + 500) / 1000;
        rc = 0;
    }
    close(fd);
    return rc;
}

static int sync_once(void)
{
    static const char *const names[] = { "0.pool.ntp.org", "1.pool.ntp.org", "2.pool.ntp.org",
                                         "3.pool.ntp.org", "time.google.com", "time.cloudflare.com" };
    int tried_pool = 0;
    for (unsigned i = 0; i < sizeof names / sizeof names[0]; i++) {
        if (i < 4)
            tried_pool++;
        uint32_t ip;
        if (resolve_host(names[i], &ip) < 0)
            continue;
        int64_t utc;
        if (query(ip, &utc) == 0) {
            if (settime(utc, ip) == 0)
                return 0;
        }
    }
    (void)tried_pool;
    return -1;
}

/* ---- automatic time zone (WP-224) ----------------------------------------- */

static void note(const char *fmt, const char *a)
{
    char m[120];
    snprintf(m, sizeof m, fmt, a ? a : "");
    tz_call(TZ_NOTE, (long)m, 0);
}

static bool auto_enabled(void)
{
    char v[8];
    return !(settings_get("tzauto", v, sizeof v) == 0 && v[0] == '0');
}

/* trims a plain-text body down to one candidate zone name */
static bool plain_zone(const struct http_response *r, char *out)
{
    if (r->status != 200 || !r->body || r->len == 0 || r->len > 60)
        return false;
    size_t n = 0;
    for (size_t i = 0; i < r->len && n < TZ_NAME_MAX - 1; i++)
        if (r->body[i] > ' ')
            out[n++] = r->body[i];
    out[n] = 0;
    return tz_name_ok(out);
}

static bool json_zone(const struct http_response *r, char *out)
{
    if (r->status != 200 || !r->body)
        return false;
    const char *p = strstr(r->body, "\"timezone\"");
    if (!p)
        return false;
    p += 10;
    while (*p == ' ' || *p == ':')
        p++;
    if (*p == '{') {                    /* ipwho.is: "timezone":{"id":"Europe/Berlin",...} */
        p = strstr(p, "\"id\"");
        if (!p)
            return false;
        p += 4;
    }
    while (*p == ' ' || *p == ':')
        p++;
    if (*p++ != '"')
        return false;
    size_t n = 0;
    while (*p && *p != '"' && n < TZ_NAME_MAX - 1) {
        if (*p == '\\') {
            p++;
            continue;
        }
        out[n++] = *p++;
    }
    out[n] = 0;
    return tz_name_ok(out);
}

/* One detection pass. Order: DHCP option 101, ipapi.co, worldtimeapi.org.
 * Returns true when an answer was obtained (applied or equal), false to try again later. */
static bool detect_zone(const struct netinfo *ni)
{
    char name[TZ_NAME_MAX];
    int how = 0;
    const char *via = "DHCP option 101";
    bool got = false;
    if (ni->tzname[0] && tz_name_ok(ni->tzname)) {
        snprintf(name, sizeof name, "%s", ni->tzname);
        how = TZ_BY_DHCP;
        got = true;
    }
    static const struct { const char *host, *url; int how; bool json; } svc[] = {
        { "ipapi.co", "https://ipapi.co/timezone", TZ_BY_IPAPI, false },
        { "worldtimeapi.org", "https://worldtimeapi.org/api/ip", TZ_BY_WORLDTIME, true },
        /* extra fallbacks: the first two need TLS 1.2 or are often down, Monis speaks TLS 1.3 only */
        { "ipwho.is", "https://ipwho.is/?fields=timezone", TZ_BY_IPWHO, true },
        { "ip-api.com", "http://ip-api.com/line/?fields=timezone", TZ_BY_IPAPICOM, false },
    };
    for (unsigned k = 0; !got && k < sizeof svc / sizeof svc[0]; k++) {
        struct http_response r;
        memset(&r, 0, sizeof r);
        int rc = http_get(svc[k].url, &r, 4096);
        if (rc == 0 && (svc[k].json ? json_zone(&r, name) : plain_zone(&r, name))) {
            how = svc[k].how;
            via = svc[k].host;
            got = true;
        } else {
            char m[100];
            snprintf(m, sizeof m, "tzdetect: %s failed (%s, error %d, status %d)", svc[k].host,
                     rc ? http_strerror(rc) : "bad answer", rc, r.status);
            tz_call(TZ_NOTE, (long)m, 0);
        }
        http_free(&r);
    }
    if (!got)
        return false;
    char cur[TZ_NAME_MAX];
    tz_get_name(cur, sizeof cur);
    if (!strcmp(cur, name)) {
        char m[100];
        snprintf(m, sizeof m, "tzdetect: zone %s unchanged (via %s)", name, via);
        tz_call(TZ_NOTE, (long)m, 0);
        return true;
    }
    if (tz_apply(name, how) < 0) {
        note("tzdetect: unknown zone %s ignored", name);
        return true;
    }
    const char *city = strrchr(name, '/');
    char disp[TZ_NAME_MAX], msg[80];
    snprintf(disp, sizeof disp, "%s", city ? city + 1 : name);
    for (char *c = disp; *c; c++)
        if (*c == '_')
            *c = ' ';
    struct win_notify wn;
    memset(&wn, 0, sizeof wn);
    snprintf(wn.title, sizeof wn.title, T("Date and time"));
    snprintf(msg, sizeof msg, T("Time zone set to %s (detected automatically)"), disp);
    snprintf(wn.body, sizeof wn.body, "%s", msg);
    sys_win_ctl(0, WINCTL_NOTIFY, (unsigned long)&wn);
    return true;
}

int main(void)
{
    srand((unsigned)uptime_ms());
    unsigned backoff = 5;
    int64_t next_sync = 0, next_detect = 0;
    uint64_t key = 0;               /* ip and gateway of the network the last detection was for */
    bool synced_once = false, was_auto = true;
    for (;;) {
        struct netinfo ni;
        if (netinfo(&ni) < 0 || !(ni.flags & NET_CONFIGURED)) {
            key = 0;                /* network gone: detect again when it returns */
            msleep(1000);
            continue;
        }
        int64_t now = uptime_ms();
        if (now >= next_sync) {
            if (sync_once() == 0) {
                backoff = 5;
                synced_once = true;
                next_sync = now + (int64_t)RESYNC_MS;
            } else {
                next_sync = now + (int64_t)backoff * 1000;
                if (backoff < 300)
                    backoff *= 2;
            }
        }
        bool au = auto_enabled();
        if (au && !was_auto)
            key = 0;                /* switched on in Settings: detect now */
        was_auto = au;
        uint64_t nk = (uint64_t)ni.ip << 32 | ni.gateway;
        if (au && (synced_once || now > 60000) && now >= next_detect && nk != key) {
            if (detect_zone(&ni)) {
                key = nk;
            } else {
                next_detect = uptime_ms() + 30000;   /* every service failed: retry in 30 s */
                note("tzdetect: no answer, retrying", NULL);
            }
        }
        msleep(2000);
    }
}
