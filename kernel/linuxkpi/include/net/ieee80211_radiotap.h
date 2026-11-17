#ifndef _LINUXKPI_NET_RADIOTAP_H
#define _LINUXKPI_NET_RADIOTAP_H
#include <linux/types.h>
struct ieee80211_radiotap_header {
    u8 it_version;
    u8 it_pad;
    __le16 it_len;
    __le32 it_present;
} __packed;
#endif
