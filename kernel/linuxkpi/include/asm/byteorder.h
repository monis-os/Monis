#ifndef _LINUXKPI_ASM_BYTEORDER_H
#define _LINUXKPI_ASM_BYTEORDER_H

#include <linux/types.h>

#ifndef __LITTLE_ENDIAN
#define __LITTLE_ENDIAN 1234
#endif
#ifndef __LITTLE_ENDIAN_BITFIELD
#define __LITTLE_ENDIAN_BITFIELD
#endif

static inline u16 __swab16(u16 x) { return __builtin_bswap16(x); }
static inline u32 __swab32(u32 x) { return __builtin_bswap32(x); }
static inline u64 __swab64(u64 x) { return __builtin_bswap64(x); }

#define swab16 __swab16
#define swab32 __swab32
#define swab64 __swab64

#define cpu_to_le16(x) ((__le16)(u16)(x))
#define cpu_to_le32(x) ((__le32)(u32)(x))
#define cpu_to_le64(x) ((__le64)(u64)(x))
#define le16_to_cpu(x) ((u16)(__le16)(x))
#define le32_to_cpu(x) ((u32)(__le32)(x))
#define le64_to_cpu(x) ((u64)(__le64)(x))

#define cpu_to_be16(x) ((__be16)__builtin_bswap16((u16)(x)))
#define cpu_to_be32(x) ((__be32)__builtin_bswap32((u32)(x)))
#define cpu_to_be64(x) ((__be64)__builtin_bswap64((u64)(x)))
#define be16_to_cpu(x) ((u16)__builtin_bswap16((u16)(__be16)(x)))
#define be32_to_cpu(x) ((u32)__builtin_bswap32((u32)(__be32)(x)))
#define be64_to_cpu(x) ((u64)__builtin_bswap64((u64)(__be64)(x)))

#define __cpu_to_le16(x) ((__le16)(u16)(x))
#define __cpu_to_le32(x) ((__le32)(u32)(x))
#define __cpu_to_le64(x) ((__le64)(u64)(x))
#define __le16_to_cpu(x) ((u16)(__le16)(x))
#define __le32_to_cpu(x) ((u32)(__le32)(x))
#define __le64_to_cpu(x) ((u64)(__le64)(x))
#define __le16_to_cpup(p) ((u16)*(const __le16 *)(p))
#define __le32_to_cpup(p) ((u32)*(const __le32 *)(p))
#define __le64_to_cpup(p) ((u64)*(const __le64 *)(p))
#define __be16_to_cpup(p) __builtin_bswap16(*(const u16 *)(p))
#define __be32_to_cpup(p) __builtin_bswap32(*(const u32 *)(p))
#define __be64_to_cpup(p) __builtin_bswap64(*(const u64 *)(p))

#define __cpu_to_be16(x) ((__be16)__builtin_bswap16((u16)(x)))
#define __cpu_to_be32(x) ((__be32)__builtin_bswap32((u32)(x)))
#define __cpu_to_be64(x) ((__be64)__builtin_bswap64((u64)(x)))
#define __be16_to_cpu(x) ((u16)__builtin_bswap16((__be16)(x)))
#define __be32_to_cpu(x) ((u32)__builtin_bswap32((__be32)(x)))
#define __be64_to_cpu(x) ((u64)__builtin_bswap64((__be64)(x)))

#define cpu_to_le16p(p) (*(p))
#define cpu_to_le32p(p) (*(p))
#define cpu_to_le64p(p) (*(p))
#define le16_to_cpup(p) (*(p))
#define le32_to_cpup(p) (*(p))
#define le64_to_cpup(p) (*(p))
#define be16_to_cpup(p) be16_to_cpu(*(p))
#define be32_to_cpup(p) be32_to_cpu(*(p))
#define be64_to_cpup(p) be64_to_cpu(*(p))

#define le16_add_cpu(v, a) (*(v) = cpu_to_le16(le16_to_cpu(*(v)) + (a)))
#define le32_add_cpu(v, a) (*(v) = cpu_to_le32(le32_to_cpu(*(v)) + (a)))
#define le64_add_cpu(v, a) (*(v) = cpu_to_le64(le64_to_cpu(*(v)) + (a)))

#define htons(x) cpu_to_be16(x)
#define ntohs(x) be16_to_cpu(x)
#define htonl(x) cpu_to_be32(x)
#define ntohl(x) be32_to_cpu(x)

#endif /* _LINUXKPI_ASM_BYTEORDER_H */
