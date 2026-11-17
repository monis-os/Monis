#ifndef _LINUXKPI_UDP_H
#define _LINUXKPI_UDP_H
#include <linux/types.h>
#include <linux/skbuff.h>
struct udphdr {
    __be16 source;
    __be16 dest;
    __be16 len;
    __sum16 check;
} __packed;
static inline struct udphdr *udp_hdr(const struct sk_buff *skb) {
    return (struct udphdr *)skb_transport_header(skb);
}
#endif
