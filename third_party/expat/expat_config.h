/* Monis: hand-written expat_config.h (no configure step). See
 * third_party/expat/README for provenance. This selects the minimal set of
 * expat features needed by libdom's expat XML binding on Monis's
 * freestanding libc:
 *  - XML_POOR_ENTROPY: Monis's libc has no arc4random/getrandom/getentropy
 *    and no /dev/urandom device, so expat's hash-flood-resistance seeding
 *    falls back to a weak (rand()-based) source. Acceptable here: Monis
 *    only parses local/trusted SVG content, not untrusted network XML at
 *    scale.
 *  - XML_GE=1: general entity support must be defined either way (expat
 *    errors out if left undefined); this is the common default.
 *  - XML_DTD is deliberately left UNDEFINED: this disables parameter
 *    entities and external DTD subset processing entirely, which is the
 *    simplest way to guarantee external entities are never fetched/parsed
 *    (no XXE-style DTD expansion), matching WP-169's "no DTD external
 *    entities" requirement.
 *  - XML_CONTEXT_BYTES 1024: standard default, keeps a byte window of
 *    already-parsed input around for error context.
 *  - BYTEORDER: derived from the compiler's __BYTE_ORDER__ rather than a
 *    configure probe.
 */
#ifndef MONIS_EXPAT_CONFIG_H
#define MONIS_EXPAT_CONFIG_H

#define XML_POOR_ENTROPY 1
#define XML_GE 1
#define XML_CONTEXT_BYTES 1024
/* XML_NS: left to expat's own header default (defined to 1 when not
 * XML_UNICODE) -- namespace support is required by libdom's binding. */

#if defined(__BYTE_ORDER__) && defined(__ORDER_LITTLE_ENDIAN__) && \
    __BYTE_ORDER__ == __ORDER_LITTLE_ENDIAN__
#define BYTEORDER 1234
#elif defined(__BYTE_ORDER__) && defined(__ORDER_BIG_ENDIAN__) && \
    __BYTE_ORDER__ == __ORDER_BIG_ENDIAN__
#define BYTEORDER 4321
#else
#error "Cannot determine byte order from __BYTE_ORDER__; Monis targets x86_64 (little-endian) only"
#endif

/* Standard headers expat's lib/*.c use are all present in Monis's libc
 * (user/libc/include/{string,stdlib,limits,stdint}.h). No HAVE_* probing
 * needed since these are unconditionally #include'd by xmlparse.c/
 * xmltok.c, not gated behind HAVE_STRING_H-style macros in this version. */

#endif /* MONIS_EXPAT_CONFIG_H */
