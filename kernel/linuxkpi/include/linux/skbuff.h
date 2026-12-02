#ifndef _LINUXKPI_SKBUFF_H
#define _LINUXKPI_SKBUFF_H

#include <linux/types.h>
#include <linux/slab.h>
#include <linux/gfp.h>
#include <linux/string.h>
#include <linux/list.h>
#include <linux/spinlock.h>
#include <linux/in6.h>

#define CHECKSUM_NONE        0
#define CHECKSUM_UNNECESSARY 1
#define CHECKSUM_COMPLETE    2
#define CHECKSUM_PARTIAL     3

#define SKB_GSO_TCPV4        (1 << 0)
#define SKB_GSO_TCPV6        (1 << 4)

#define MAX_SKB_FRAGS 17

typedef struct skb_frag {
    struct page *page;
    u32 page_offset;
    u32 size;
} skb_frag_t;

struct skb_shared_info {
    u8 nr_frags;
    u8 tx_flags;
    u16 gso_size;
    u16 gso_segs;
    u16 gso_type;
    struct sk_buff *frag_list;
    skb_frag_t frags[MAX_SKB_FRAGS];
};

struct sk_buff {
    struct sk_buff *next;
    struct sk_buff *prev;
    struct list_head list;
    unsigned int len;
    unsigned int data_len;
    unsigned int truesize;
    __be16 protocol;
    u8 ip_summed;
    __wsum csum;
    u8 *head;
    u8 *data;
    u8 *tail;
    u8 *end;
    u8 cb[96] __aligned(8);
    void *dev;
    u16 queue_mapping;
    u16 priority;
    struct skb_shared_info shinfo;
    struct skb_shared_hwtstamps { ktime_t hwtstamp; } hwtstamps;
};

#define skb_hwtstamps(skb) (&(skb)->hwtstamps)

static inline __wsum csum_unfold(__sum16 n) { return (__force __wsum)n; }

static inline void skb_add_rx_frag(struct sk_buff *skb, int i, struct page *page, int off, int size, unsigned int truesize) {
    struct skb_shared_info *sh = &skb->shinfo;
    if (i < MAX_SKB_FRAGS) {
        sh->frags[i].page = page;
        sh->frags[i].page_offset = off;
        sh->frags[i].size = size;
        if (i >= sh->nr_frags) sh->nr_frags = (u8)(i + 1);
    }
    skb->len += size;
    skb->data_len += size;
    skb->truesize += truesize;
}

#define skb_shinfo(SKB) (&(SKB)->shinfo)
#define skb_walk_frags(skb, iter) for ((iter) = skb_shinfo(skb)->frag_list; (iter); (iter) = (iter)->next)
static inline unsigned int skb_frag_size(const skb_frag_t *frag) { return frag->size; }
static inline void *skb_frag_address(const skb_frag_t *frag) {
    return (frag && frag->page && frag->page->addr) ? ((u8 *)frag->page->addr + frag->page_offset) : NULL;
}
static inline unsigned char *skb_mac_header(const struct sk_buff *skb) { return skb->data; }
static inline void skb_set_mac_header(struct sk_buff *skb, const int offset) { (void)skb; (void)offset; }
static inline void skb_postpush_rcsum(struct sk_buff *skb, const void *start, unsigned int len) { (void)skb; (void)start; (void)len; }
static inline int skb_checksum_help(struct sk_buff *skb) { (void)skb; return 0; }
static inline unsigned char *skb_network_header(const struct sk_buff *skb) { return skb->data; }
static inline unsigned char *skb_transport_header(const struct sk_buff *skb) { return skb->data; }
static inline int skb_network_offset(const struct sk_buff *skb) { (void)skb; return 0; }
static inline int skb_transport_offset(const struct sk_buff *skb) { (void)skb; return 0; }

struct sk_buff_head {
    struct sk_buff *next;
    struct sk_buff *prev;
    __u32 qlen;
    spinlock_t lock;
};

struct sk_buff *lkpi_alloc_skb(unsigned int size, gfp_t priority);
void lkpi_kfree_skb(struct sk_buff *skb);

static inline struct sk_buff *alloc_skb(unsigned int size, gfp_t priority) {
    return lkpi_alloc_skb(size, priority);
}
static inline struct sk_buff *dev_alloc_skb(unsigned int length) {
    return lkpi_alloc_skb(length + 64, GFP_ATOMIC);
}
static inline void kfree_skb(struct sk_buff *skb) { lkpi_kfree_skb(skb); }
static inline void dev_kfree_skb(struct sk_buff *skb) { lkpi_kfree_skb(skb); }
static inline void dev_kfree_skb_any(struct sk_buff *skb) { lkpi_kfree_skb(skb); }
static inline void consume_skb(struct sk_buff *skb) { lkpi_kfree_skb(skb); }

static inline unsigned int skb_headroom(const struct sk_buff *skb) {
    return (unsigned int)(skb->data - skb->head);
}
static inline unsigned int skb_tailroom(const struct sk_buff *skb) {
    return (unsigned int)(skb->end - skb->tail);
}
static inline void skb_reserve(struct sk_buff *skb, int len) {
    skb->data += len;
    skb->tail += len;
}
static inline void *skb_put(struct sk_buff *skb, unsigned int len) {
    void *tmp = skb->tail;
    skb->tail += len;
    skb->len += len;
    return tmp;
}
static inline void *skb_put_data(struct sk_buff *skb, const void *data, unsigned int len) {
    void *tmp = skb_put(skb, len);
    memcpy(tmp, data, len);
    return tmp;
}
static inline void *skb_put_zero(struct sk_buff *skb, unsigned int len) {
    void *tmp = skb_put(skb, len);
    memset(tmp, 0, len);
    return tmp;
}
static inline void *skb_push(struct sk_buff *skb, unsigned int len) {
    skb->data -= len;
    skb->len += len;
    return skb->data;
}
static inline void *skb_pull(struct sk_buff *skb, unsigned int len) {
    if (len > skb->len) return NULL;
    skb->len -= len;
    skb->data += len;
    return skb->data;
}
static inline void skb_trim(struct sk_buff *skb, unsigned int len) {
    if (skb->len > len) {
        skb->len = len;
        skb->tail = skb->data + len;
    }
}
static inline unsigned int skb_headlen(const struct sk_buff *skb) {
    return skb->len - skb->data_len;
}
static inline bool skb_is_nonlinear(const struct sk_buff *skb) {
    return skb->data_len != 0;
}
static inline int skb_linearize(struct sk_buff *skb) {
    (void)skb;
    return 0;
}
#define __skb_linearize(skb) skb_linearize(skb)
static inline struct sk_buff *skb_copy(const struct sk_buff *skb, gfp_t gfp) {
    struct sk_buff *n = lkpi_alloc_skb(skb->len + skb_headroom(skb), gfp);
    if (!n) return NULL;
    skb_reserve(n, (int)skb_headroom(skb));
    skb_put_data(n, skb->data, skb->len);
    memcpy(n->cb, skb->cb, sizeof(n->cb));
    return n;
}
static inline struct sk_buff *skb_clone(struct sk_buff *skb, gfp_t gfp) {
    return skb_copy(skb, gfp);
}

static inline void skb_queue_head_init(struct sk_buff_head *list) {
    spin_lock_init(&list->lock);
    list->prev = list->next = (struct sk_buff *)list;
    list->qlen = 0;
}
#define __skb_queue_head_init(list) skb_queue_head_init(list)
static inline int skb_queue_empty(const struct sk_buff_head *list) {
    return list->next == (const struct sk_buff *)list;
}
static inline unsigned int skb_queue_len(const struct sk_buff_head *list) {
    return list->qlen;
}
static inline void skb_queue_tail(struct sk_buff_head *list, struct sk_buff *newsk) {
    unsigned long fl;
    spin_lock_irqsave(&list->lock, fl);
    struct sk_buff *prev = list->prev;
    newsk->next = (struct sk_buff *)list;
    newsk->prev = prev;
    prev->next = newsk;
    list->prev = newsk;
    list->qlen++;
    spin_unlock_irqrestore(&list->lock, fl);
}
static inline struct sk_buff *skb_dequeue(struct sk_buff_head *list) {
    unsigned long fl;
    spin_lock_irqsave(&list->lock, fl);
    struct sk_buff *skb = list->next;
    if (skb == (struct sk_buff *)list) {
        spin_unlock_irqrestore(&list->lock, fl);
        return NULL;
    }
    list->next = skb->next;
    skb->next->prev = (struct sk_buff *)list;
    skb->next = skb->prev = NULL;
    list->qlen--;
    spin_unlock_irqrestore(&list->lock, fl);
    return skb;
}
static inline void skb_queue_purge(struct sk_buff_head *list) {
    struct sk_buff *skb;
    while ((skb = skb_dequeue(list)) != NULL)
        kfree_skb(skb);
}
#define __skb_dequeue(list) skb_dequeue(list)
#define __skb_queue_tail(list, skb) skb_queue_tail(list, skb)
#define __skb_queue_purge(list) skb_queue_purge(list)
static inline void skb_queue_splice_init(struct sk_buff_head *list, struct sk_buff_head *head) {
    struct sk_buff *skb;
    while ((skb = skb_dequeue(list)) != NULL)
        skb_queue_tail(head, skb);
}
static inline void skb_queue_splice_tail_init(struct sk_buff_head *list, struct sk_buff_head *head) {
    skb_queue_splice_init(list, head);
}
static inline struct sk_buff *skb_peek(const struct sk_buff_head *list) {
    struct sk_buff *skb = list->next;
    return (skb == (const struct sk_buff *)list) ? NULL : skb;
}
static inline struct sk_buff *skb_peek_tail(const struct sk_buff_head *list) {
    struct sk_buff *skb = list->prev;
    return (skb == (const struct sk_buff *)list) ? NULL : skb;
}
static inline int pskb_expand_head(struct sk_buff *skb, int nhead, int ntail, gfp_t gfp_mask) {
    (void)skb; (void)nhead; (void)ntail; (void)gfp_mask; return 0;
}
static inline struct sk_buff *skb_gso_segment(struct sk_buff *skb, u64 features) {
    (void)features; return skb;
}
static inline unsigned char *skb_tail_pointer(const struct sk_buff *skb) {
    return skb->tail;
}
static inline void skb_mark_not_on_list(struct sk_buff *skb) {
    skb->next = NULL;
    skb->prev = NULL;
}
static inline void skb_reset_mac_header(struct sk_buff *skb) { (void)skb; }
#define skb_queue_walk(queue, skb) \
    for (skb = (queue)->next; skb != (struct sk_buff *)(queue); skb = skb->next)
#define skb_queue_walk_safe(queue, skb, tmp) \
    for (skb = (queue)->next, tmp = skb->next; skb != (struct sk_buff *)(queue); skb = tmp, tmp = skb->next)
#define skb_list_walk_safe(first, skb, n) \
    for (skb = (first), n = (skb) ? (skb)->next : NULL; (skb); skb = (n), n = (skb) ? (skb)->next : NULL)

#endif /* _LINUXKPI_SKBUFF_H */
