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

int main(void)
{
    srand((unsigned)uptime_ms());
    unsigned backoff = 5;
    for (;;) {
        struct netinfo ni;
        if (netinfo(&ni) < 0 || !(ni.flags & NET_CONFIGURED)) {
            msleep(1000);
            continue;
        }
        if (sync_once() == 0) {
            backoff = 5;
            msleep((unsigned)RESYNC_MS);
        } else {
            msleep(backoff * 1000);
            if (backoff < 300)
                backoff *= 2;
        }
    }
}
