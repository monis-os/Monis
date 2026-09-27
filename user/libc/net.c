/* IPv4 address helpers and a tiny DNS stub resolver. */
#include <stdint.h>
#include <stddef.h>
#include <string.h>
#include <ctype.h>
#include <stdio.h>
#include <stdlib.h>
#include <unistd.h>
#include <errno.h>
#include <monis.h>
#include <sys/socket.h>
#include <netinet/in.h>
#include <arpa/inet.h>
#include <netdb.h>

/* ------------------------------------------------------------------ */
/* dotted-quad <-> uint32_t (network byte order)                       */
/* ------------------------------------------------------------------ */

int inet_aton(const char *cp, void *out_)
{
    uint32_t *out = (uint32_t *)out_;
    if (!cp || !out)
        return 0;
    unsigned vals[4];
    const char *p = cp;
    for (int i = 0; i < 4; i++) {
        if (!isdigit((unsigned char)*p))
            return 0;
        long v = 0;
        int digits = 0;
        while (isdigit((unsigned char)*p)) {
            v = v * 10 + (*p - '0');
            if (v > 255)
                return 0;
            p++;
            if (++digits > 3)
                return 0;
        }
        vals[i] = (unsigned)v;
        if (i < 3) {
            if (*p != '.')
                return 0;
            p++;
        }
    }
    if (*p != '\0')
        return 0;
    *out = (uint32_t)vals[0] | ((uint32_t)vals[1] << 8) |
           ((uint32_t)vals[2] << 16) | ((uint32_t)vals[3] << 24);
    return 1;
}

uint32_t inet_addr(const char *cp)
{
    uint32_t a;
    if (!inet_aton(cp, &a))
        return INADDR_NONE;
    return a;
}

char *inet_ntoa(uint32_t addr)
{
    static char buf[16];
    const uint8_t *b = (const uint8_t *)&addr;
    snprintf(buf, sizeof buf, "%d.%d.%d.%d", b[0], b[1], b[2], b[3]);
    return buf;
}

/* ------------------------------------------------------------------ */
/* Minimal DNS resolver (UDP, one question, A records only)            */
/* ------------------------------------------------------------------ */

#define DNS_CACHE_N 8

struct dns_cache_entry {
    char name[128];
    uint32_t addr;
    int valid;
};

static struct dns_cache_entry dns_cache[DNS_CACHE_N];
static int dns_cache_pos;
static int dns_seeded;

/* Encodes "a.b.c" as length-prefixed labels terminated by a 0 byte.
 * Returns the number of bytes written, or -1 if it does not fit. */
static int dns_encode_name(uint8_t *buf, size_t cap, const char *name)
{
    size_t pos = 0;
    const char *p = name;
    while (*p) {
        const char *dot = strchr(p, '.');
        size_t l = dot ? (size_t)(dot - p) : strlen(p);
        if (l == 0 || l > 63)
            return -1;
        if (pos + 1 + l >= cap)
            return -1;
        buf[pos++] = (uint8_t)l;
        memcpy(buf + pos, p, l);
        pos += l;
        p += l;
        if (*p == '.')
            p++;
    }
    if (pos + 1 >= cap)
        return -1;
    buf[pos++] = 0;
    return (int)pos;
}

/* Advances *out_off past one (possibly compressed) name, bounds-checked
 * against buf[0..len). Does not follow compression pointers -- a pointer
 * always occupies exactly 2 bytes at the point where it appears. */
static int dns_skip_name(const uint8_t *buf, size_t len, size_t off, size_t *out_off)
{
    while (off < len) {
        uint8_t c = buf[off];
        if ((c & 0xC0) == 0xC0) {
            if (off + 1 >= len)
                return -1;
            *out_off = off + 2;
            return 0;
        } else if (c == 0) {
            *out_off = off + 1;
            return 0;
        } else {
            size_t l = c;
            off += 1;
            if (off + l > len)
                return -1;
            off += l;
        }
    }
    return -1;
}

int resolve_host(const char *name, uint32_t *addr)
{
    if (!name || !*name || !addr)
        return -EINVAL;

    uint32_t literal;
    if (inet_aton(name, &literal)) {
        *addr = literal;
        return 0;
    }

    size_t nlen = strlen(name);
    if (nlen >= sizeof dns_cache[0].name)
        return -EINVAL;

    for (int i = 0; i < DNS_CACHE_N; i++)
        if (dns_cache[i].valid && strcasecmp(dns_cache[i].name, name) == 0) {
            *addr = dns_cache[i].addr;
            return 0;
        }

    struct netinfo ni;
    if (netinfo(&ni) < 0)
        return -errno;
    if (!(ni.flags & NET_CONFIGURED) || !ni.dns)
        return -ENETUNREACH;

    uint8_t pkt[320];
    int nl = dns_encode_name(pkt + 12, sizeof pkt - 12 - 4, name);
    if (nl < 0)
        return -EINVAL;
    size_t qlen = (size_t)12 + (size_t)nl;
    pkt[qlen++] = 0;
    pkt[qlen++] = 1; /* QTYPE  = A */
    pkt[qlen++] = 0;
    pkt[qlen++] = 1; /* QCLASS = IN */

    int fd = socket(AF_INET, SOCK_DGRAM, IPPROTO_UDP);
    if (fd < 0)
        return -errno;
    sockopt(fd, SO_RCVTIMEO_MS, 1500);

    struct sockaddr_in dst;
    memset(&dst, 0, sizeof dst);
    dst.sin_family = AF_INET;
    dst.sin_port = htons(53);
    dst.sin_addr = ni.dns;

    if (!dns_seeded) {
        srand((unsigned)(uptime_ms() ^ getpid()));
        dns_seeded = 1;
    }

    int result = -ETIMEDOUT;
    for (int attempt = 0; attempt < 3; attempt++) {
        uint16_t id = (uint16_t)rand();
        pkt[0] = (uint8_t)(id >> 8);
        pkt[1] = (uint8_t)id;
        pkt[2] = 0x01; /* RD */
        pkt[3] = 0x00;
        pkt[4] = 0;
        pkt[5] = 1; /* QDCOUNT = 1 */
        pkt[6] = pkt[7] = pkt[8] = pkt[9] = pkt[10] = pkt[11] = 0;

        if (sendto(fd, pkt, qlen, 0, &dst) < 0) {
            result = -errno;
            continue;
        }

        uint8_t resp[512];
        struct sockaddr_in from;
        ssize_t n = recvfrom(fd, resp, sizeof resp, 0, &from);
        if (n < 12) {
            result = (n < 0) ? -errno : -EIO;
            continue;
        }
        size_t rn = (size_t)n;
        uint16_t rid = (uint16_t)((resp[0] << 8) | resp[1]);
        if (rid != id)
            continue;
        uint16_t flags = (uint16_t)((resp[2] << 8) | resp[3]);
        if (!(flags & 0x8000))
            continue;
        int rcode = flags & 0xF;
        if (rcode == 3) { /* NXDOMAIN */
            close(fd);
            return -ENOENT;
        }
        if (rcode != 0) {
            result = -EIO;
            continue;
        }
        uint16_t qdcount = (uint16_t)((resp[4] << 8) | resp[5]);
        uint16_t ancount = (uint16_t)((resp[6] << 8) | resp[7]);

        size_t p = 12;
        int ok = 1;
        for (int q = 0; q < qdcount && ok; q++) {
            if (dns_skip_name(resp, rn, p, &p) < 0 || p + 4 > rn) {
                ok = 0;
                break;
            }
            p += 4;
        }
        if (!ok)
            continue;

        uint32_t found = 0;
        int have = 0;
        for (int a = 0; a < ancount && ok && !have; a++) {
            if (dns_skip_name(resp, rn, p, &p) < 0 || p + 10 > rn) {
                ok = 0;
                break;
            }
            uint16_t rtype = (uint16_t)((resp[p] << 8) | resp[p + 1]);
            uint16_t rclass = (uint16_t)((resp[p + 2] << 8) | resp[p + 3]);
            uint16_t rdlen = (uint16_t)((resp[p + 8] << 8) | resp[p + 9]);
            p += 10;
            if (p + rdlen > rn) {
                ok = 0;
                break;
            }
            if (rtype == 1 && rclass == 1 && rdlen == 4) {
                memcpy(&found, resp + p, 4);
                have = 1;
            }
            p += rdlen; /* CNAME or anything else: skip over it */
        }
        if (!ok)
            continue;
        if (have) {
            *addr = found;
            strncpy(dns_cache[dns_cache_pos].name, name, sizeof dns_cache[0].name - 1);
            dns_cache[dns_cache_pos].name[sizeof dns_cache[0].name - 1] = '\0';
            dns_cache[dns_cache_pos].addr = found;
            dns_cache[dns_cache_pos].valid = 1;
            dns_cache_pos = (dns_cache_pos + 1) % DNS_CACHE_N;
            close(fd);
            return 0;
        }
        result = -ENOENT;
    }
    close(fd);
    return result;
}
