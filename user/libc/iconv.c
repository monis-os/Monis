/* iconv: decode the source encoding to a Unicode codepoint, then encode that
 * codepoint into the destination encoding, one character at a time. Covers
 * the encodings NetSurf's utils/utf8.c actually asks for. */
#include <iconv.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <stdint.h>
#include <errno.h>

enum charset {
    CS_UTF8, CS_UTF16LE, CS_UTF16BE, CS_UTF16,
    CS_UCS4LE, CS_UCS4BE, CS_ASCII,
    CS_8859_1, CS_8859_2, CS_8859_9, CS_8859_15,
    CS_CP1250, CS_CP1252, CS_CP1254,
};

struct iconv_desc {
    enum charset from, to;
    int translit;
    int ignore;
    /* For CS_UTF16 (unmarked "UTF-16") input: BOM-sniffed byte order, reset
     * to "unknown" when iconv() is called with a NULL inbuf. */
    int from_le_sniffed;
};

/* ---- 8-bit charset tables: byte -> codepoint, 0x00-0xFF ---- */

static const uint16_t cs_8859_2[256] = {
#define ID(n) [n]=n
    ID(0),ID(1),ID(2),ID(3),ID(4),ID(5),ID(6),ID(7),ID(8),ID(9),ID(10),ID(11),ID(12),ID(13),ID(14),ID(15),
    ID(16),ID(17),ID(18),ID(19),ID(20),ID(21),ID(22),ID(23),ID(24),ID(25),ID(26),ID(27),ID(28),ID(29),ID(30),ID(31),
    ID(32),ID(33),ID(34),ID(35),ID(36),ID(37),ID(38),ID(39),ID(40),ID(41),ID(42),ID(43),ID(44),ID(45),ID(46),ID(47),
    ID(48),ID(49),ID(50),ID(51),ID(52),ID(53),ID(54),ID(55),ID(56),ID(57),ID(58),ID(59),ID(60),ID(61),ID(62),ID(63),
    ID(64),ID(65),ID(66),ID(67),ID(68),ID(69),ID(70),ID(71),ID(72),ID(73),ID(74),ID(75),ID(76),ID(77),ID(78),ID(79),
    ID(80),ID(81),ID(82),ID(83),ID(84),ID(85),ID(86),ID(87),ID(88),ID(89),ID(90),ID(91),ID(92),ID(93),ID(94),ID(95),
    ID(96),ID(97),ID(98),ID(99),ID(100),ID(101),ID(102),ID(103),ID(104),ID(105),ID(106),ID(107),ID(108),ID(109),ID(110),ID(111),
    ID(112),ID(113),ID(114),ID(115),ID(116),ID(117),ID(118),ID(119),ID(120),ID(121),ID(122),ID(123),ID(124),ID(125),ID(126),ID(127),
    ID(128),ID(129),ID(130),ID(131),ID(132),ID(133),ID(134),ID(135),ID(136),ID(137),ID(138),ID(139),ID(140),ID(141),ID(142),ID(143),
    ID(144),ID(145),ID(146),ID(147),ID(148),ID(149),ID(150),ID(151),ID(152),ID(153),ID(154),ID(155),ID(156),ID(157),ID(158),ID(159),
#undef ID
    [0xA0]=0x00A0,[0xA1]=0x0104,[0xA2]=0x02D8,[0xA3]=0x0141,[0xA4]=0x00A4,[0xA5]=0x013D,[0xA6]=0x015A,[0xA7]=0x00A7,
    [0xA8]=0x00A8,[0xA9]=0x0160,[0xAA]=0x015E,[0xAB]=0x0164,[0xAC]=0x0179,[0xAD]=0x00AD,[0xAE]=0x017D,[0xAF]=0x017B,
    [0xB0]=0x00B0,[0xB1]=0x0105,[0xB2]=0x02DB,[0xB3]=0x0142,[0xB4]=0x00B4,[0xB5]=0x013E,[0xB6]=0x015B,[0xB7]=0x02C7,
    [0xB8]=0x00B8,[0xB9]=0x0161,[0xBA]=0x015F,[0xBB]=0x0165,[0xBC]=0x017A,[0xBD]=0x02DD,[0xBE]=0x017E,[0xBF]=0x017C,
    [0xC0]=0x0154,[0xC1]=0x00C1,[0xC2]=0x00C2,[0xC3]=0x0102,[0xC4]=0x00C4,[0xC5]=0x0139,[0xC6]=0x0106,[0xC7]=0x00C7,
    [0xC8]=0x010C,[0xC9]=0x00C9,[0xCA]=0x0118,[0xCB]=0x00CB,[0xCC]=0x011A,[0xCD]=0x00CD,[0xCE]=0x00CE,[0xCF]=0x010E,
    [0xD0]=0x0110,[0xD1]=0x0143,[0xD2]=0x0147,[0xD3]=0x00D3,[0xD4]=0x00D4,[0xD5]=0x0150,[0xD6]=0x00D6,[0xD7]=0x00D7,
    [0xD8]=0x0158,[0xD9]=0x016E,[0xDA]=0x00DA,[0xDB]=0x0170,[0xDC]=0x00DC,[0xDD]=0x00DD,[0xDE]=0x0162,[0xDF]=0x00DF,
    [0xE0]=0x0155,[0xE1]=0x00E1,[0xE2]=0x00E2,[0xE3]=0x0103,[0xE4]=0x00E4,[0xE5]=0x013A,[0xE6]=0x0107,[0xE7]=0x00E7,
    [0xE8]=0x010D,[0xE9]=0x00E9,[0xEA]=0x0119,[0xEB]=0x00EB,[0xEC]=0x011B,[0xED]=0x00ED,[0xEE]=0x00EE,[0xEF]=0x010F,
    [0xF0]=0x0111,[0xF1]=0x0144,[0xF2]=0x0148,[0xF3]=0x00F3,[0xF4]=0x00F4,[0xF5]=0x0151,[0xF6]=0x00F6,[0xF7]=0x00F7,
    [0xF8]=0x0159,[0xF9]=0x016F,[0xFA]=0x00FA,[0xFB]=0x0171,[0xFC]=0x00FC,[0xFD]=0x00FD,[0xFE]=0x0163,[0xFF]=0x02D9,
};

static const uint16_t cs_cp1250[256] = {
    [0x80]=0x20AC,[0x82]=0x201A,[0x84]=0x201E,[0x85]=0x2026,[0x86]=0x2020,[0x87]=0x2021,
    [0x89]=0x2030,[0x8A]=0x0160,[0x8B]=0x2039,[0x8C]=0x015A,[0x8D]=0x0164,[0x8E]=0x017D,[0x8F]=0x0179,
    [0x91]=0x2018,[0x92]=0x2019,[0x93]=0x201C,[0x94]=0x201D,[0x95]=0x2022,[0x96]=0x2013,[0x97]=0x2014,
    [0x99]=0x2122,[0x9A]=0x0161,[0x9B]=0x203A,[0x9C]=0x015B,[0x9D]=0x0165,[0x9E]=0x017E,[0x9F]=0x017A,
    [0xA0]=0x00A0,[0xA1]=0x02C7,[0xA2]=0x02D8,[0xA3]=0x0141,[0xA4]=0x00A4,[0xA5]=0x0104,[0xA6]=0x00A6,[0xA7]=0x00A7,
    [0xA8]=0x00A8,[0xA9]=0x00A9,[0xAA]=0x015E,[0xAB]=0x00AB,[0xAC]=0x00AC,[0xAD]=0x00AD,[0xAE]=0x00AE,[0xAF]=0x017B,
    [0xB0]=0x00B0,[0xB1]=0x00B1,[0xB2]=0x02DB,[0xB3]=0x0142,[0xB4]=0x00B4,[0xB5]=0x00B5,[0xB6]=0x00B6,[0xB7]=0x00B7,
    [0xB8]=0x00B8,[0xB9]=0x0105,[0xBA]=0x015F,[0xBB]=0x00BB,[0xBC]=0x013D,[0xBD]=0x02DD,[0xBE]=0x013E,[0xBF]=0x017C,
    [0xC0]=0x0154,[0xC1]=0x00C1,[0xC2]=0x00C2,[0xC3]=0x0102,[0xC4]=0x00C4,[0xC5]=0x0139,[0xC6]=0x0106,[0xC7]=0x00C7,
    [0xC8]=0x010C,[0xC9]=0x00C9,[0xCA]=0x0118,[0xCB]=0x00CB,[0xCC]=0x011A,[0xCD]=0x00CD,[0xCE]=0x00CE,[0xCF]=0x010E,
    [0xD0]=0x0110,[0xD1]=0x0143,[0xD2]=0x0147,[0xD3]=0x00D3,[0xD4]=0x00D4,[0xD5]=0x0150,[0xD6]=0x00D6,[0xD7]=0x00D7,
    [0xD8]=0x0158,[0xD9]=0x016E,[0xDA]=0x00DA,[0xDB]=0x0170,[0xDC]=0x00DC,[0xDD]=0x00DD,[0xDE]=0x0162,[0xDF]=0x00DF,
    [0xE0]=0x0155,[0xE1]=0x00E1,[0xE2]=0x00E2,[0xE3]=0x0103,[0xE4]=0x00E4,[0xE5]=0x013A,[0xE6]=0x0107,[0xE7]=0x00E7,
    [0xE8]=0x010D,[0xE9]=0x00E9,[0xEA]=0x0119,[0xEB]=0x00EB,[0xEC]=0x011B,[0xED]=0x00ED,[0xEE]=0x00EE,[0xEF]=0x010F,
    [0xF0]=0x0111,[0xF1]=0x0144,[0xF2]=0x0148,[0xF3]=0x00F3,[0xF4]=0x00F4,[0xF5]=0x0151,[0xF6]=0x00F6,[0xF7]=0x00F7,
    [0xF8]=0x0159,[0xF9]=0x016F,[0xFA]=0x00FA,[0xFB]=0x0171,[0xFC]=0x00FC,[0xFD]=0x00FD,[0xFE]=0x0163,[0xFF]=0x02D9,
};

static const uint16_t cs_cp1252[256] = {
    [0x80]=0x20AC,[0x82]=0x201A,[0x83]=0x0192,[0x84]=0x201E,[0x85]=0x2026,[0x86]=0x2020,[0x87]=0x2021,
    [0x88]=0x02C6,[0x89]=0x2030,[0x8A]=0x0160,[0x8B]=0x2039,[0x8C]=0x0152,[0x8E]=0x017D,
    [0x91]=0x2018,[0x92]=0x2019,[0x93]=0x201C,[0x94]=0x201D,[0x95]=0x2022,[0x96]=0x2013,[0x97]=0x2014,
    [0x98]=0x02DC,[0x99]=0x2122,[0x9A]=0x0161,[0x9B]=0x203A,[0x9C]=0x0153,[0x9E]=0x017E,[0x9F]=0x0178,
};

static const uint16_t cs_cp1254[256] = {
    [0x80]=0x20AC,[0x82]=0x201A,[0x83]=0x0192,[0x84]=0x201E,[0x85]=0x2026,[0x86]=0x2020,[0x87]=0x2021,
    [0x88]=0x02C6,[0x89]=0x2030,[0x8A]=0x0160,[0x8B]=0x2039,[0x8C]=0x0152,
    [0x91]=0x2018,[0x92]=0x2019,[0x93]=0x201C,[0x94]=0x201D,[0x95]=0x2022,[0x96]=0x2013,[0x97]=0x2014,
    [0x98]=0x02DC,[0x99]=0x2122,[0x9A]=0x0161,[0x9B]=0x203A,[0x9C]=0x0153,[0x9F]=0x0178,
    [0xD0]=0x011E,[0xDD]=0x0130,[0xDE]=0x015E,[0xF0]=0x011F,[0xFD]=0x0131,[0xFE]=0x015F,
};

/* ISO-8859-1/9/15 are identity mappings with a handful of overrides. */
static uint32_t decode_8859_1(uint8_t b)  { return b; }
static uint32_t decode_8859_9(uint8_t b)
{
    switch (b) {
    case 0xD0: return 0x011E; case 0xDD: return 0x0130; case 0xDE: return 0x015E;
    case 0xF0: return 0x011F; case 0xFD: return 0x0131; case 0xFE: return 0x015F;
    default: return b;
    }
}
static uint32_t decode_8859_15(uint8_t b)
{
    switch (b) {
    case 0xA4: return 0x20AC; case 0xA6: return 0x0160; case 0xA8: return 0x0161;
    case 0xB4: return 0x017D; case 0xB8: return 0x017E; case 0xBC: return 0x0152;
    case 0xBD: return 0x0153; case 0xBE: return 0x0178;
    default: return b;
    }
}
static uint32_t decode_cp125x(const uint16_t *tbl, uint8_t b)
{
    if (b < 0x80) return b;
    uint16_t v = tbl[b];
    return v ? v : b; /* unassigned code point: pass through */
}

/* Reverse (codepoint -> byte) search over one of the above. -1 if none. */
static int encode_8859_9(uint32_t cp)
{
    switch (cp) {
    case 0x011E: return 0xD0; case 0x0130: return 0xDD; case 0x015E: return 0xDE;
    case 0x011F: return 0xF0; case 0x0131: return 0xFD; case 0x015F: return 0xFE;
    default: return (cp <= 0xFF && cp != 0xD0 && cp != 0xDD && cp != 0xDE &&
                      cp != 0xF0 && cp != 0xFD && cp != 0xFE) ? (int)cp : -1;
    }
}
static int encode_8859_15(uint32_t cp)
{
    switch (cp) {
    case 0x20AC: return 0xA4; case 0x0160: return 0xA6; case 0x0161: return 0xA8;
    case 0x017D: return 0xB4; case 0x017E: return 0xB8; case 0x0152: return 0xBC;
    case 0x0153: return 0xBD; case 0x0178: return 0xBE;
    default:
        if (cp <= 0xFF && cp != 0xA4 && cp != 0xA6 && cp != 0xA8 && cp != 0xB4 &&
            cp != 0xB8 && cp != 0xBC && cp != 0xBD && cp != 0xBE)
            return (int)cp;
        return -1;
    }
}
static int encode_cp125x(const uint16_t *tbl, uint32_t cp)
{
    if (cp < 0x80) return (int)cp;
    for (int b = 0x80; b <= 0xFF; b++)
        if (tbl[b] == cp)
            return b;
    return -1;
}
static int encode_8859_2(uint32_t cp) { return encode_cp125x(cs_8859_2, cp); }

/* ---- name matching ---- */

static enum charset lookup_charset(const char *name, int *ok)
{
    *ok = 1;
    if (!strcasecmp(name, "UTF-8") || !strcasecmp(name, "UTF8"))
        return CS_UTF8;
    if (!strcasecmp(name, "UTF-16LE") || !strcasecmp(name, "UTF16LE"))
        return CS_UTF16LE;
    if (!strcasecmp(name, "UTF-16BE") || !strcasecmp(name, "UTF16BE"))
        return CS_UTF16BE;
    if (!strcasecmp(name, "UTF-16") || !strcasecmp(name, "UTF16"))
        return CS_UTF16;
    if (!strcasecmp(name, "UCS-4LE") || !strcasecmp(name, "UTF-32LE"))
        return CS_UCS4LE;
    if (!strcasecmp(name, "UCS-4BE") || !strcasecmp(name, "UTF-32BE"))
        return CS_UCS4BE;
    if (!strcasecmp(name, "UCS-4") || !strcasecmp(name, "UTF-32") ||
        !strcasecmp(name, "UCS4") || !strcasecmp(name, "UTF32"))
        return CS_UCS4BE;
    if (!strcasecmp(name, "US-ASCII") || !strcasecmp(name, "ASCII") || !strcasecmp(name, "ANSI_X3.4-1968"))
        return CS_ASCII;
    if (!strcasecmp(name, "ISO-8859-1") || !strcasecmp(name, "ISO8859-1") || !strcasecmp(name, "LATIN1"))
        return CS_8859_1;
    if (!strcasecmp(name, "ISO-8859-2") || !strcasecmp(name, "ISO8859-2") || !strcasecmp(name, "LATIN2"))
        return CS_8859_2;
    if (!strcasecmp(name, "ISO-8859-9") || !strcasecmp(name, "ISO8859-9") || !strcasecmp(name, "LATIN5"))
        return CS_8859_9;
    if (!strcasecmp(name, "ISO-8859-15") || !strcasecmp(name, "ISO8859-15") || !strcasecmp(name, "LATIN9"))
        return CS_8859_15;
    if (!strcasecmp(name, "WINDOWS-1250") || !strcasecmp(name, "CP1250"))
        return CS_CP1250;
    if (!strcasecmp(name, "WINDOWS-1252") || !strcasecmp(name, "CP1252"))
        return CS_CP1252;
    if (!strcasecmp(name, "WINDOWS-1254") || !strcasecmp(name, "CP1254"))
        return CS_CP1254;
    *ok = 0;
    return CS_UTF8;
}

/* ---- generic decode/encode of one codepoint ---- */

/* Decodes one codepoint from in (with inleft bytes available). On success,
 * advances in/inleft and returns 0. Returns 1 for EILSEQ, 2 for EINVAL
 * (incomplete sequence at end of input). */
static int decode_one(enum charset cs, int *le_state, const uint8_t **in, size_t *inleft, uint32_t *cp)
{
    const uint8_t *p = *in;
    size_t left = *inleft;
    if (left == 0)
        return 2;

    switch (cs) {
    case CS_UTF8: {
        uint8_t b0 = p[0];
        int extra;
        uint32_t v;
        if (b0 < 0x80) { *cp = b0; *in += 1; *inleft -= 1; return 0; }
        else if ((b0 & 0xE0) == 0xC0) { extra = 1; v = b0 & 0x1F; }
        else if ((b0 & 0xF0) == 0xE0) { extra = 2; v = b0 & 0x0F; }
        else if ((b0 & 0xF8) == 0xF0) { extra = 3; v = b0 & 0x07; }
        else return 1;
        if (left < (size_t)(extra + 1))
            return 2;
        for (int i = 1; i <= extra; i++) {
            if ((p[i] & 0xC0) != 0x80)
                return 1;
            v = (v << 6) | (p[i] & 0x3F);
        }
        *cp = v;
        *in += extra + 1;
        *inleft -= extra + 1;
        return 0;
    }
    case CS_UTF16LE: case CS_UTF16BE: case CS_UTF16: {
        int le = (cs == CS_UTF16LE);
        if (cs == CS_UTF16) {
            if (*le_state < 0) {
                /* Sniff a BOM once; default to BE per the task spec. */
                if (left >= 2 && p[0] == 0xFF && p[1] == 0xFE) {
                    *le_state = 1;
                    p += 2; left -= 2;
                } else if (left >= 2 && p[0] == 0xFE && p[1] == 0xFF) {
                    *le_state = 0;
                    p += 2; left -= 2;
                } else {
                    *le_state = 0;
                }
            }
            le = *le_state;
        }
        if (left < 2)
            return 2;
        uint16_t w0 = le ? (p[0] | (p[1] << 8)) : ((p[0] << 8) | p[1]);
        size_t consumed = (p - *in) + 2;
        if (w0 >= 0xD800 && w0 <= 0xDBFF) {
            if (left < 4)
                return 2;
            uint16_t w1 = le ? (p[2] | (p[3] << 8)) : ((p[2] << 8) | p[3]);
            if (w1 < 0xDC00 || w1 > 0xDFFF)
                return 1;
            *cp = 0x10000 + (((uint32_t)w0 - 0xD800) << 10) + (w1 - 0xDC00);
            consumed += 2;
        } else if (w0 >= 0xDC00 && w0 <= 0xDFFF) {
            return 1;
        } else {
            *cp = w0;
        }
        *in += consumed;
        *inleft -= consumed;
        return 0;
    }
    case CS_UCS4LE: case CS_UCS4BE: {
        if (left < 4) return 2;
        uint32_t v = (cs == CS_UCS4LE)
            ? (p[0] | (p[1] << 8) | (p[2] << 16) | ((uint32_t)p[3] << 24))
            : (((uint32_t)p[0] << 24) | (p[1] << 16) | (p[2] << 8) | p[3]);
        *cp = v;
        *in += 4; *inleft -= 4;
        return 0;
    }
    case CS_ASCII:
        if (p[0] >= 0x80) return 1;
        *cp = p[0]; *in += 1; *inleft -= 1; return 0;
    case CS_8859_1: *cp = decode_8859_1(p[0]); *in += 1; *inleft -= 1; return 0;
    case CS_8859_2: *cp = cs_8859_2[p[0]]; *in += 1; *inleft -= 1; return 0;
    case CS_8859_9: *cp = decode_8859_9(p[0]); *in += 1; *inleft -= 1; return 0;
    case CS_8859_15: *cp = decode_8859_15(p[0]); *in += 1; *inleft -= 1; return 0;
    case CS_CP1250: *cp = decode_cp125x(cs_cp1250, p[0]); *in += 1; *inleft -= 1; return 0;
    case CS_CP1252: *cp = decode_cp125x(cs_cp1252, p[0]); *in += 1; *inleft -= 1; return 0;
    case CS_CP1254: *cp = decode_cp125x(cs_cp1254, p[0]); *in += 1; *inleft -= 1; return 0;
    }
    return 1;
}

/* Encodes one codepoint into out (with outleft bytes available). Returns
 * 0 on success (advances out/outleft), 1 for EILSEQ (unrepresentable),
 * 3 for E2BIG (not enough room). */
static int encode_one(enum charset cs, uint8_t **out, size_t *outleft, uint32_t cp)
{
    uint8_t *o = *out;
    switch (cs) {
    case CS_UTF8: {
        uint8_t buf[4]; int n;
        if (cp < 0x80) { buf[0] = (uint8_t)cp; n = 1; }
        else if (cp < 0x800) { buf[0] = 0xC0 | (cp >> 6); buf[1] = 0x80 | (cp & 0x3F); n = 2; }
        else if (cp < 0x10000) {
            buf[0] = 0xE0 | (cp >> 12); buf[1] = 0x80 | ((cp >> 6) & 0x3F);
            buf[2] = 0x80 | (cp & 0x3F); n = 3;
        } else {
            buf[0] = 0xF0 | (cp >> 18); buf[1] = 0x80 | ((cp >> 12) & 0x3F);
            buf[2] = 0x80 | ((cp >> 6) & 0x3F); buf[3] = 0x80 | (cp & 0x3F); n = 4;
        }
        if (*outleft < (size_t)n) return 3;
        memcpy(o, buf, n); *out += n; *outleft -= n; return 0;
    }
    case CS_UTF16LE: case CS_UTF16BE: case CS_UTF16: {
        int le = (cs == CS_UTF16LE); /* "UTF-16" output is BE per the task spec */
        if (cp < 0x10000) {
            if (*outleft < 2) return 3;
            if (le) { o[0] = cp & 0xFF; o[1] = (cp >> 8) & 0xFF; }
            else    { o[0] = (cp >> 8) & 0xFF; o[1] = cp & 0xFF; }
            *out += 2; *outleft -= 2; return 0;
        } else {
            if (*outleft < 4) return 3;
            uint32_t v = cp - 0x10000;
            uint16_t hi = 0xD800 + (v >> 10), lo = 0xDC00 + (v & 0x3FF);
            if (le) { o[0]=hi&0xFF; o[1]=hi>>8; o[2]=lo&0xFF; o[3]=lo>>8; }
            else    { o[0]=hi>>8; o[1]=hi&0xFF; o[2]=lo>>8; o[3]=lo&0xFF; }
            *out += 4; *outleft -= 4; return 0;
        }
    }
    case CS_UCS4LE: case CS_UCS4BE: {
        if (*outleft < 4) return 3;
        if (cs == CS_UCS4LE) { o[0]=cp&0xFF; o[1]=(cp>>8)&0xFF; o[2]=(cp>>16)&0xFF; o[3]=(cp>>24)&0xFF; }
        else { o[0]=(cp>>24)&0xFF; o[1]=(cp>>16)&0xFF; o[2]=(cp>>8)&0xFF; o[3]=cp&0xFF; }
        *out += 4; *outleft -= 4; return 0;
    }
    case CS_ASCII:
        if (cp >= 0x80) return 1;
        if (*outleft < 1) return 3;
        *o = (uint8_t)cp; *out += 1; *outleft -= 1; return 0;
    case CS_8859_1:
        if (cp > 0xFF) return 1;
        if (*outleft < 1) return 3;
        *o = (uint8_t)cp; *out += 1; *outleft -= 1; return 0;
    case CS_8859_2: case CS_CP1250: case CS_CP1252: case CS_CP1254: case CS_8859_9: case CS_8859_15: {
        int b;
        if (cs == CS_8859_2) b = encode_8859_2(cp);
        else if (cs == CS_CP1250) b = encode_cp125x(cs_cp1250, cp);
        else if (cs == CS_CP1252) b = encode_cp125x(cs_cp1252, cp);
        else if (cs == CS_CP1254) b = encode_cp125x(cs_cp1254, cp);
        else if (cs == CS_8859_9) b = encode_8859_9(cp);
        else b = encode_8859_15(cp);
        if (b < 0) return 1;
        if (*outleft < 1) return 3;
        *o = (uint8_t)b; *out += 1; *outleft -= 1; return 0;
    }
    }
    return 1;
}

iconv_t iconv_open(const char *tocode, const char *fromcode)
{
    if (!tocode || !fromcode) {
        errno = EINVAL;
        return ICONV_ERR;
    }

    char to_name[64];
    strncpy(to_name, tocode, sizeof(to_name) - 1);
    to_name[sizeof(to_name) - 1] = 0;

    int translit = 0, ignore = 0;
    char *suf;
    while ((suf = strstr(to_name, "//")) != NULL) {
        if (!strcasecmp(suf, "//TRANSLIT")) translit = 1;
        else if (!strcasecmp(suf, "//IGNORE")) ignore = 1;
        else if (!strcasecmp(suf, "//TRANSLIT//IGNORE") || !strcasecmp(suf, "//IGNORE//TRANSLIT")) {
            translit = 1; ignore = 1;
        }
        *suf = 0;
    }

    int ok1, ok2;
    enum charset from = lookup_charset(fromcode, &ok1);
    enum charset to = lookup_charset(to_name, &ok2);
    if (!ok1 || !ok2) {
        errno = EINVAL;
        return ICONV_ERR;
    }

    struct iconv_desc *d = malloc(sizeof *d);
    if (!d) {
        errno = ENOMEM;
        return ICONV_ERR;
    }
    d->from = from;
    d->to = to;
    d->translit = translit;
    d->ignore = ignore;
    d->from_le_sniffed = -1;
    return (iconv_t)d;
}

size_t iconv(iconv_t cd, char **inbuf, size_t *inbytesleft, char **outbuf, size_t *outbytesleft)
{
    struct iconv_desc *d = (struct iconv_desc *)cd;
    if (!d) {
        errno = EBADF;
        return (size_t)-1;
    }

    if (!inbuf || !*inbuf) {
        /* Reset shift state (this shim's only stateful bit is UTF-16 BOM
         * sniffing for the unmarked "UTF-16" name). */
        d->from_le_sniffed = -1;
        return 0;
    }

    size_t converted = 0;
    const uint8_t *in = (const uint8_t *)*inbuf;
    uint8_t *out = (uint8_t *)*outbuf;
    size_t inleft = *inbytesleft, outleft = *outbytesleft;

    while (inleft > 0) {
        uint32_t cp;
        int r = decode_one(d->from, &d->from_le_sniffed, &in, &inleft, &cp);
        if (r == 2) { errno = EINVAL; goto done; }
        if (r == 1) {
            if (d->ignore) { in++; inleft--; continue; }
            errno = EILSEQ;
            goto done;
        }

        int er = encode_one(d->to, &out, &outleft, cp);
        if (er == 3) { errno = E2BIG; goto done; }
        if (er == 1) {
            if (d->translit) {
                er = encode_one(d->to, &out, &outleft, '?');
                if (er == 3) { errno = E2BIG; goto done; }
            } else if (d->ignore) {
                /* drop it */
            } else {
                errno = EILSEQ;
                goto done;
            }
        }
        converted++;
    }

    *inbuf = (char *)in;
    *inbytesleft = inleft;
    *outbuf = (char *)out;
    *outbytesleft = outleft;
    return converted;

done:
    *inbuf = (char *)in;
    *inbytesleft = inleft;
    *outbuf = (char *)out;
    *outbytesleft = outleft;
    return (size_t)-1;
}

int iconv_close(iconv_t cd)
{
    if (!cd) {
        errno = EBADF;
        return -1;
    }
    free(cd);
    return 0;
}
