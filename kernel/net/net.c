/* The network core: Ethernet, ARP, IPv4, ICMP echo, UDP and a DHCP client.
 * It runs from the timer tick (net_poll) and from system calls, both with
 * interrupts off, so it needs no locking. */
#include "net.h"
#include "fs.h"
#include "lib.h"
#include "arch.h"

struct eth_hdr {
    uint8_t dst[6], src[6];
    uint16_t type;
} __attribute__((packed));

struct arp_pkt {
    uint16_t htype, ptype;
    uint8_t hlen, plen;
    uint16_t op;
    uint8_t sha[6];
    uint32_t spa;
    uint8_t tha[6];
    uint32_t tpa;
} __attribute__((packed));

struct ip_hdr {
    uint8_t ver_ihl, tos;
    uint16_t len, id, frag;
    uint8_t ttl, proto;
    uint16_t csum;
    uint32_t src, dst;
} __attribute__((packed));

struct udp_hdr {
    uint16_t sport, dport, len, csum;
} __attribute__((packed));

struct dhcp_msg {
    uint8_t op, htype, hlen, hops;
    uint32_t xid;
    uint16_t secs, flags;
    uint32_t ciaddr, yiaddr, siaddr, giaddr;
    uint8_t chaddr[16], sname[64], file[128];
    uint32_t magic;
    uint8_t opt[308];
} __attribute__((packed));

#define ARP_N  32
#define PEND_N 4

static const uint8_t BCAST[6] = { 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF };

static struct netdev *nd;
static uint32_t my_ip, my_mask, my_gw, my_dns, lease_s;
static char dhcp_tz[48];                 /* DHCP option 101 of the current lease (WP-224) */
static uint64_t rx_packets, tx_packets, rx_bytes, tx_bytes;
static uint16_t ip_id;
static uint64_t rng;

static struct { uint32_t ip; uint8_t mac[6]; uint64_t t; } arp[ARP_N];
/* frames waiting for an ARP answer */
static struct { bool used; uint32_t hop; uint64_t t; uint16_t len; uint8_t frame[ETH_FRAME]; } pend[PEND_N];

enum { DHCP_OFF, DHCP_SELECTING, DHCP_REQUESTING, DHCP_BOUND };
static int dhcp_state, dhcp_tries;
static uint32_t dhcp_xid, dhcp_offer, dhcp_server;
static uint64_t dhcp_next;

static void dhcp_start(void);

static inline uint64_t rdtsc_raw(void)
{
    uint32_t lo, hi;
    __asm__ volatile("rdtsc" : "=a"(lo), "=d"(hi));
    return (uint64_t)hi << 32 | lo;
}

uint32_t net_random(void)
{
    rng ^= rdtsc_raw();
    rng ^= rng << 13;
    rng ^= rng >> 7;
    rng ^= rng << 17;
    return (uint32_t)(rng >> 16);
}

uint32_t net_ip(void)
{
    return my_ip;
}

/* ---- loopback: 127.0.0.0/8 and our own address never leave the machine ----
 * Segments are queued and handed to TCP from the timer tick, so a send never re-enters the
 * receive path. */
#define LO_Q 64
static struct { uint32_t src, dst; uint16_t len; uint8_t data[ETH_MTU]; } loq[LO_Q];
static int lo_h, lo_n;

bool net_is_local(uint32_t dst)
{
    return (dst & 0xFF) == 127 || (my_ip && dst == my_ip);
}

int net_loop_tcp(uint32_t src, uint32_t dst, const void *seg, size_t len)
{
    if (len > ETH_MTU - IP_HDR || lo_n == LO_Q)
        return -ENOSPC;                        /* TCP sends it again */
    int i = (lo_h + lo_n) % LO_Q;
    loq[i].src = src;
    loq[i].dst = dst;
    loq[i].len = (uint16_t)len;
    memcpy(loq[i].data, seg, len);
    lo_n++;
    return 0;
}

static void loop_drain(void)
{
    for (int budget = 256; lo_n && budget; budget--) {
        tcp_input(loq[lo_h].src, loq[lo_h].dst, loq[lo_h].data, loq[lo_h].len);
        lo_h = (lo_h + 1) % LO_Q;
        lo_n--;
    }
}

uint16_t net_checksum(const void *data, size_t len, uint32_t sum)
{
    const uint8_t *p = data;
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

uint32_t net_pseudo(uint32_t src, uint32_t dst, uint8_t proto, size_t len)
{
    uint32_t s = ntohl(src), d = ntohl(dst);
    return (s >> 16) + (s & 0xFFFF) + (d >> 16) + (d & 0xFFFF) + proto + (uint32_t)len;
}

static void ipstr(char *buf, size_t n, uint32_t ip)
{
    const uint8_t *b = (const uint8_t *)&ip;
    ksnprintf(buf, n, "%u.%u.%u.%u", b[0], b[1], b[2], b[3]);
}

/* ---- Ethernet + ARP ---- */

static int eth_out(const void *frame, size_t len)
{
    int r = nd->send(nd, frame, len);
    if (r == 0) {
        tx_packets++;
        tx_bytes += len;
    }
    return r;
}

static int eth_send(const uint8_t *dst, uint16_t type, const void *payload, size_t len)
{
    uint8_t f[ETH_HDR + 64];
    if (len > sizeof f - ETH_HDR)
        return -EMSGSIZE;
    struct eth_hdr *e = (struct eth_hdr *)f;
    memcpy(e->dst, dst, 6);
    memcpy(e->src, nd->mac, 6);
    e->type = htons(type);
    memcpy(f + ETH_HDR, payload, len);
    return eth_out(f, ETH_HDR + len);
}

static uint8_t *arp_lookup(uint32_t ip)
{
    for (int i = 0; i < ARP_N; i++)
        if (arp[i].ip == ip && ip)
            return arp[i].mac;
    return NULL;
}

static void arp_request(uint32_t ip)
{
    struct arp_pkt a;
    memset(&a, 0, sizeof a);
    a.htype = htons(1);
    a.ptype = htons(ETH_P_IP);
    a.hlen = 6;
    a.plen = 4;
    a.op = htons(1);
    memcpy(a.sha, nd->mac, 6);
    a.spa = my_ip;
    a.tpa = ip;
    eth_send(BCAST, ETH_P_ARP, &a, sizeof a);
}

static void arp_learn(uint32_t ip, const uint8_t *mac)
{
    int slot = -1;
    for (int i = 0; i < ARP_N && slot < 0; i++)
        if (arp[i].ip == ip)
            slot = i;
    for (int i = 0; i < ARP_N && slot < 0; i++)
        if (!arp[i].ip)
            slot = i;
    if (slot < 0) {
        slot = 0;
        for (int i = 1; i < ARP_N; i++)
            if (arp[i].t < arp[slot].t)
                slot = i;
    }
    arp[slot].ip = ip;
    memcpy(arp[slot].mac, mac, 6);
    arp[slot].t = timer_ticks();
    for (int i = 0; i < PEND_N; i++)
        if (pend[i].used && pend[i].hop == ip) {
            memcpy(pend[i].frame, mac, 6);
            eth_out(pend[i].frame, pend[i].len);
            pend[i].used = false;
        }
}

static void arp_input(const uint8_t *p, size_t len)
{
    if (len < sizeof(struct arp_pkt))
        return;
    struct arp_pkt a;
    memcpy(&a, p, sizeof a);
    if (a.htype != htons(1) || a.ptype != htons(ETH_P_IP) || a.hlen != 6 || a.plen != 4)
        return;
    if (!my_ip || a.tpa != my_ip) {
        if (a.op == htons(2) && a.spa)
            arp_learn(a.spa, a.sha);
        return;
    }
    if (a.spa)
        arp_learn(a.spa, a.sha);
    if (a.op == htons(1)) {
        struct arp_pkt r = a;
        r.op = htons(2);
        memcpy(r.tha, a.sha, 6);
        r.tpa = a.spa;
        memcpy(r.sha, nd->mac, 6);
        r.spa = my_ip;
        eth_send(a.sha, ETH_P_ARP, &r, sizeof r);
    }
}

/* ---- IPv4 ---- */

int ip_send(uint32_t dst, uint8_t proto, const void *payload, size_t len)
{
    if (!nd)
        return -ENETDOWN;
    if (len > ETH_MTU - IP_HDR)
        return -EMSGSIZE;
    uint8_t f[ETH_FRAME];
    struct eth_hdr *e = (struct eth_hdr *)f;
    struct ip_hdr *h = (struct ip_hdr *)(f + ETH_HDR);
    h->ver_ihl = 0x45;
    h->tos = 0;
    h->len = htons((uint16_t)(IP_HDR + len));
    h->id = htons(ip_id++);
    h->frag = htons(0x4000);                   /* don't fragment */
    h->ttl = 64;
    h->proto = proto;
    h->csum = 0;
    h->src = my_ip;
    h->dst = dst;
    h->csum = net_checksum(h, IP_HDR, 0);
    memcpy(f + ETH_HDR + IP_HDR, payload, len);
    size_t flen = ETH_HDR + IP_HDR + len;
    memcpy(e->src, nd->mac, 6);
    e->type = htons(ETH_P_IP);

    if (dst == 0xFFFFFFFF || (my_ip && my_mask && dst == (my_ip | ~my_mask))) {
        memcpy(e->dst, BCAST, 6);
        return eth_out(f, flen);
    }
    if (!my_ip)
        return -ENETUNREACH;
    uint32_t hop = ((dst & my_mask) == (my_ip & my_mask)) ? dst : my_gw;
    if (!hop)
        return -ENETUNREACH;
    uint8_t *mac = arp_lookup(hop);
    if (mac) {
        memcpy(e->dst, mac, 6);
        return eth_out(f, flen);
    }
    int slot = 0;
    for (int i = 0; i < PEND_N; i++) {
        if (!pend[i].used) {
            slot = i;
            break;
        }
        if (pend[i].t < pend[slot].t)
            slot = i;
    }
    pend[slot].used = true;
    pend[slot].hop = hop;
    pend[slot].t = timer_ticks();
    pend[slot].len = (uint16_t)flen;
    memcpy(pend[slot].frame, f, flen);
    arp_request(hop);
    return 0;
}

static void icmp_input(uint32_t src, const uint8_t *p, size_t len)
{
    if (len < 8 || net_checksum(p, len, 0) != 0)
        return;
    if (p[0] == 8) {                           /* echo request: answer it */
        uint8_t r[ETH_MTU - IP_HDR];
        if (len > sizeof r)
            return;
        memcpy(r, p, len);
        r[0] = 0;
        r[2] = r[3] = 0;
        uint16_t c = net_checksum(r, len, 0);
        memcpy(r + 2, &c, 2);
        ip_send(src, 1, r, len);
        return;
    }
    sock_icmp_input(src, p, len);
}

/* ---- UDP + DHCP ---- */

int udp_send(uint16_t sport, uint32_t dst, uint16_t dport, const void *data, size_t len)
{
    if (len > ETH_MTU - IP_HDR - UDP_HDR)
        return -EMSGSIZE;
    uint8_t b[ETH_MTU - IP_HDR];
    struct udp_hdr *u = (struct udp_hdr *)b;
    u->sport = htons(sport);
    u->dport = htons(dport);
    u->len = htons((uint16_t)(UDP_HDR + len));
    u->csum = 0;
    memcpy(b + UDP_HDR, data, len);
    uint16_t c = net_checksum(b, UDP_HDR + len, net_pseudo(my_ip, dst, 17, UDP_HDR + len));
    u->csum = c ? c : 0xFFFF;
    int r = ip_send(dst, 17, b, UDP_HDR + len);
    return r < 0 ? r : (int)len;
}

static unsigned dhcp_n_discover, dhcp_n_offer, dhcp_n_ack;   /* for `wifi status` */

void net_dhcp_counts(unsigned *discover, unsigned *offer, unsigned *ack)
{
    *discover = dhcp_n_discover;
    *offer = dhcp_n_offer;
    *ack = dhcp_n_ack;
}

static void dhcp_send(int type)
{
    if (!nd || !nd->link_up(nd))       /* WP-223: nothing goes out while the link is down / not associated */
        return;
    struct dhcp_msg m;
    memset(&m, 0, sizeof m);
    m.op = 1;
    m.htype = 1;
    m.hlen = 6;
    m.xid = dhcp_xid;
    /* Ask for a broadcast answer, we have no address yet -- except on Wi-Fi: a
     * group-addressed frame from the access point is encrypted with the GTK
     * (and unusable if that is TKIP); the unicast reply, protected with the
     * pairwise key, reaches us anyway because ip_input() accepts any UDP
     * packet while we have no address, and dhcp_input() matches xid + chaddr. */
    m.flags = htons(!strncmp(nd->name, "Wi-Fi", 5) ? 0 : 0x8000);
    if (type == 1)
        dhcp_n_discover++;
    memcpy(m.chaddr, nd->mac, 6);
    m.magic = htonl(0x63825363);
    uint8_t *o = m.opt;
    *o++ = 53, *o++ = 1, *o++ = (uint8_t)type;
    if (type == 3) {
        *o++ = 50, *o++ = 4;
        memcpy(o, &dhcp_offer, 4), o += 4;
        if (dhcp_server) {
            *o++ = 54, *o++ = 4;
            memcpy(o, &dhcp_server, 4), o += 4;
        }
    }
    *o++ = 12, *o++ = 5;
    memcpy(o, "monis", 5), o += 5;
    *o++ = 55, *o++ = 5, *o++ = 1, *o++ = 3, *o++ = 6, *o++ = 51, *o++ = 101;   /* 101: TZ database name (RFC 4833) */
    *o++ = 255;
    udp_send(68, 0xFFFFFFFF, 67, &m, sizeof m);
}

/* WP-208: glibc's resolver reads /etc/resolv.conf (= /linux/etc/resolv.conf in the
 * sysroot overlay); regenerate it from the DHCP-provided DNS server. */
void net_write_resolv(void)
{
    char buf[160], a[16], b[16];
    ipstr(a, sizeof a, my_dns);
    ipstr(b, sizeof b, IP4(10, 0, 2, 3));
    bool same = !strcmp(a, b);
    int n = ksnprintf(buf, sizeof buf, "# generated by Monis from DHCP\nnameserver %s\n%s%s%soptions timeout:3 attempts:2\n",
                      a, same ? "" : "nameserver ", same ? "" : b, same ? "" : "\n");
    vfs_mkdir_p("/linux/etc");
    vfs_write_file("/linux/etc/resolv.conf", buf, (size_t)n);
}

static void dhcp_input(const uint8_t *p, size_t len)
{
    if (len < 240 || dhcp_state == DHCP_OFF)
        return;
    struct dhcp_msg m;
    memset(&m, 0, sizeof m);
    size_t n = MIN(len, sizeof m);
    memcpy(&m, p, n);
    if (m.op != 2 || m.xid != dhcp_xid || m.magic != htonl(0x63825363) || memcmp(m.chaddr, nd->mac, 6))
        return;
    int type = 0;
    uint32_t mask = 0, router = 0, dns = 0, server = 0, lease = 0;
    char tzn[48] = "";
    size_t olen = n - 240;
    for (size_t i = 0; i < olen;) {
        uint8_t code = m.opt[i];
        if (code == 255)
            break;
        if (code == 0) {
            i++;
            continue;
        }
        if (i + 1 >= olen || i + 2 + m.opt[i + 1] > olen)
            break;
        uint8_t l = m.opt[i + 1];
        const uint8_t *v = &m.opt[i + 2];
        if (code == 53 && l >= 1)
            type = v[0];
        else if (code == 1 && l >= 4)
            memcpy(&mask, v, 4);
        else if (code == 3 && l >= 4)
            memcpy(&router, v, 4);
        else if (code == 6 && l >= 4)
            memcpy(&dns, v, 4);
        else if (code == 54 && l >= 4)
            memcpy(&server, v, 4);
        else if (code == 101 && l >= 3 && l < sizeof tzn)
            memcpy(tzn, v, l), tzn[l] = 0;
        else if (code == 51 && l >= 4)
            lease = (uint32_t)v[0] << 24 | (uint32_t)v[1] << 16 | (uint32_t)v[2] << 8 | v[3];
        i += 2u + l;
    }
    if (type == 2)
        dhcp_n_offer++;
    else if (type == 5)
        dhcp_n_ack++;
    if (type == 2 && dhcp_state == DHCP_SELECTING) {           /* offer */
        dhcp_offer = m.yiaddr;
        dhcp_server = server;
        dhcp_state = DHCP_REQUESTING;
        dhcp_tries = 0;
        dhcp_send(3);
        dhcp_next = timer_ticks() + 3000;
    } else if (type == 5 && dhcp_state == DHCP_REQUESTING) {   /* ack */
        bool fresh = my_ip != m.yiaddr;
        my_ip = m.yiaddr;
        my_mask = mask ? mask : IP4(255, 255, 255, 0);
        my_gw = router;
        my_dns = dns ? dns : router;
        lease_s = lease ? lease : 3600;
        strlcpy(dhcp_tz, tzn, sizeof dhcp_tz);
        if (tzn[0] && fresh)
            kprintf("net: DHCP time zone %s\n", tzn);
        dhcp_state = DHCP_BOUND;
        dhcp_next = timer_ticks() + (uint64_t)lease_s * 500;   /* renew at half time */
        if (fresh) {
            char a[16], g[16], d[16];
            ipstr(a, sizeof a, my_ip);
            ipstr(g, sizeof g, my_gw);
            ipstr(d, sizeof d, my_dns);
            kprintf("net: address %s, gateway %s, dns %s\n", a, g, d);
        }
        if (fresh)
            net_write_resolv();
        if (my_gw)
            arp_request(my_gw);
    } else if (type == 6 && dhcp_state == DHCP_REQUESTING) {   /* nak */
        my_ip = 0;
        dhcp_start();
    }
}

static void dhcp_start(void)
{
    dhcp_state = DHCP_SELECTING;
    dhcp_xid = net_random();
    dhcp_tries = 0;
    dhcp_server = 0;
    dhcp_next = timer_ticks() + 3000;
    dhcp_send(1);
}

static void dhcp_timer(uint64_t now)
{
    if (dhcp_state == DHCP_OFF)
        return;
    /* WP-223: no DHCP traffic before the link is up (Wi-Fi: associated + keys); when it comes
     * up and we are not bound, start cleanly with a fresh discover. */
    static struct netdev *link_dev;
    static bool link_was_up;
    bool up = nd && nd->link_up(nd);
    if (nd != link_dev) {
        link_dev = nd;
        link_was_up = false;
    }
    if (up && !link_was_up && dhcp_state != DHCP_BOUND) {
        link_was_up = true;
        dhcp_start();
        return;
    }
    link_was_up = up;
    if (!up && dhcp_state != DHCP_BOUND) {
        dhcp_state = DHCP_SELECTING;
        dhcp_tries = 0;
        return;
    }
    if (now < dhcp_next)
        return;
    dhcp_next = now + 3000;
    switch (dhcp_state) {
    case DHCP_SELECTING:
        dhcp_send(1);
        break;
    case DHCP_REQUESTING:
        if (++dhcp_tries > 4 && !my_ip) {
            dhcp_start();
            return;
        }
        dhcp_send(3);
        break;
    case DHCP_BOUND:                           /* renew the lease we have */
        dhcp_state = DHCP_REQUESTING;
        dhcp_offer = my_ip;
        dhcp_tries = 0;
        dhcp_xid = net_random();
        dhcp_send(3);
        break;
    }
}

static void udp_input(uint32_t src, uint32_t dst, const uint8_t *p, size_t len)
{
    if (len < UDP_HDR)
        return;
    const struct udp_hdr *u = (const struct udp_hdr *)p;
    size_t ulen = ntohs(u->len);
    if (ulen < UDP_HDR || ulen > len)
        return;
    if (u->csum && net_checksum(p, ulen, net_pseudo(src, dst, 17, ulen)) != 0)
        return;
    uint16_t sport = ntohs(u->sport), dport = ntohs(u->dport);
    if (dport == 68 && sport == 67) {
        dhcp_input(p + UDP_HDR, ulen - UDP_HDR);
        return;
    }
    if (my_ip)
        sock_udp_input(src, sport, dport, p + UDP_HDR, ulen - UDP_HDR);
}

static void ip_input(const uint8_t *p, size_t len)
{
    if (len < IP_HDR)
        return;
    const struct ip_hdr *h = (const struct ip_hdr *)p;
    size_t ihl = (size_t)(h->ver_ihl & 0x0F) * 4;
    if ((h->ver_ihl >> 4) != 4 || ihl < IP_HDR || len < ihl)
        return;
    size_t total = ntohs(h->len);
    if (total < ihl || total > len || net_checksum(p, ihl, 0) != 0)
        return;
    if (ntohs(h->frag) & 0x3FFF)
        return;                                /* fragments are not supported */
    uint32_t dst = h->dst;
    bool mine = dst == 0xFFFFFFFF || (my_ip && (dst == my_ip || (my_mask && dst == (my_ip | ~my_mask))));
    if (!mine && !(h->proto == 17 && !my_ip))
        return;
    const uint8_t *data = p + ihl;
    size_t dlen = total - ihl;
    switch (h->proto) {
    case 1:
        icmp_input(h->src, data, dlen);
        break;
    case 6:
        if (my_ip && dst == my_ip)
            tcp_input(h->src, dst, data, dlen);
        break;
    case 17:
        udp_input(h->src, dst, data, dlen);
        break;
    }
}

void net_rx(const uint8_t *frame, size_t len)
{
    if (len < ETH_HDR)
        return;
    rx_packets++;
    rx_bytes += len;
    const struct eth_hdr *e = (const struct eth_hdr *)frame;
    uint16_t type = ntohs(e->type);
    if (type == ETH_P_ARP)
        arp_input(frame + ETH_HDR, len - ETH_HDR);
    else if (type == ETH_P_IP)
        ip_input(frame + ETH_HDR, len - ETH_HDR);
}

/* ---- device + timers ---- */

void net_register(struct netdev *d)
{
    if (!nd)
        nd = d;
}

struct netdev *net_active(void)
{
    return nd;
}

/* makes d the card that carries our traffic and asks for a new address */
void net_set_active(struct netdev *d)
{
    nd = d;
    my_ip = my_mask = my_gw = my_dns = 0;
    memset(arp, 0, sizeof arp);
    memset(pend, 0, sizeof pend);
    kprintf("net: now using %s\n", d->name);
    dhcp_start();
}

void net_poll(void)
{
    static uint64_t last;
    wifi_poll();
    loop_drain();
    if (nd)
        nd->poll(nd);
    uint64_t now = timer_ticks();
    if (now - last < 10)
        return;
    last = now;
    tcp_timer(now);
    if (!nd)
        return;
    dhcp_timer(now);
    for (int i = 0; i < PEND_N; i++)
        if (pend[i].used && now - pend[i].t > 3000)
            pend[i].used = false;
}

void net_get_info(struct netinfo *ni)
{
    memset(ni, 0, sizeof *ni);
    if (!nd)
        return;
    ni->flags = NET_PRESENT | (nd->link_up(nd) ? NET_LINK : 0) | (my_ip ? NET_CONFIGURED : 0);
    memcpy(ni->mac, nd->mac, 6);
    ni->mtu = ETH_MTU;
    ni->ip = my_ip;
    ni->mask = my_mask;
    ni->gateway = my_gw;
    ni->dns = my_dns;
    ni->rx_packets = rx_packets;
    ni->tx_packets = tx_packets;
    ni->rx_bytes = rx_bytes;
    ni->tx_bytes = tx_bytes;
    ni->lease_s = lease_s;
    strlcpy(ni->driver, nd->name, sizeof ni->driver);
    strlcpy(ni->tzname, dhcp_tz, sizeof ni->tzname);
}

void net_init(void)
{
    rng = rdtsc_raw() ^ 0x9E3779B97F4A7C15ULL;
    e1000_init();
    if (!nd)
        r8169_init();
    if (!nd)
        rtl8139_init();
    if (!nd)
        alx_init();
    if (!nd)
        jme_init();
    wifi_init();
    if (!nd) {
        boot_warn("network: no supported wired network card (Intel e1000/e1000e/igb/igc, Realtek r8169/rtl8139, Atheros alx, JMicron jme)");
        return;
    }
    boot_ok("network: %s, MAC %02x:%02x:%02x:%02x:%02x:%02x, link %s", nd->name,
            nd->mac[0], nd->mac[1], nd->mac[2], nd->mac[3], nd->mac[4], nd->mac[5],
            nd->link_up(nd) ? "up" : "down");
    dhcp_start();
}
