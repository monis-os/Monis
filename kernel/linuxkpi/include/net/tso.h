#ifndef _LINUXKPI_NET_TSO_H
#define _LINUXKPI_NET_TSO_H
#include <linux/skbuff.h>
#include <linux/tcp.h>
struct tso_t {
    int next_frag_idx;
    void *data;
    size_t size;
    u16 ip_id;
    int ipv6;
    u32 tcp_seq;
};
static inline int tso_count_descs(const struct sk_buff *skb) { (void)skb; return 1; }
static inline int tso_start(struct sk_buff *skb, struct tso_t *tso) {
    tso->data = skb->data;
    tso->size = skb_headlen(skb);
    return 0;
}
static inline void tso_build_hdr(const struct sk_buff *skb, char *hdr, struct tso_t *tso,
                                 int size, bool is_last) {
    (void)skb; (void)hdr; (void)tso; (void)size; (void)is_last;
}
static inline void tso_build_data(const struct sk_buff *skb, struct tso_t *tso, int size) {
    (void)skb; tso->data = (u8 *)tso->data + size; tso->size -= (size_t)size;
}
#endif
