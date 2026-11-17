#ifndef _LINUXKPI_IP_H
#define _LINUXKPI_IP_H
#include <linux/types.h>
#include <linux/udp.h>
struct iphdr {
    u8 ihl:4, version:4;
    u8 tos;
    __be16 tot_len;
    __be16 id;
    __be16 frag_off;
    u8 ttl;
    u8 protocol;
    __sum16 check;
    __be32 saddr;
    __be32 daddr;
} __packed;
#define IPPROTO_TCP 6
#define IPPROTO_UDP 17
#define ip_hdr(skb) ((struct iphdr *)skb_network_header(skb))
static inline void ip_send_check(struct iphdr *iph) { (void)iph; }
#endif
