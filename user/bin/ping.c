/* ping: ICMP echo over a raw socket (SOCK_RAW + IPPROTO_ICMP sends/receives
 * whole ICMP messages -- no IP header -- and the kernel answers echo
 * requests addressed to us on its own). */
#include <stdio.h>
#include <monis/i18n.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <errno.h>
#include <monis.h>
#include <sys/socket.h>
#include <netinet/in.h>
#include <arpa/inet.h>
#include <netdb.h>

#define PAYLOAD_LEN 56
#define ICMP_LEN    (8 + PAYLOAD_LEN)

/* Same algorithm as the kernel's net_checksum(): sums 16-bit big-endian
 * words and returns the complement already in network byte order. */
static uint16_t icmp_checksum(const void *data, size_t len)
{
    const uint8_t *p = data;
    uint32_t sum = 0;
    while (len > 1) {
        sum += (uint32_t)p[0] << 8 | p[1];
        p += 2;
        len -= 2;
    }
    if (len)
        sum += (uint32_t)p[0] << 8;
    while (sum >> 16)
        sum = (sum & 0xFFFF) + (sum >> 16);
    return htons((uint16_t)~sum);
}

int main(int argc, char **argv)
{
    int count = 4;
    const char *host = NULL;

    for (int i = 1; i < argc; i++) {
        if (strcmp(argv[i], "-c") == 0 && i + 1 < argc) {
            count = atoi(argv[++i]);
        } else if (!host) {
            host = argv[i];
        } else {
            fprintf(stderr, T("usage: ping [-c N] host\n"));
            return 1;
        }
    }
    if (!host || count <= 0) {
        fprintf(stderr, T("usage: ping [-c N] host\n"));
        return 1;
    }

    uint32_t addr;
    int rr = resolve_host(host, &addr);
    if (rr < 0) {
        fprintf(stderr, T("ping: %s: %s\n"), host, strerror(-rr));
        return 1;
    }

    int fd = socket(AF_INET, SOCK_RAW, IPPROTO_ICMP);
    if (fd < 0) {
        perror("ping: socket");
        return 1;
    }

    struct sockaddr_in dst;
    memset(&dst, 0, sizeof dst);
    dst.sin_family = AF_INET;
    dst.sin_addr = addr;

    printf(T("PING %s (%s): %d data bytes\n"), host, inet_ntoa(addr), PAYLOAD_LEN);

    uint16_t id = (uint16_t)getpid();
    int sent = 0, received = 0;

    for (int seq = 1; seq <= count; seq++) {
        uint8_t buf[ICMP_LEN];
        buf[0] = 8; /* echo request */
        buf[1] = 0;
        buf[2] = buf[3] = 0;
        buf[4] = (uint8_t)(id >> 8);
        buf[5] = (uint8_t)id;
        buf[6] = (uint8_t)(seq >> 8);
        buf[7] = (uint8_t)seq;
        for (int i = 0; i < PAYLOAD_LEN; i++)
            buf[8 + i] = (uint8_t)i;
        uint16_t c = icmp_checksum(buf, sizeof buf);
        memcpy(buf + 2, &c, 2);

        sent++;
        int64_t t0 = uptime_ms();
        if (sendto(fd, buf, sizeof buf, 0, &dst) < 0) {
            printf(T("ping: sendto failed: %s\n"), strerror(errno));
            if (seq < count)
                msleep(1000);
            continue;
        }

        int64_t deadline = t0 + 1000;
        int got = 0;
        for (;;) {
            int64_t now = uptime_ms();
            if (now >= deadline)
                break;
            sockopt(fd, SO_RCVTIMEO_MS, (uint64_t)(deadline - now));
            uint8_t resp[ICMP_LEN + 32];
            struct sockaddr_in from;
            ssize_t n = recvfrom(fd, resp, sizeof resp, 0, &from);
            if (n < 8)
                break; /* timeout or error */
            if (resp[0] != 0) /* not an echo reply */
                continue;
            uint16_t rid = (uint16_t)((resp[4] << 8) | resp[5]);
            uint16_t rseq = (uint16_t)((resp[6] << 8) | resp[7]);
            if (rid != id || rseq != (uint16_t)seq)
                continue;
            int64_t t1 = uptime_ms();
            received++;
            got = 1;
            printf(T("%zd bytes from %s: icmp_seq=%d time=%lld ms\n"),
                   n, inet_ntoa(from.sin_addr), seq, (long long)(t1 - t0));
            break;
        }
        if (!got)
            printf(T("Request timeout for icmp_seq %d\n"), seq);
        if (seq < count) {
            int64_t elapsed = uptime_ms() - t0;
            if (elapsed < 1000)
                msleep((unsigned int)(1000 - elapsed));
        }
    }

    close(fd);

    int loss = sent ? (100 * (sent - received) / sent) : 0;
    printf(T("--- %s ping statistics ---\n"), host);
    printf(T("%d packets transmitted, %d received, %d%% packet loss\n"),
           sent, received, loss);
    return received > 0 ? 0 : 1;
}
