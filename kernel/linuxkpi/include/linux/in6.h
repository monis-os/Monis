#ifndef _LINUXKPI_IN6_H
#define _LINUXKPI_IN6_H
#include <linux/types.h>
struct in6_addr {
    u8 s6_addr[16];
};
struct ipv6hdr {
    u8 priority:4, version:4;
    u8 flow_lbl[3];
    __be16 payload_len;
    u8 nexthdr;
    u8 hop_limit;
    struct in6_addr saddr;
    struct in6_addr daddr;
} __packed;
#define ipv6_hdr(skb) ((struct ipv6hdr *)skb_network_header(skb))
static inline __sum16 csum_ipv6_magic(const struct in6_addr *saddr,
                                      const struct in6_addr *daddr,
                                      u32 len, u8 proto, __wsum csum) {
    (void)saddr; (void)daddr; (void)len; (void)proto; (void)csum;
    return 0;
}
#endif
