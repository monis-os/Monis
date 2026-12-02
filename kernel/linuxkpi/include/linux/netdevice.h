#ifndef _LINUXKPI_NETDEVICE_H
#define _LINUXKPI_NETDEVICE_H

#include <linux/types.h>
#include <linux/skbuff.h>
#include <linux/if_ether.h>
#include <linux/etherdevice.h>
#include <linux/timer.h>
#include <linux/workqueue.h>

typedef u64 netdev_features_t;

#define IFNAMSIZ 16
#define NETDEV_ALIGN 32

#define NETIF_F_SG          (1ULL << 0)
#define NETIF_F_IP_CSUM     (1ULL << 1)
#define NETIF_F_HW_CSUM     (1ULL << 3)
#define NETIF_F_IPV6_CSUM   (1ULL << 4)
#define NETIF_F_CSUM_MASK   (NETIF_F_IP_CSUM | NETIF_F_HW_CSUM | NETIF_F_IPV6_CSUM)
#define NETIF_F_HIGHDMA     (1ULL << 5)
#define NETIF_F_RXCSUM      (1ULL << 14)
#define NETIF_F_TSO         (1ULL << 16)
#define NETIF_F_TSO6        (1ULL << 18)
#define NETIF_F_GSO_ROBUST  (1ULL << 19)
#define NETIF_F_LLTX        (1ULL << 20)
#define NETIF_F_HW_TC       (1ULL << 21)

struct napi_struct {
    struct net_device *dev;
    int (*poll)(struct napi_struct *, int);
    struct list_head poll_list;
    bool scheduled;
    bool enabled;
};

enum {
    NETREG_UNINITIALIZED = 0,
    NETREG_REGISTERED,
    NETREG_UNREGISTERING,
    NETREG_UNREGISTERED,
    NETREG_RELEASED,
    NETREG_DUMMY,
};

struct netdev_hw_addr {
    struct list_head list;
    unsigned char addr[32];
};

struct netdev_hw_addr_list {
    struct list_head list;
    int count;
};

#define netdev_hw_addr_list_count(l) ((l)->count)
#define netdev_hw_addr_list_for_each(ha, l) \
    list_for_each_entry(ha, &(l)->list, list)

struct net_device {
    char name[IFNAMSIZ];
    u8 perm_addr[6];
    u8 dev_addr[6];
    unsigned int flags;
    int reg_state;
};

static inline int init_dummy_netdev(struct net_device *dev) {
    memset(dev, 0, sizeof(*dev));
    dev->reg_state = NETREG_DUMMY;
    return 0;
}

void lkpi_napi_add(struct napi_struct *n, struct net_device *dev, int (*poll)(struct napi_struct *, int));
void lkpi_napi_del(struct napi_struct *n);
void lkpi_napi_enable(struct napi_struct *n);
void lkpi_napi_disable(struct napi_struct *n);
bool lkpi_napi_complete_done(struct napi_struct *n, int work_done);
bool lkpi_napi_schedule_prep(struct napi_struct *n);
void lkpi___napi_schedule(struct napi_struct *n);
void lkpi_napi_schedule(struct napi_struct *n);

static inline void napi_enable(struct napi_struct *n) { lkpi_napi_enable(n); }
static inline void napi_disable(struct napi_struct *n) { lkpi_napi_disable(n); }
static inline void napi_synchronize(struct napi_struct *n) { (void)n; }
static inline bool napi_complete_done(struct napi_struct *n, int work_done) { return lkpi_napi_complete_done(n, work_done); }
static inline void napi_complete(struct napi_struct *n) { lkpi_napi_complete_done(n, 0); }
#define netif_napi_add(dev_p, napi_p, poll_fn) lkpi_napi_add((napi_p), (dev_p), (poll_fn))
static inline void netif_napi_del(struct napi_struct *n) { lkpi_napi_del(n); }
static inline bool napi_schedule_prep(struct napi_struct *n) { return lkpi_napi_schedule_prep(n); }
static inline void __napi_schedule(struct napi_struct *n) { lkpi___napi_schedule(n); }
static inline void napi_schedule(struct napi_struct *n) { lkpi_napi_schedule(n); }
static inline void napi_gro_receive(struct napi_struct *n, struct sk_buff *skb) { (void)n; kfree_skb(skb); }
static inline int netif_rx(struct sk_buff *skb) { kfree_skb(skb); return 0; }

static inline void netdev_rss_key_fill(void *buffer, size_t len) {
    u8 *p = (u8 *)buffer;
    for (size_t i = 0; i < len; i++) {
        p[i] = (u8)(0x5a ^ (i * 17));
    }
}

#endif /* _LINUXKPI_NETDEVICE_H */
