/* AES-128-GCM: FIPS 197 AES-128 block cipher + SP 800-38D GCM mode.
 * 96-bit IVs only. In-place operation (ct == pt) is supported. */
#include <crypto.h>
#include <stdint.h>
#include <stddef.h>
#include <string.h>

/* ---------------- AES-128 ---------------- */

static const uint8_t sbox[256] = {
    0x63,0x7c,0x77,0x7b,0xf2,0x6b,0x6f,0xc5,0x30,0x01,0x67,0x2b,0xfe,0xd7,0xab,0x76,
    0xca,0x82,0xc9,0x7d,0xfa,0x59,0x47,0xf0,0xad,0xd4,0xa2,0xaf,0x9c,0xa4,0x72,0xc0,
    0xb7,0xfd,0x93,0x26,0x36,0x3f,0xf7,0xcc,0x34,0xa5,0xe5,0xf1,0x71,0xd8,0x31,0x15,
    0x04,0xc7,0x23,0xc3,0x18,0x96,0x05,0x9a,0x07,0x12,0x80,0xe2,0xeb,0x27,0xb2,0x75,
    0x09,0x83,0x2c,0x1a,0x1b,0x6e,0x5a,0xa0,0x52,0x3b,0xd6,0xb3,0x29,0xe3,0x2f,0x84,
    0x53,0xd1,0x00,0xed,0x20,0xfc,0xb1,0x5b,0x6a,0xcb,0xbe,0x39,0x4a,0x4c,0x58,0xcf,
    0xd0,0xef,0xaa,0xfb,0x43,0x4d,0x33,0x85,0x45,0xf9,0x02,0x7f,0x50,0x3c,0x9f,0xa8,
    0x51,0xa3,0x40,0x8f,0x92,0x9d,0x38,0xf5,0xbc,0xb6,0xda,0x21,0x10,0xff,0xf3,0xd2,
    0xcd,0x0c,0x13,0xec,0x5f,0x97,0x44,0x17,0xc4,0xa7,0x7e,0x3d,0x64,0x5d,0x19,0x73,
    0x60,0x81,0x4f,0xdc,0x22,0x2a,0x90,0x88,0x46,0xee,0xb8,0x14,0xde,0x5e,0x0b,0xdb,
    0xe0,0x32,0x3a,0x0a,0x49,0x06,0x24,0x5c,0xc2,0xd3,0xac,0x62,0x91,0x95,0xe4,0x79,
    0xe7,0xc8,0x37,0x6d,0x8d,0xd5,0x4e,0xa9,0x6c,0x56,0xf4,0xea,0x65,0x7a,0xae,0x08,
    0xba,0x78,0x25,0x2e,0x1c,0xa6,0xb4,0xc6,0xe8,0xdd,0x74,0x1f,0x4b,0xbd,0x8b,0x8a,
    0x70,0x3e,0xb5,0x66,0x48,0x03,0xf6,0x0e,0x61,0x35,0x57,0xb9,0x86,0xc1,0x1d,0x9e,
    0xe1,0xf8,0x98,0x11,0x69,0xd9,0x8e,0x94,0x9b,0x1e,0x87,0xe9,0xce,0x55,0x28,0xdf,
    0x8c,0xa1,0x89,0x0d,0xbf,0xe6,0x42,0x68,0x41,0x99,0x2d,0x0f,0xb0,0x54,0xbb,0x16
};

static const uint8_t inv_sbox[256] = {
    0x52,0x09,0x6a,0xd5,0x30,0x36,0xa5,0x38,0xbf,0x40,0xa3,0x9e,0x81,0xf3,0xd7,0xfb,
    0x7c,0xe3,0x39,0x82,0x9b,0x2f,0xff,0x87,0x34,0x8e,0x43,0x44,0xc4,0xde,0xe9,0xcb,
    0x54,0x7b,0x94,0x32,0xa6,0xc2,0x23,0x3d,0xee,0x4c,0x95,0x0b,0x42,0xfa,0xc3,0x4e,
    0x08,0x2e,0xa1,0x66,0x28,0xd9,0x24,0xb2,0x76,0x5b,0xa2,0x49,0x6d,0x8b,0xd1,0x25,
    0x72,0xf8,0xf6,0x64,0x86,0x68,0x98,0x16,0xd4,0xa4,0x5c,0xcc,0x5d,0x65,0xb6,0x92,
    0x6c,0x70,0x48,0x50,0xfd,0xed,0xb9,0xda,0x5e,0x15,0x46,0x57,0xa7,0x8d,0x9d,0x84,
    0x90,0xd8,0xab,0x00,0x8c,0xbc,0xd3,0x0a,0xf7,0xe4,0x58,0x05,0xb8,0xb3,0x45,0x06,
    0xd0,0x2c,0x1e,0x8f,0xca,0x3f,0x0f,0x02,0xc1,0xaf,0xbd,0x03,0x01,0x13,0x8a,0x6b,
    0x3a,0x91,0x11,0x41,0x4f,0x67,0xdc,0xea,0x97,0xf2,0xcf,0xce,0xf0,0xb4,0xe6,0x73,
    0x96,0xac,0x74,0x22,0xe7,0xad,0x35,0x85,0xe2,0xf9,0x37,0xe8,0x1c,0x75,0xdf,0x6e,
    0x47,0xf1,0x1a,0x71,0x1d,0x29,0xc5,0x89,0x6f,0xb7,0x62,0x0e,0xaa,0x18,0xbe,0x1b,
    0xfc,0x56,0x3e,0x4b,0xc6,0xd2,0x79,0x20,0x9a,0xdb,0xc0,0xfe,0x78,0xcd,0x5a,0xf4,
    0x1f,0xdd,0xa8,0x33,0x88,0x07,0xc7,0x31,0xb1,0x12,0x10,0x59,0x27,0x80,0xec,0x5f,
    0x60,0x51,0x7f,0xa9,0x19,0xb5,0x4a,0x0d,0x2d,0xe5,0x7a,0x9f,0x93,0xc9,0x9c,0xef,
    0xa0,0xe0,0x3b,0x4d,0xae,0x2a,0xf5,0xb0,0xc8,0xeb,0xbb,0x3c,0x83,0x53,0x99,0x61,
    0x17,0x2b,0x04,0x7e,0xba,0x77,0xd6,0x26,0xe1,0x69,0x14,0x63,0x55,0x21,0x0c,0x7d
};

static const uint8_t rcon[10] = {0x01,0x02,0x04,0x08,0x10,0x20,0x40,0x80,0x1b,0x36};

/* GF(2^8) multiply, used only in InvMixColumns and key-schedule-free path. */
static uint8_t gmul(uint8_t a, uint8_t b)
{
    uint8_t p = 0;
    for (int i = 0; i < 8; i++) {
        if (b & 1)
            p ^= a;
        uint8_t hi = (uint8_t)(a & 0x80);
        a = (uint8_t)(a << 1);
        if (hi)
            a ^= 0x1b;
        b >>= 1;
    }
    return p;
}

/* Expand a 16-byte key into 44 32-bit round-key words. */
static void aes128_key_expand(uint32_t rk[44], const uint8_t key[16])
{
    for (int i = 0; i < 4; i++)
        rk[i] = ((uint32_t)key[4*i] << 24) | ((uint32_t)key[4*i+1] << 16) |
                ((uint32_t)key[4*i+2] << 8) | (uint32_t)key[4*i+3];

    for (int i = 4; i < 44; i++) {
        uint32_t t = rk[i-1];
        if (i % 4 == 0) {
            /* RotWord + SubWord + Rcon */
            t = (t << 8) | (t >> 24);
            uint8_t b0 = sbox[(t >> 24) & 0xff];
            uint8_t b1 = sbox[(t >> 16) & 0xff];
            uint8_t b2 = sbox[(t >> 8) & 0xff];
            uint8_t b3 = sbox[t & 0xff];
            t = ((uint32_t)b0 << 24) | ((uint32_t)b1 << 16) | ((uint32_t)b2 << 8) | b3;
            t ^= (uint32_t)rcon[i/4 - 1] << 24;
        }
        rk[i] = rk[i-4] ^ t;
    }
}

static void add_round_key(uint8_t s[16], const uint32_t rk[4])
{
    for (int c = 0; c < 4; c++) {
        s[4*c]   ^= (uint8_t)(rk[c] >> 24);
        s[4*c+1] ^= (uint8_t)(rk[c] >> 16);
        s[4*c+2] ^= (uint8_t)(rk[c] >> 8);
        s[4*c+3] ^= (uint8_t)(rk[c]);
    }
}

static void sub_bytes(uint8_t s[16])
{
    for (int i = 0; i < 16; i++)
        s[i] = sbox[s[i]];
}

static void inv_sub_bytes(uint8_t s[16])
{
    for (int i = 0; i < 16; i++)
        s[i] = inv_sbox[s[i]];
}

/* State is column-major: s[4*c + r] = byte at row r, column c. */
static void shift_rows(uint8_t s[16])
{
    uint8_t t;
    /* row 1: shift left by 1 */
    t = s[1]; s[1] = s[5]; s[5] = s[9]; s[9] = s[13]; s[13] = t;
    /* row 2: shift left by 2 */
    t = s[2]; s[2] = s[10]; s[10] = t;
    t = s[6]; s[6] = s[14]; s[14] = t;
    /* row 3: shift left by 3 (= right by 1) */
    t = s[15]; s[15] = s[11]; s[11] = s[7]; s[7] = s[3]; s[3] = t;
}

static void inv_shift_rows(uint8_t s[16])
{
    uint8_t t;
    /* row 1: shift right by 1 */
    t = s[13]; s[13] = s[9]; s[9] = s[5]; s[5] = s[1]; s[1] = t;
    /* row 2: shift right by 2 */
    t = s[2]; s[2] = s[10]; s[10] = t;
    t = s[6]; s[6] = s[14]; s[14] = t;
    /* row 3: shift right by 3 (= left by 1) */
    t = s[3]; s[3] = s[7]; s[7] = s[11]; s[11] = s[15]; s[15] = t;
}

static void mix_columns(uint8_t s[16])
{
    for (int c = 0; c < 4; c++) {
        uint8_t *p = &s[4*c];
        uint8_t a0 = p[0], a1 = p[1], a2 = p[2], a3 = p[3];
        p[0] = (uint8_t)(gmul(a0,2) ^ gmul(a1,3) ^ a2 ^ a3);
        p[1] = (uint8_t)(a0 ^ gmul(a1,2) ^ gmul(a2,3) ^ a3);
        p[2] = (uint8_t)(a0 ^ a1 ^ gmul(a2,2) ^ gmul(a3,3));
        p[3] = (uint8_t)(gmul(a0,3) ^ a1 ^ a2 ^ gmul(a3,2));
    }
}

static void inv_mix_columns(uint8_t s[16])
{
    for (int c = 0; c < 4; c++) {
        uint8_t *p = &s[4*c];
        uint8_t a0 = p[0], a1 = p[1], a2 = p[2], a3 = p[3];
        p[0] = (uint8_t)(gmul(a0,14) ^ gmul(a1,11) ^ gmul(a2,13) ^ gmul(a3,9));
        p[1] = (uint8_t)(gmul(a0,9) ^ gmul(a1,14) ^ gmul(a2,11) ^ gmul(a3,13));
        p[2] = (uint8_t)(gmul(a0,13) ^ gmul(a1,9) ^ gmul(a2,14) ^ gmul(a3,11));
        p[3] = (uint8_t)(gmul(a0,11) ^ gmul(a1,13) ^ gmul(a2,9) ^ gmul(a3,14));
    }
}

/* Encrypt a single 16-byte block. State bytes are loaded column-major
 * (in[4*c+r]), matching the FIPS 197 convention. */
static void aes128_encrypt_block(const uint32_t rk[44], const uint8_t in[16], uint8_t out[16])
{
    uint8_t s[16];
    memcpy(s, in, 16);

    add_round_key(s, &rk[0]);
    for (int round = 1; round <= 9; round++) {
        sub_bytes(s);
        shift_rows(s);
        mix_columns(s);
        add_round_key(s, &rk[4*round]);
    }
    sub_bytes(s);
    shift_rows(s);
    add_round_key(s, &rk[40]);

    memcpy(out, s, 16);
}

#ifdef CRYPTO_TEST
/* Exposed for host testing against FIPS 197 Appendix C.1 vectors. */
void aes128_encrypt_block_test(const uint8_t key[16], const uint8_t in[16], uint8_t out[16])
{
    uint32_t rk[44];
    aes128_key_expand(rk, key);
    aes128_encrypt_block(rk, in, out);
}
#endif
/* Silence "defined but not used" when CRYPTO_TEST is not built -- the plain
 * byte-oriented block function is kept only as the CRYPTO_TEST reference
 * entry point; the hot path below uses the T-table version instead. */
#ifdef CRYPTO_TEST
static void (*const aes128_encrypt_block_ref)(const uint32_t*, const uint8_t*, uint8_t*) = aes128_encrypt_block;
#endif

/* ---------------- AES-128, 32-bit T-table implementation ----------------
 * Four 256-entry uint32_t tables (T0 is computed straight from the S-box;
 * T1..T3 are byte-rotations of T0) fold SubBytes+ShiftRows+MixColumns into
 * a handful of table lookups and XORs per round. The tables depend only on
 * the fixed S-box/MDS matrix (not on the key), so they are rebuilt once per
 * aes128_gcm_seal/open call on the stack (~4 KiB) rather than cached in the
 * context, per the fixed ctx layout in crypto.h. The last round still uses
 * the plain S-box (no MixColumns), matching FIPS 197.
 *
 * NOTE: table-lookup timing depends on the input byte values, so this is
 * not constant-time against a cache-timing attacker. Acceptable for this
 * hobby OS (see also the GHASH tables below); the tag comparison before
 * decryption remains constant-time. */
typedef struct {
    uint32_t t0[256], t1[256], t2[256], t3[256];
} aes_tt_t;

static uint32_t load32be(const uint8_t *p)
{
    return ((uint32_t)p[0] << 24) | ((uint32_t)p[1] << 16) |
           ((uint32_t)p[2] << 8) | (uint32_t)p[3];
}

static void store32be(uint8_t *p, uint32_t v)
{
    p[0] = (uint8_t)(v >> 24);
    p[1] = (uint8_t)(v >> 16);
    p[2] = (uint8_t)(v >> 8);
    p[3] = (uint8_t)v;
}

static uint32_t rotr32(uint32_t v, int n)
{
    return (v >> n) | (v << (32 - n));
}

static void aes_build_tables(aes_tt_t *tt)
{
    for (int x = 0; x < 256; x++) {
        uint8_t sx = sbox[x];
        uint32_t t0 = ((uint32_t)gmul(sx, 2) << 24) | ((uint32_t)sx << 16) |
                      ((uint32_t)sx << 8) | (uint32_t)gmul(sx, 3);
        tt->t0[x] = t0;
        tt->t1[x] = rotr32(t0, 8);
        tt->t2[x] = rotr32(t0, 16);
        tt->t3[x] = rotr32(t0, 24);
    }
}

/* Encrypt a single 16-byte block using the T-tables built above. */
static void aes128_encrypt_block_fast(const uint32_t rk[44], const aes_tt_t *tt,
                                      const uint8_t in[16], uint8_t out[16])
{
    uint32_t s0 = load32be(in) ^ rk[0];
    uint32_t s1 = load32be(in + 4) ^ rk[1];
    uint32_t s2 = load32be(in + 8) ^ rk[2];
    uint32_t s3 = load32be(in + 12) ^ rk[3];

    for (int round = 1; round <= 9; round++) {
        uint32_t t0 = tt->t0[(s0 >> 24) & 0xff] ^ tt->t1[(s1 >> 16) & 0xff] ^
                      tt->t2[(s2 >> 8) & 0xff] ^ tt->t3[s3 & 0xff] ^ rk[4*round + 0];
        uint32_t t1 = tt->t0[(s1 >> 24) & 0xff] ^ tt->t1[(s2 >> 16) & 0xff] ^
                      tt->t2[(s3 >> 8) & 0xff] ^ tt->t3[s0 & 0xff] ^ rk[4*round + 1];
        uint32_t t2 = tt->t0[(s2 >> 24) & 0xff] ^ tt->t1[(s3 >> 16) & 0xff] ^
                      tt->t2[(s0 >> 8) & 0xff] ^ tt->t3[s1 & 0xff] ^ rk[4*round + 2];
        uint32_t t3 = tt->t0[(s3 >> 24) & 0xff] ^ tt->t1[(s0 >> 16) & 0xff] ^
                      tt->t2[(s1 >> 8) & 0xff] ^ tt->t3[s2 & 0xff] ^ rk[4*round + 3];
        s0 = t0; s1 = t1; s2 = t2; s3 = t3;
    }

    uint32_t f0 = ((uint32_t)sbox[(s0 >> 24) & 0xff] << 24) | ((uint32_t)sbox[(s1 >> 16) & 0xff] << 16) |
                  ((uint32_t)sbox[(s2 >> 8) & 0xff] << 8) | (uint32_t)sbox[s3 & 0xff];
    uint32_t f1 = ((uint32_t)sbox[(s1 >> 24) & 0xff] << 24) | ((uint32_t)sbox[(s2 >> 16) & 0xff] << 16) |
                  ((uint32_t)sbox[(s3 >> 8) & 0xff] << 8) | (uint32_t)sbox[s0 & 0xff];
    uint32_t f2 = ((uint32_t)sbox[(s2 >> 24) & 0xff] << 24) | ((uint32_t)sbox[(s3 >> 16) & 0xff] << 16) |
                  ((uint32_t)sbox[(s0 >> 8) & 0xff] << 8) | (uint32_t)sbox[s1 & 0xff];
    uint32_t f3 = ((uint32_t)sbox[(s3 >> 24) & 0xff] << 24) | ((uint32_t)sbox[(s0 >> 16) & 0xff] << 16) |
                  ((uint32_t)sbox[(s1 >> 8) & 0xff] << 8) | (uint32_t)sbox[s2 & 0xff];

    store32be(out, f0 ^ rk[40]);
    store32be(out + 4, f1 ^ rk[41]);
    store32be(out + 8, f2 ^ rk[42]);
    store32be(out + 12, f3 ^ rk[43]);
}

/* (unused decrypt path retained for completeness / potential future use) */
static void aes128_decrypt_block(const uint32_t rk[44], const uint8_t in[16], uint8_t out[16])
{
    uint8_t s[16];
    memcpy(s, in, 16);

    add_round_key(s, &rk[40]);
    for (int round = 9; round >= 1; round--) {
        inv_shift_rows(s);
        inv_sub_bytes(s);
        add_round_key(s, &rk[4*round]);
        inv_mix_columns(s);
    }
    inv_shift_rows(s);
    inv_sub_bytes(s);
    add_round_key(s, &rk[0]);

    memcpy(out, s, 16);
}
/* Silence "defined but not used" -- kept for API symmetry / future use. */
#ifdef CRYPTO_TEST
static void (*const aes128_decrypt_block_ref)(const uint32_t*, const uint8_t*, uint8_t*) = aes128_decrypt_block;
#endif

/* ---------------- GHASH (Shoup 4-bit table GF(2^128) multiply) ----------
 * Per SP 800-38D: bit 0 of byte 0 is the most significant bit of the
 * polynomial (x^0 coefficient is the MSB), reduction modulus
 * x^128+x^7+x^2+x+1 (top byte constant 0xe1).
 *
 * t[v] (v = 0..15) holds the 128-bit product of the 4-bit value v (placed
 * as the next un-consumed nibble of the multiplier, matching the original
 * bitwise algorithm's MSB-first bit order) with H. r[k] holds the fixup
 * applied when shifting the running product right by 4 bits and nibble k
 * is shifted out the bottom, i.e. it folds four single-bit reductions into
 * one table lookup. Both tables depend only on H, so -- as with the AES
 * T-tables above -- they are rebuilt once per seal/open call on the stack
 * (16*16 + 16*16 = 512 bytes) rather than cached in the fixed ctx layout.
 * Table-index timing depends on plaintext/H byte values; acceptable for
 * this hobby OS (see the AES T-table note above). */
/* A 128-bit value as two 64-bit halves (hi = bytes 0..7, lo = bytes 8..15,
 * each loaded big-endian) so the hot loop below works in 64-bit words
 * instead of 16-byte-at-a-time loops. */
typedef struct { uint64_t hi, lo; } u128;

typedef struct {
    u128 t[16];   /* t[v] = nibble value v (MSB-first weighting) times H */
    u128 r[16];   /* r[k] = reduction fixup for a nibble-shift dropping nibble k */
} ghash_tbl_t;

static uint64_t load64be(const uint8_t *p)
{
    return ((uint64_t)p[0] << 56) | ((uint64_t)p[1] << 48) | ((uint64_t)p[2] << 40) |
           ((uint64_t)p[3] << 32) | ((uint64_t)p[4] << 24) | ((uint64_t)p[5] << 16) |
           ((uint64_t)p[6] << 8) | (uint64_t)p[7];
}

static void store64be(uint8_t *p, uint64_t v)
{
    for (int i = 0; i < 8; i++)
        p[i] = (uint8_t)(v >> (56 - 8*i));
}

static u128 u128_load(const uint8_t b[16])
{
    u128 v; v.hi = load64be(b); v.lo = load64be(b + 8); return v;
}

static void u128_store(uint8_t b[16], u128 v)
{
    store64be(b, v.hi); store64be(b + 8, v.lo);
}

static u128 u128_xor(u128 a, u128 b) { u128 r; r.hi = a.hi ^ b.hi; r.lo = a.lo ^ b.lo; return r; }

/* Single-bit GCM right-shift-with-reduction, used only to build the tables. */
static u128 gf128_shift1(u128 v)
{
    uint64_t lsb = v.lo & 1;
    v.lo = (v.lo >> 1) | (v.hi << 63);
    v.hi = v.hi >> 1;
    if (lsb)
        v.hi ^= (uint64_t)0xe1 << 56; /* reduction constant in the top byte */
    return v;
}

static void ghash_build_tables(const uint8_t h[16], ghash_tbl_t *tb)
{
    u128 t8 = u128_load(h);          /* nibble bit weight 8 (unshifted H) */
    u128 t4 = gf128_shift1(t8);      /* weight 4 */
    u128 t2 = gf128_shift1(t4);      /* weight 2 */
    u128 t1 = gf128_shift1(t2);      /* weight 1 */

    u128 zero = {0, 0};
    tb->t[0] = zero;
    tb->t[8] = t8; tb->t[4] = t4; tb->t[2] = t2; tb->t[1] = t1;
    for (int v = 3; v < 16; v++) {
        if (v == 4 || v == 8)
            continue;
        u128 acc = zero;
        if (v & 8) acc = u128_xor(acc, t8);
        if (v & 4) acc = u128_xor(acc, t4);
        if (v & 2) acc = u128_xor(acc, t2);
        if (v & 1) acc = u128_xor(acc, t1);
        tb->t[v] = acc;
    }

    for (int k = 0; k < 16; k++) {
        u128 seed = zero;
        seed.lo = (uint64_t)k;
        seed = gf128_shift1(seed);
        seed = gf128_shift1(seed);
        seed = gf128_shift1(seed);
        seed = gf128_shift1(seed);
        tb->r[k] = seed;
    }
}

/* Shift the 128-bit accumulator right by 4 bits (nibble shift) with the
 * GCM field reduction applied via the precomputed r[] table. */
static u128 ghash_rshift4(u128 z, const ghash_tbl_t *tb)
{
    uint64_t lo_nibble = z.lo & 0xf;
    z.lo = (z.lo >> 4) | (z.hi << 60);
    z.hi = z.hi >> 4;
    return u128_xor(z, tb->r[lo_nibble]);
}

/* out = x * H (the H the tables were built from), processing x nibble by
 * nibble from the least-significant nibble of byte 15 up to the
 * most-significant nibble of byte 0 (matches the bitwise algorithm's
 * MSB-first Horner evaluation applied 4 bits at a time). */
static u128 gf128_mul_table(u128 x, const ghash_tbl_t *tb)
{
    uint8_t xb[16];
    u128_store(xb, x);
    u128 z = {0, 0};
    for (int b = 15; b >= 0; b--) {
        uint8_t byte = xb[b];
        uint8_t lo_n = (uint8_t)(byte & 0x0f);
        uint8_t hi_n = (uint8_t)(byte >> 4);
        z = ghash_rshift4(z, tb);
        z = u128_xor(z, tb->t[lo_n]);
        z = ghash_rshift4(z, tb);
        z = u128_xor(z, tb->t[hi_n]);
    }
    return z;
}

/* GHASH_H(data) folded into an existing accumulator y, processing len bytes
 * (must be a multiple of 16). */
static void ghash_update(uint8_t y[16], const ghash_tbl_t *tb, const uint8_t *data, size_t len)
{
    u128 acc = u128_load(y);
    for (size_t off = 0; off < len; off += 16) {
        u128 blk = u128_load(data + off);
        acc = u128_xor(acc, blk);
        acc = gf128_mul_table(acc, tb);
    }
    u128_store(y, acc);
}

static void put_be64(uint8_t *p, uint64_t v)
{
    for (int i = 0; i < 8; i++)
        p[i] = (uint8_t)(v >> (56 - 8*i));
}

static void inc32(uint8_t ctr[16])
{
    /* increment the low 32 bits (last 4 bytes) as a big-endian counter */
    uint32_t c = ((uint32_t)ctr[12] << 24) | ((uint32_t)ctr[13] << 16) |
                 ((uint32_t)ctr[14] << 8) | (uint32_t)ctr[15];
    c++;
    ctr[12] = (uint8_t)(c >> 24);
    ctr[13] = (uint8_t)(c >> 16);
    ctr[14] = (uint8_t)(c >> 8);
    ctr[15] = (uint8_t)(c);
}

/* CTR-mode keystream XOR over 'len' bytes starting at counter block ctr
 * (which is incremented via inc32 for each subsequent block). in may alias out. */
static void gctr(const uint32_t rk[44], const aes_tt_t *tt, uint8_t ctr[16],
                 const uint8_t *in, size_t len, uint8_t *out)
{
    uint8_t ks[16];
    size_t off = 0;
    while (off < len) {
        aes128_encrypt_block_fast(rk, tt, ctr, ks);
        size_t n = len - off;
        if (n > 16)
            n = 16;
        for (size_t i = 0; i < n; i++)
            out[off + i] = (uint8_t)(in[off + i] ^ ks[i]);
        inc32(ctr);
        off += n;
    }
}

/* Compute GHASH over aad || zero-pad || ct || zero-pad || len(A)||len(C) (bits, BE64 each). */
static void compute_ghash(const uint8_t h[16], const uint8_t *aad, size_t alen,
                          const uint8_t *ct, size_t clen, uint8_t out[16])
{
    ghash_tbl_t tb;
    ghash_build_tables(h, &tb);

    uint8_t y[16] = {0};
    uint8_t block[16];

    size_t full = alen - (alen % 16);
    if (full)
        ghash_update(y, &tb, aad, full);
    if (alen % 16) {
        memset(block, 0, 16);
        memcpy(block, aad + full, alen % 16);
        ghash_update(y, &tb, block, 16);
    }

    full = clen - (clen % 16);
    if (full)
        ghash_update(y, &tb, ct, full);
    if (clen % 16) {
        memset(block, 0, 16);
        memcpy(block, ct + full, clen % 16);
        ghash_update(y, &tb, block, 16);
    }

    put_be64(block, (uint64_t)alen * 8);
    put_be64(block + 8, (uint64_t)clen * 8);
    ghash_update(y, &tb, block, 16);

    memcpy(out, y, 16);
}

/* ---------------- Public API ---------------- */

void aes128_gcm_init(aes128_gcm_ctx *c, const uint8_t key[16])
{
    aes128_key_expand(c->rk, key);
    uint8_t zero[16] = {0};
    aes_tt_t tt;
    aes_build_tables(&tt);
    aes128_encrypt_block_fast(c->rk, &tt, zero, c->h);
}

void aes128_gcm_seal(const aes128_gcm_ctx *c, const uint8_t iv[12],
                     const uint8_t *aad, size_t alen,
                     const uint8_t *pt, size_t len, uint8_t *ct, uint8_t tag[16])
{
    uint8_t j0[16], ctr[16], ek0[16], s[16];
    aes_tt_t tt;
    aes_build_tables(&tt);

    memcpy(j0, iv, 12);
    j0[12] = 0; j0[13] = 0; j0[14] = 0; j0[15] = 1;

    aes128_encrypt_block_fast(c->rk, &tt, j0, ek0);

    memcpy(ctr, j0, 16);
    inc32(ctr);
    gctr(c->rk, &tt, ctr, pt, len, ct);

    compute_ghash(c->h, aad, alen, ct, len, s);

    for (int i = 0; i < 16; i++)
        tag[i] = (uint8_t)(ek0[i] ^ s[i]);
}

int aes128_gcm_open(const aes128_gcm_ctx *c, const uint8_t iv[12],
                    const uint8_t *aad, size_t alen,
                    const uint8_t *ct, size_t len, const uint8_t tag[16], uint8_t *pt)
{
    uint8_t j0[16], ctr[16], ek0[16], s[16], expect[16];
    aes_tt_t tt;
    aes_build_tables(&tt);

    memcpy(j0, iv, 12);
    j0[12] = 0; j0[13] = 0; j0[14] = 0; j0[15] = 1;

    aes128_encrypt_block_fast(c->rk, &tt, j0, ek0);

    compute_ghash(c->h, aad, alen, ct, len, s);
    for (int i = 0; i < 16; i++)
        expect[i] = (uint8_t)(ek0[i] ^ s[i]);

    if (crypto_memcmp(expect, tag, 16) != 0)
        return -1;

    memcpy(ctr, j0, 16);
    inc32(ctr);
    gctr(c->rk, &tt, ctr, ct, len, pt);

    return 0;
}

/* ---------------- Exported AES-128 block API (WPA2/CCMP use) ----------------
 * Thin wrappers around the T-table implementation above; GCM behavior is
 * unchanged. aes128_key has the same rk[44] layout as aes128_gcm_ctx. */

void aes128_setkey(aes128_key *k, const uint8_t key[16])
{
    aes128_key_expand(k->rk, key);
}

/* The T-tables do not depend on the key, so they are built once and shared. Rebuilding them for every 16-byte
 * block (what this wrapper used to do) cost ~20k cycles a block: ~1 ms per 1500-byte Wi-Fi frame, which at
 * Wi-Fi rates kept the kernel timer tick busy and starved everything else. Two threads that both see "not ready"
 * write the same values, and a reader only trusts the table after the flag is set once a build has finished. */
static aes_tt_t shared_tt;
static volatile int shared_tt_ready;

void aes128_encrypt(const aes128_key *k, const uint8_t in[16], uint8_t out[16])
{
    if (!shared_tt_ready) {
        aes_build_tables(&shared_tt);
        __sync_synchronize();
        shared_tt_ready = 1;
    }
    aes128_encrypt_block_fast(k->rk, &shared_tt, in, out);
}
