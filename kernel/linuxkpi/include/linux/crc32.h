#ifndef _LINUXKPI_CRC32_H
#define _LINUXKPI_CRC32_H
#include <linux/types.h>
static inline u32 crc32_le(u32 crc, unsigned char const *p, size_t len) {
    while (len--) {
        crc ^= *p++;
        for (int i = 0; i < 8; i++)
            crc = (crc >> 1) ^ ((crc & 1) ? 0xedb88320u : 0);
    }
    return crc;
}
#define ether_crc(length, data) crc32_le(~0U, data, length)
#endif
