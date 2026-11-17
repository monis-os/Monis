#ifndef _LINUXKPI_NET_NETLINK_H
#define _LINUXKPI_NET_NETLINK_H
#include <linux/types.h>
struct nlattr { u16 nla_len; u16 nla_type; };
struct nla_policy { u8 type; u16 len; };
#define NLA_POLICY_MAX_LEN(l) { .len = (l) }
#endif
