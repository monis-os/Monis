/* ChaCha20-Poly1305 AEAD (RFC 8439). Portable C11, no allocation. */
#include <crypto.h>
#include <stdint.h>
#include <stddef.h>
#include <string.h>

/* ---------------- ChaCha20 ---------------- */

static uint32_t rotl32(uint32_t x, int n)
{
    return (x << n) | (x >> (32 - n));
}

static uint32_t load_le32(const uint8_t *p)
{
    return (uint32_t)p[0] | ((uint32_t)p[1] << 8) |
           ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24);
}

static void store_le32(uint8_t *p, uint32_t v)
{
    p[0] = (uint8_t)(v);
    p[1] = (uint8_t)(v >> 8);
    p[2] = (uint8_t)(v >> 16);
    p[3] = (uint8_t)(v >> 24);
}

static void store_le64(uint8_t *p, uint64_t v)
{
    for (int i = 0; i < 8; i++)
        p[i] = (uint8_t)(v >> (8 * i));
}

#define QR(a, b, c, d) \
    do { \
        a += b; d ^= a; d = rotl32(d, 16); \
        c += d; b ^= c; b = rotl32(b, 12); \
        a += b; d ^= a; d = rotl32(d, 8);  \
        c += d; b ^= c; b = rotl32(b, 7);  \
    } while (0)

/* Produces one 64-byte ChaCha20 keystream block for the given key, 32-bit
 * counter and 96-bit nonce (RFC 8439 section 2.3). */
static void chacha20_block(const uint8_t key[32], uint32_t counter,
                            const uint8_t nonce[12], uint8_t out[64])
{
    uint32_t s[16];

    s[0] = 0x61707865u;
    s[1] = 0x3320646eu;
    s[2] = 0x79622d32u;
    s[3] = 0x6b206574u;
    for (int i = 0; i < 8; i++)
        s[4 + i] = load_le32(key + 4 * i);
    s[12] = counter;
    s[13] = load_le32(nonce);
    s[14] = load_le32(nonce + 4);
    s[15] = load_le32(nonce + 8);

    uint32_t w[16];
    memcpy(w, s, sizeof(w));

    for (int i = 0; i < 10; i++) {
        QR(w[0], w[4], w[8], w[12]);
        QR(w[1], w[5], w[9], w[13]);
        QR(w[2], w[6], w[10], w[14]);
        QR(w[3], w[7], w[11], w[15]);
        QR(w[0], w[5], w[10], w[15]);
        QR(w[1], w[6], w[11], w[12]);
        QR(w[2], w[7], w[8], w[13]);
        QR(w[3], w[4], w[9], w[14]);
    }

    for (int i = 0; i < 16; i++)
        store_le32(out + 4 * i, w[i] + s[i]);
}

/* XOR len bytes of `in` with the ChaCha20 keystream starting at block
 * `counter`, writing to `out` (may alias `in`). */
static void chacha20_xor(const uint8_t key[32], uint32_t counter,
                          const uint8_t nonce[12],
                          const uint8_t *in, size_t len, uint8_t *out)
{
    uint8_t block[64];

    while (len > 0) {
        chacha20_block(key, counter, nonce, block);
        counter++;
        size_t n = len < 64 ? len : 64;
        for (size_t i = 0; i < n; i++)
            out[i] = in[i] ^ block[i];
        in += n;
        out += n;
        len -= n;
    }
}

/* ---------------- Poly1305 ---------------- */
/* 64-bit limbs, unsigned __int128 products; no 128-bit division. */

typedef struct {
    uint64_t r0, r1, r2;  /* r, split into 3 44/44/42-ish bit limbs is overkill;
                              use the simpler 3x44-bit representation below */
    uint64_t h0, h1, h2;  /* accumulator */
    uint8_t key[16];      /* s (second half of the one-time key) */
    uint8_t buf[16];      /* bytes waiting for a full block */
    size_t buf_n;
} poly1305_ctx;

/* We use the well-known 3-limb (44/44/42 bit) representation with
 * unsigned __int128 multiplications, avoiding any 128-bit divide. */

static void poly1305_init(poly1305_ctx *c, const uint8_t key[32])
{
    uint64_t t0 = load_le32(key) | ((uint64_t)load_le32(key + 4) << 32);
    uint64_t t1 = load_le32(key + 8) | ((uint64_t)load_le32(key + 12) << 32);

    /* clamp r */
    t0 &= 0x0ffffffc0fffffffULL;
    t1 &= 0x0ffffffc0ffffffcULL;

    c->r0 = t0 & 0xfffffffffffULL;
    c->r1 = ((t0 >> 44) | (t1 << 20)) & 0xfffffffffffULL;
    c->r2 = (t1 >> 24) & 0x3ffffffffffULL;

    c->h0 = c->h1 = c->h2 = 0;
    memcpy(c->key, key + 16, 16);
    c->buf_n = 0;
}

/* Absorb one 16-byte block `m` into the accumulator. `hibit` is 1 for a
 * full block, or 0 for the final short block (which already carries its
 * high bit as an explicit 0x01 byte appended by the caller). */
static void poly1305_absorb(poly1305_ctx *c, const uint8_t m[16], uint64_t hibit)
{
    const uint64_t mask44 = 0xfffffffffffULL;
    const uint64_t mask42 = 0x3ffffffffffULL;
    uint64_t r0 = c->r0, r1 = c->r1, r2 = c->r2;
    uint64_t h0 = c->h0, h1 = c->h1, h2 = c->h2;
    /* Wrap-around multipliers for reducing mod 2^130-5. The limbs are
     * 44/44/42 bits (130 bits total, not a uniform width), so a term that
     * crosses the top boundary picks up an extra factor of 2^2: 2^130 = 5
     * (mod p), so 2^132 = 4 * 2^130 = 20 (mod p). */
    uint64_t s1 = r1 * 20, s2 = r2 * 20;

    uint64_t t0 = load_le32(m) | ((uint64_t)load_le32(m + 4) << 32);
    uint64_t t1 = load_le32(m + 8) | ((uint64_t)load_le32(m + 12) << 32);
    uint64_t n0 = t0 & mask44;
    uint64_t n1 = ((t0 >> 44) | (t1 << 20)) & mask44;
    uint64_t n2 = (t1 >> 24) | (hibit << 40);

    h0 += n0;
    h1 += n1;
    h2 += n2;

    /* h *= r (mod 2^130 - 5), using 128-bit intermediate products */
    unsigned __int128 d0, d1, d2;

    d0 = (unsigned __int128)h0 * r0 + (unsigned __int128)h1 * s2 + (unsigned __int128)h2 * s1;
    d1 = (unsigned __int128)h0 * r1 + (unsigned __int128)h1 * r0 + (unsigned __int128)h2 * s2;
    d2 = (unsigned __int128)h0 * r2 + (unsigned __int128)h1 * r1 + (unsigned __int128)h2 * r0;

    uint64_t c0 = (uint64_t)(d0 >> 44);
    h0 = (uint64_t)d0 & mask44;
    d1 += c0;
    uint64_t c1 = (uint64_t)(d1 >> 44);
    h1 = (uint64_t)d1 & mask44;
    d2 += c1;
    uint64_t c2 = (uint64_t)(d2 >> 42);
    h2 = (uint64_t)d2 & mask42;
    h0 += c2 * 5;
    c0 = h0 >> 44;
    h0 &= mask44;
    h1 += c0;

    c->h0 = h0;
    c->h1 = h1;
    c->h2 = h2;
}

/* Streaming update: buffers a trailing partial block across calls, so the
 * total input length across all calls need not be block-aligned per call
 * (the AEAD construction feeds aad and its pad16 as separate calls). */
static void poly1305_update(poly1305_ctx *c, const uint8_t *m, size_t len)
{
    if (c->buf_n > 0) {
        size_t take = 16 - c->buf_n;
        if (take > len)
            take = len;
        memcpy(c->buf + c->buf_n, m, take);
        c->buf_n += take;
        m += take;
        len -= take;
        if (c->buf_n < 16)
            return;
        poly1305_absorb(c, c->buf, 1);
        c->buf_n = 0;
    }

    while (len >= 16) {
        poly1305_absorb(c, m, 1);
        m += 16;
        len -= 16;
    }

    if (len > 0) {
        memcpy(c->buf, m, len);
        c->buf_n = len;
    }
}

static void poly1305_final(poly1305_ctx *c, uint8_t tag[16])
{
    const uint64_t mask44 = 0xfffffffffffULL;
    const uint64_t mask42 = 0x3ffffffffffULL;

    if (c->buf_n > 0) {
        uint8_t last[16] = {0};
        memcpy(last, c->buf, c->buf_n);
        last[c->buf_n] = 1;
        poly1305_absorb(c, last, 0);
        c->buf_n = 0;
    }

    uint64_t h0 = c->h0, h1 = c->h1, h2 = c->h2;

    /* fully carry */
    uint64_t c0 = h1 >> 44; h1 &= mask44; h2 += c0;
    c0 = h2 >> 42; h2 &= mask42; h0 += c0 * 5;
    c0 = h0 >> 44; h0 &= mask44; h1 += c0;

    /* compute h - p, p = 2^130 - 5 */
    uint64_t g0 = h0 + 5;
    uint64_t c1 = g0 >> 44; g0 &= mask44;
    uint64_t g1 = h1 + c1;
    c1 = g1 >> 44; g1 &= mask44;
    uint64_t g2 = h2 + c1 - (1ULL << 42);

    /* if g2 did not underflow (top bit clear when treated as signed), h >= p:
     * use g, else use h. Do this branchlessly via the sign bit of g2. */
    uint64_t mask = (uint64_t)(-(int64_t)(g2 >> 63)); /* all-1 if g2 negative (h < p) */
    g0 = (g0 & ~mask) | (h0 & mask);
    g1 = (g1 & ~mask) | (h1 & mask);
    g2 = (g2 & ~mask) | (h2 & mask);

    /* h = h mod 2^128, packed from 3x44-bit limbs */
    uint64_t f0 = g0 | (g1 << 44);
    uint64_t f1 = (g1 >> 20) | (g2 << 24);

    /* add s (second half of the one-time key) mod 2^128 */
    uint64_t s0 = load_le32(c->key) | ((uint64_t)load_le32(c->key + 4) << 32);
    uint64_t s1 = load_le32(c->key + 8) | ((uint64_t)load_le32(c->key + 12) << 32);

    unsigned __int128 sum = (unsigned __int128)f0 + s0;
    uint64_t o0 = (uint64_t)sum;
    uint64_t carry = (uint64_t)(sum >> 64);
    uint64_t o1 = f1 + s1 + carry;

    store_le64(tag, o0);
    store_le64(tag + 8, o1);
}

/* ---------------- AEAD construction ---------------- */

static size_t pad16_len(size_t n)
{
    size_t r = n % 16;
    return r == 0 ? 0 : (16 - r);
}

static const uint8_t zeros16[16] = {0};

/* Computes the RFC 8439 AEAD MAC over aad || pad16 || ct || pad16 ||
 * le64(alen) || le64(len), using the one-time key derived from block 0. */
static void aead_mac(const uint8_t key[32], const uint8_t nonce[12],
                      const uint8_t *aad, size_t alen,
                      const uint8_t *ct, size_t len, uint8_t tag[16])
{
    uint8_t otk[64];
    chacha20_block(key, 0, nonce, otk);

    poly1305_ctx pc;
    poly1305_init(&pc, otk);

    if (alen > 0)
        poly1305_update(&pc, aad, alen);
    size_t apad = pad16_len(alen);
    if (apad > 0)
        poly1305_update(&pc, zeros16, apad);

    if (len > 0)
        poly1305_update(&pc, ct, len);
    size_t cpad = pad16_len(len);
    if (cpad > 0)
        poly1305_update(&pc, zeros16, cpad);

    uint8_t lens[16];
    store_le64(lens, (uint64_t)alen);
    store_le64(lens + 8, (uint64_t)len);
    poly1305_update(&pc, lens, 16);

    poly1305_final(&pc, tag);

    /* wipe the one-time key material */
    memset(otk, 0, sizeof(otk));
    memset(&pc, 0, sizeof(pc));
}

void chacha20_poly1305_seal(const uint8_t key[32], const uint8_t nonce[12],
                            const uint8_t *aad, size_t alen,
                            const uint8_t *pt, size_t len, uint8_t *ct, uint8_t tag[16])
{
    chacha20_xor(key, 1, nonce, pt, len, ct);
    aead_mac(key, nonce, aad, alen, ct, len, tag);
}

int chacha20_poly1305_open(const uint8_t key[32], const uint8_t nonce[12],
                           const uint8_t *aad, size_t alen,
                           const uint8_t *ct, size_t len, const uint8_t tag[16], uint8_t *pt)
{
    uint8_t computed[16];

    aead_mac(key, nonce, aad, alen, ct, len, computed);

    if (crypto_memcmp(computed, tag, 16) != 0)
        return -1;

    chacha20_xor(key, 1, nonce, ct, len, pt);
    return 0;
}

#ifdef CRYPTO_TEST
/* Expose the internal block functions for direct vector testing. */
void chacha20_block_test(const uint8_t key[32], uint32_t counter,
                          const uint8_t nonce[12], uint8_t out[64])
{
    chacha20_block(key, counter, nonce, out);
}

void poly1305_mac_test(const uint8_t key[32], const uint8_t *m, size_t len, uint8_t tag[16])
{
    poly1305_ctx pc;
    poly1305_init(&pc, key);
    poly1305_update(&pc, m, len);
    poly1305_final(&pc, tag);
}
#endif
