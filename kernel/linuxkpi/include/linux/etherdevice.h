#ifndef _LINUXKPI_ETHERDEVICE_H
#define _LINUXKPI_ETHERDEVICE_H

#include <linux/types.h>
#include <linux/string.h>
#include <linux/if_ether.h>

static inline bool is_zero_ether_addr(const u8 *addr) {
    return (addr[0] | addr[1] | addr[2] | addr[3] | addr[4] | addr[5]) == 0;
}

static inline bool is_multicast_ether_addr(const u8 *addr) {
    return (addr[0] & 0x01) != 0;
}

static inline bool is_broadcast_ether_addr(const u8 *addr) {
    return (addr[0] & addr[1] & addr[2] & addr[3] & addr[4] & addr[5]) == 0xff;
}

static inline bool is_unicast_ether_addr(const u8 *addr) {
    return !is_multicast_ether_addr(addr);
}

static inline bool is_valid_ether_addr(const u8 *addr) {
    return !is_multicast_ether_addr(addr) && !is_zero_ether_addr(addr);
}

static inline bool ether_addr_equal(const u8 *addr1, const u8 *addr2) {
    return memcmp(addr1, addr2, ETH_ALEN) == 0;
}

static inline void ether_addr_copy(u8 *dst, const u8 *src) {
    memcpy(dst, src, ETH_ALEN);
}

static inline bool ether_addr_equal_unaligned(const u8 *addr1, const u8 *addr2) {
    return memcmp(addr1, addr2, ETH_ALEN) == 0;
}

static inline void eth_broadcast_addr(u8 *addr) {
    memset(addr, 0xff, ETH_ALEN);
}

static inline void eth_zero_addr(u8 *addr) {
    memset(addr, 0x00, ETH_ALEN);
}

static inline void eth_hw_addr_set(void *dev, const u8 *addr) {
    (void)dev; (void)addr;
}

#endif /* _LINUXKPI_ETHERDEVICE_H */
