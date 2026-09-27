/* SHA-256, HMAC-SHA256 and HKDF-SHA256 (RFC 6234, 2104, 5869). */
#include <crypto.h>
#include <stdint.h>
#include <stddef.h>
#include <string.h>

static const uint32_t k256[64] = {
    0x428a2f98, 0x71374491, 0xb5c0fbcf, 0xe9b5dba5,
    0x3956c25b, 0x59f111f1, 0x923f82a4, 0xab1c5ed5,
    0xd807aa98, 0x12835b01, 0x243185be, 0x550c7dc3,
    0x72be5d74, 0x80deb1fe, 0x9bdc06a7, 0xc19bf174,
    0xe49b69c1, 0xefbe4786, 0x0fc19dc6, 0x240ca1cc,
    0x2de92c6f, 0x4a7484aa, 0x5cb0a9dc, 0x76f988da,
    0x983e5152, 0xa831c66d, 0xb00327c8, 0xbf597fc7,
    0xc6e00bf3, 0xd5a79147, 0x06ca6351, 0x14292967,
    0x27b70a85, 0x2e1b2138, 0x4d2c6dfc, 0x53380d13,
    0x650a7354, 0x766a0abb, 0x81c2c92e, 0x92722c85,
    0xa2bfe8a1, 0xa81a664b, 0xc24b8b70, 0xc76c51a3,
    0xd192e819, 0xd6990624, 0xf40e3585, 0x106aa070,
    0x19a4c116, 0x1e376c08, 0x2748774c, 0x34b0bcb5,
    0x391c0cb3, 0x4ed8aa4a, 0x5b9cca4f, 0x682e6ff3,
    0x748f82ee, 0x78a5636f, 0x84c87814, 0x8cc70208,
    0x90befffa, 0xa4506ceb, 0xbef9a3f7, 0xc67178f2
};

static uint32_t rotr32(uint32_t x, unsigned n)
{
    return (x >> n) | (x << (32 - n));
}

static uint32_t load_be32(const uint8_t *p)
{
    return ((uint32_t)p[0] << 24) | ((uint32_t)p[1] << 16) |
           ((uint32_t)p[2] << 8) | (uint32_t)p[3];
}

static void store_be32(uint8_t *p, uint32_t v)
{
    p[0] = (uint8_t)(v >> 24);
    p[1] = (uint8_t)(v >> 16);
    p[2] = (uint8_t)(v >> 8);
    p[3] = (uint8_t)v;
}

static void store_be64(uint8_t *p, uint64_t v)
{
    p[0] = (uint8_t)(v >> 56);
    p[1] = (uint8_t)(v >> 48);
    p[2] = (uint8_t)(v >> 40);
    p[3] = (uint8_t)(v >> 32);
    p[4] = (uint8_t)(v >> 24);
    p[5] = (uint8_t)(v >> 16);
    p[6] = (uint8_t)(v >> 8);
    p[7] = (uint8_t)v;
}

/* Process one 64-byte block, updating c->h in place. */
static void sha256_block(sha256_ctx *c, const uint8_t block[64])
{
    uint32_t w[64];
    unsigned t;

    for (t = 0; t < 16; t++)
        w[t] = load_be32(block + t * 4);
    for (t = 16; t < 64; t++) {
        uint32_t s0 = rotr32(w[t - 15], 7) ^ rotr32(w[t - 15], 18) ^ (w[t - 15] >> 3);
        uint32_t s1 = rotr32(w[t - 2], 17) ^ rotr32(w[t - 2], 19) ^ (w[t - 2] >> 10);
        w[t] = w[t - 16] + s0 + w[t - 7] + s1;
    }

    uint32_t a = c->h[0], b = c->h[1], cc = c->h[2], d = c->h[3];
    uint32_t e = c->h[4], f = c->h[5], g = c->h[6], hh = c->h[7];

    for (t = 0; t < 64; t++) {
        uint32_t S1 = rotr32(e, 6) ^ rotr32(e, 11) ^ rotr32(e, 25);
        uint32_t ch = (e & f) ^ (~e & g);
        uint32_t t1 = hh + S1 + ch + k256[t] + w[t];
        uint32_t S0 = rotr32(a, 2) ^ rotr32(a, 13) ^ rotr32(a, 22);
        uint32_t maj = (a & b) ^ (a & cc) ^ (b & cc);
        uint32_t t2 = S0 + maj;

        hh = g;
        g = f;
        f = e;
        e = d + t1;
        d = cc;
        cc = b;
        b = a;
        a = t1 + t2;
    }

    c->h[0] += a;
    c->h[1] += b;
    c->h[2] += cc;
    c->h[3] += d;
    c->h[4] += e;
    c->h[5] += f;
    c->h[6] += g;
    c->h[7] += hh;
}

void sha256_init(sha256_ctx *c)
{
    c->h[0] = 0x6a09e667;
    c->h[1] = 0xbb67ae85;
    c->h[2] = 0x3c6ef372;
    c->h[3] = 0xa54ff53a;
    c->h[4] = 0x510e527f;
    c->h[5] = 0x9b05688c;
    c->h[6] = 0x1f83d9ab;
    c->h[7] = 0x5be0cd19;
    c->total = 0;
    c->n = 0;
}

void sha256_update(sha256_ctx *c, const void *data, size_t len)
{
    const uint8_t *p = (const uint8_t *)data;

    c->total += (uint64_t)len;

    if (c->n != 0) {
        size_t room = 64 - c->n;
        size_t take = len < room ? len : room;
        memcpy(c->buf + c->n, p, take);
        c->n += take;
        p += take;
        len -= take;
        if (c->n == 64) {
            sha256_block(c, c->buf);
            c->n = 0;
        }
    }

    while (len >= 64) {
        sha256_block(c, p);
        p += 64;
        len -= 64;
    }

    if (len > 0) {
        memcpy(c->buf, p, len);
        c->n = len;
    }
}

void sha256_final(sha256_ctx *c, uint8_t out[32])
{
    uint8_t pad[72];
    size_t padlen;
    uint64_t bitlen = c->total * 8;

    /* c is a local copy per caller convention (may be copied to peek);
     * we mutate the passed-in ctx directly since callers that want to
     * keep the running state pass a copy. */
    pad[0] = 0x80;
    if (c->n < 56) {
        padlen = 56 - c->n;
    } else {
        padlen = 64 + 56 - c->n;
    }
    memset(pad + 1, 0, sizeof(pad) - 1);
    sha256_update(c, pad, padlen);

    uint8_t lenbuf[8];
    store_be64(lenbuf, bitlen);
    /* total was already bumped by the padding update above; undo that
     * bump's effect on total isn't needed since we only use h[] now. */
    sha256_update(c, lenbuf, 8);

    for (unsigned i = 0; i < 8; i++)
        store_be32(out + i * 4, c->h[i]);
}

void sha256(const void *data, size_t len, uint8_t out[32])
{
    sha256_ctx c;
    sha256_init(&c);
    sha256_update(&c, data, len);
    sha256_final(&c, out);
}

void hmac_sha256(const uint8_t *key, size_t klen, const void *msg, size_t mlen, uint8_t out[32])
{
    uint8_t key_block[64];
    uint8_t ipad[64], opad[64];
    uint8_t inner_hash[32];
    sha256_ctx c;
    size_t i;

    if (klen > 64) {
        sha256(key, klen, key_block);
        memset(key_block + 32, 0, 64 - 32);
    } else {
        memcpy(key_block, key, klen);
        memset(key_block + klen, 0, 64 - klen);
    }

    for (i = 0; i < 64; i++) {
        ipad[i] = (uint8_t)(key_block[i] ^ 0x36);
        opad[i] = (uint8_t)(key_block[i] ^ 0x5c);
    }

    sha256_init(&c);
    sha256_update(&c, ipad, 64);
    sha256_update(&c, msg, mlen);
    sha256_final(&c, inner_hash);

    sha256_init(&c);
    sha256_update(&c, opad, 64);
    sha256_update(&c, inner_hash, 32);
    sha256_final(&c, out);
}

void hkdf_extract(const uint8_t *salt, size_t slen, const uint8_t *ikm, size_t ilen, uint8_t prk[32])
{
    static const uint8_t zero_salt[32] = { 0 };

    if (salt == NULL || slen == 0) {
        hmac_sha256(zero_salt, 32, ikm, ilen, prk);
    } else {
        hmac_sha256(salt, slen, ikm, ilen, prk);
    }
}

/* info is assumed to fit in 512 bytes, generous for TLS HKDF-Expand-Label
 * use (short labels/contexts); olen up to 255*32 per RFC 5869. */
void hkdf_expand(const uint8_t prk[32], const uint8_t *info, size_t ilen, uint8_t *out, size_t olen)
{
    uint8_t t[32];
    size_t tlen = 0;
    uint8_t counter = 1;
    size_t off = 0;

    while (off < olen) {
        uint8_t buf[32 + 512 + 1]; /* prev-T (<=32) + info + counter byte */
        size_t buflen = 0;

        if (tlen > 0) {
            memcpy(buf, t, tlen);
            buflen += tlen;
        }
        if (ilen > 0) {
            memcpy(buf + buflen, info, ilen);
            buflen += ilen;
        }
        buf[buflen++] = counter;

        hmac_sha256(prk, 32, buf, buflen, t);
        tlen = 32;

        {
            size_t take = olen - off;
            if (take > 32)
                take = 32;
            memcpy(out + off, t, take);
            off += take;
        }
        counter++;
    }
}

int crypto_memcmp(const void *a, const void *b, size_t n)
{
    const uint8_t *pa = (const uint8_t *)a;
    const uint8_t *pb = (const uint8_t *)b;
    uint8_t diff = 0;
    size_t i;

    for (i = 0; i < n; i++)
        diff |= (uint8_t)(pa[i] ^ pb[i]);

    return (int)diff;
}
