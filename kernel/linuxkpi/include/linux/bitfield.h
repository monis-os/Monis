#ifndef _LINUXKPI_BITFIELD_H
#define _LINUXKPI_BITFIELD_H

#include <linux/types.h>
#include <linux/bits.h>
#include <asm/byteorder.h>

#define __bf_shf(x) (__builtin_ffsll(x) - 1)

#define FIELD_PREP(_mask, _val) \
    (((typeof(_mask))(_val) << __bf_shf(_mask)) & (_mask))
#define FIELD_GET(_mask, _reg) \
    ((typeof(_mask))(((_reg) & (_mask)) >> __bf_shf(_mask)))

#define le32_get_bits(_v, _f) FIELD_GET(_f, le32_to_cpu(_v))
#define le16_get_bits(_v, _f) FIELD_GET(_f, le16_to_cpu(_v))
#define le64_get_bits(_v, _f) FIELD_GET(_f, le64_to_cpu(_v))
#define le32_encode_bits(_v, _f) cpu_to_le32(FIELD_PREP(_f, _v))
#define le16_encode_bits(_v, _f) cpu_to_le16(FIELD_PREP(_f, _v))
#define le64_encode_bits(_v, _f) cpu_to_le64(FIELD_PREP(_f, _v))
#define le32p_replace_bits(_p, _v, _f) \
    (*(_p) = (*(_p) & ~cpu_to_le32(_f)) | le32_encode_bits(_v, _f))
#define le16p_replace_bits(_p, _v, _f) \
    (*(_p) = (*(_p) & ~cpu_to_le16(_f)) | le16_encode_bits(_v, _f))

#define u32_get_bits(_v, _f) FIELD_GET(_f, _v)
#define u32_encode_bits(_v, _f) FIELD_PREP(_f, _v)
#define u32_replace_bits(_v, _val, _f) (((_v) & ~(_f)) | FIELD_PREP(_f, _val))
#define u16_get_bits(_v, _f) FIELD_GET(_f, _v)
#define u16_encode_bits(_v, _f) FIELD_PREP(_f, _v)
#define u8_get_bits(_v, _f) FIELD_GET(_f, _v)
#define u8_encode_bits(_v, _f) FIELD_PREP(_f, _v)

#endif /* _LINUXKPI_BITFIELD_H */
