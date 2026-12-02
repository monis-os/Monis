#ifndef _LINUXKPI_NET_GSO_H
#define _LINUXKPI_NET_GSO_H
#include <linux/skbuff.h>
static inline bool skb_is_gso(const struct sk_buff *skb) { (void)skb; return false; }
#endif
