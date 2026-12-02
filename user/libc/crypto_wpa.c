/* Cryptography for the WPA2-PSK 4-way handshake and CCMP: SHA-1, HMAC-SHA1,
 * PBKDF2-SHA1, the IEEE 802.11 PRF, RFC 3394 AES key wrap/unwrap, and
 * AES-128-CCM. Built entirely on the exported AES-128 block cipher
 * (aes128_setkey/aes128_encrypt) from crypto_aesgcm.c. Portable C, no
 * allocation, no floating point; output buffers may alias input buffers. */
#include <crypto.h>
#include <stdint.h>
#include <stddef.h>
#include <string.h>

/* ================= SHA-1 (FIPS 180-4) ================= */

static uint32_t rotl32(uint32_t v, int n)
{
    return (uint32_t)((v << n) | (v >> (32 - n)));
}

static void sha1_process(sha1_ctx *c, const uint8_t blk[64])
{
    uint32_t w[80];
    int i;

    for (i = 0; i < 16; i++)
        w[i] = ((uint32_t)blk[4*i] << 24) | ((uint32_t)blk[4*i+1] << 16) |
               ((uint32_t)blk[4*i+2] << 8) | (uint32_t)blk[4*i+3];
    for (i = 16; i < 80; i++)
        w[i] = rotl32(w[i-3] ^ w[i-8] ^ w[i-14] ^ w[i-16], 1);

    uint32_t a = c->h[0], b = c->h[1], cc = c->h[2], d = c->h[3], e = c->h[4];

    for (i = 0; i < 80; i++) {
        uint32_t f, k;
        if (i < 20)      { f = (b & cc) | ((~b) & d);        k = 0x5A827999u; }
        else if (i < 40) { f = b ^ cc ^ d;                   k = 0x6ED9EBA1u; }
        else if (i < 60) { f = (b & cc) | (b & d) | (cc & d); k = 0x8F1BBCDCu; }
        else             { f = b ^ cc ^ d;                   k = 0xCA62C1D6u; }

        uint32_t t = rotl32(a, 5) + f + e + k + w[i];
        e = d; d = cc; cc = rotl32(b, 30); b = a; a = t;
    }

    c->h[0] += a; c->h[1] += b; c->h[2] += cc; c->h[3] += d; c->h[4] += e;
}

void sha1_init(sha1_ctx *c)
{
    c->h[0] = 0x67452301u; c->h[1] = 0xEFCDAB89u; c->h[2] = 0x98BADCFEu;
    c->h[3] = 0x10325476u; c->h[4] = 0xC3D2E1F0u;
    c->total = 0;
    c->n = 0;
}

void sha1_update(sha1_ctx *c, const void *data, size_t len)
{
    const uint8_t *p = (const uint8_t *)data;
    c->total += len;

    if (c->n) {
        size_t need = 64 - c->n;
        size_t take = len < need ? len : need;
        memcpy(c->buf + c->n, p, take);
        c->n += take;
        p += take; len -= take;
        if (c->n == 64) {
            sha1_process(c, c->buf);
            c->n = 0;
        }
    }
    while (len >= 64) {
        sha1_process(c, p);
        p += 64; len -= 64;
    }
    if (len) {
        memcpy(c->buf, p, len);
        c->n = len;
    }
}

void sha1_final(sha1_ctx *c, uint8_t out[20])
{
    uint64_t bits = c->total * 8;
    uint8_t pad = 0x80;
    uint8_t zero = 0;
    uint8_t lenbuf[8];
    int i;

    sha1_update(c, &pad, 1);
    while (c->n != 56)
        sha1_update(c, &zero, 1);

    for (i = 0; i < 8; i++)
        lenbuf[i] = (uint8_t)(bits >> (56 - 8*i));
    memcpy(c->buf + c->n, lenbuf, 8);
    sha1_process(c, c->buf);

    for (i = 0; i < 5; i++) {
        out[4*i]   = (uint8_t)(c->h[i] >> 24);
        out[4*i+1] = (uint8_t)(c->h[i] >> 16);
        out[4*i+2] = (uint8_t)(c->h[i] >> 8);
        out[4*i+3] = (uint8_t)(c->h[i]);
    }
}

/* ================= HMAC-SHA1 (RFC 2104) ================= */

void hmac_sha1(const uint8_t *key, size_t klen, const void *msg, size_t mlen, uint8_t out[20])
{
    uint8_t k0[64], ipad[64], opad[64], inner[20];
    sha1_ctx c;
    int i;

    memset(k0, 0, sizeof k0);
    if (klen > 64) {
        sha1_init(&c);
        sha1_update(&c, key, klen);
        sha1_final(&c, k0);
    } else {
        memcpy(k0, key, klen);
    }

    for (i = 0; i < 64; i++) {
        ipad[i] = (uint8_t)(k0[i] ^ 0x36);
        opad[i] = (uint8_t)(k0[i] ^ 0x5c);
    }

    sha1_init(&c);
    sha1_update(&c, ipad, 64);
    sha1_update(&c, msg, mlen);
    sha1_final(&c, inner);

    sha1_init(&c);
    sha1_update(&c, opad, 64);
    sha1_update(&c, inner, 20);
    sha1_final(&c, out);
}

/* ================= PBKDF2-SHA1 (RFC 2898 / RFC 6070) ================= */

void pbkdf2_sha1(const char *pass, size_t plen, const uint8_t *salt, size_t slen,
                 unsigned iterations, uint8_t *out, size_t olen)
{
    uint8_t saltblk[68];      /* salt (<=64) + 4-byte big-endian block index */
    uint8_t u[20], t[20];
    size_t pos = 0;
    uint32_t blk = 1;

    while (pos < olen) {
        unsigned it;
        int i;
        size_t take;

        memcpy(saltblk, salt, slen);
        saltblk[slen]   = (uint8_t)(blk >> 24);
        saltblk[slen+1] = (uint8_t)(blk >> 16);
        saltblk[slen+2] = (uint8_t)(blk >> 8);
        saltblk[slen+3] = (uint8_t)(blk);

        hmac_sha1((const uint8_t *)pass, plen, saltblk, slen + 4, u);
        memcpy(t, u, 20);

        for (it = 1; it < iterations; it++) {
            hmac_sha1((const uint8_t *)pass, plen, u, 20, u);
            for (i = 0; i < 20; i++)
                t[i] ^= u[i];
        }

        take = olen - pos;
        if (take > 20) take = 20;
        memcpy(out + pos, t, take);
        pos += take;
        blk++;
    }
}

/* ================= IEEE 802.11 PRF ================= */

void ieee80211_prf(const uint8_t *key, size_t klen, const char *label,
                   const uint8_t *data, size_t dlen, uint8_t *out, size_t olen)
{
    /* label + 0x00 + data + 1-byte counter; large enough for every 802.11
     * PRF use (pairwise/group key expansion: label <= 24 bytes, data
     * <= 2*6 + 2*32 = 76 bytes for the PTK). */
    uint8_t msg[192];
    uint8_t hash[20];
    size_t llen = strlen(label);
    size_t mlen = llen + 1 + dlen + 1;
    size_t pos = 0;
    uint8_t counter = 0;

    memcpy(msg, label, llen);
    msg[llen] = 0x00;
    memcpy(msg + llen + 1, data, dlen);

    while (pos < olen) {
        size_t take = olen - pos;
        if (take > 20) take = 20;

        msg[llen + 1 + dlen] = counter;
        hmac_sha1(key, klen, msg, mlen, hash);
        memcpy(out + pos, hash, take);
        pos += take;
        counter++;
    }
}

/* ================= Local AES-128 decrypt (for key unwrap only) =================
 * aes128_setkey/aes128_encrypt (crypto_aesgcm.c) only expose the forward
 * cipher, but RFC 3394 unwrap needs the inverse cipher. This duplicates the
 * standard (non-T-table) inverse-cipher path using the same forward round
 * keys produced by aes128_setkey, applied in the textbook decrypt order
 * (InvShiftRows/InvSubBytes/AddRoundKey/InvMixColumns). It is only used for
 * the infrequent key-unwrap operation, so speed does not matter here. */

static const uint8_t wpa_inv_sbox[256] = {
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

static uint8_t wpa_gmul(uint8_t a, uint8_t b)
{
    uint8_t p = 0;
    int i;
    for (i = 0; i < 8; i++) {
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

static void wpa_add_round_key(uint8_t s[16], const uint32_t rk[4])
{
    int c;
    for (c = 0; c < 4; c++) {
        s[4*c]   ^= (uint8_t)(rk[c] >> 24);
        s[4*c+1] ^= (uint8_t)(rk[c] >> 16);
        s[4*c+2] ^= (uint8_t)(rk[c] >> 8);
        s[4*c+3] ^= (uint8_t)(rk[c]);
    }
}

static void wpa_inv_sub_bytes(uint8_t s[16])
{
    int i;
    for (i = 0; i < 16; i++)
        s[i] = wpa_inv_sbox[s[i]];
}

static void wpa_inv_shift_rows(uint8_t s[16])
{
    uint8_t t;
    t = s[13]; s[13] = s[9]; s[9] = s[5]; s[5] = s[1]; s[1] = t;
    t = s[2]; s[2] = s[10]; s[10] = t;
    t = s[6]; s[6] = s[14]; s[14] = t;
    t = s[3]; s[3] = s[7]; s[7] = s[11]; s[11] = s[15]; s[15] = t;
}

static void wpa_inv_mix_columns(uint8_t s[16])
{
    int c;
    for (c = 0; c < 4; c++) {
        uint8_t *p = &s[4*c];
        uint8_t a0 = p[0], a1 = p[1], a2 = p[2], a3 = p[3];
        p[0] = (uint8_t)(wpa_gmul(a0,14) ^ wpa_gmul(a1,11) ^ wpa_gmul(a2,13) ^ wpa_gmul(a3,9));
        p[1] = (uint8_t)(wpa_gmul(a0,9) ^ wpa_gmul(a1,14) ^ wpa_gmul(a2,11) ^ wpa_gmul(a3,13));
        p[2] = (uint8_t)(wpa_gmul(a0,13) ^ wpa_gmul(a1,9) ^ wpa_gmul(a2,14) ^ wpa_gmul(a3,11));
        p[3] = (uint8_t)(wpa_gmul(a0,11) ^ wpa_gmul(a1,13) ^ wpa_gmul(a2,9) ^ wpa_gmul(a3,14));
    }
}

static void aes128_decrypt_local(const aes128_key *k, const uint8_t in[16], uint8_t out[16])
{
    uint8_t s[16];
    int round;
    memcpy(s, in, 16);

    wpa_add_round_key(s, &k->rk[40]);
    for (round = 9; round >= 1; round--) {
        wpa_inv_shift_rows(s);
        wpa_inv_sub_bytes(s);
        wpa_add_round_key(s, &k->rk[4*round]);
        wpa_inv_mix_columns(s);
    }
    wpa_inv_shift_rows(s);
    wpa_inv_sub_bytes(s);
    wpa_add_round_key(s, &k->rk[0]);

    memcpy(out, s, 16);
}

/* ================= RFC 3394 AES key wrap / unwrap ================= */

#define AES_WRAP_MAX_BLOCKS 32   /* up to 256 bytes of wrapped key data --
                                    ample for any 802.11 PMK/PTK/GTK use */

int aes_key_wrap(const uint8_t kek[16], const uint8_t *in, size_t n, uint8_t *out)
{
    size_t nblocks, i;
    int j;
    aes128_key k;
    uint8_t a[8];
    uint8_t r[AES_WRAP_MAX_BLOCKS][8];

    if (n == 0 || (n % 8) != 0)
        return -1;
    nblocks = n / 8;
    if (nblocks > AES_WRAP_MAX_BLOCKS)
        return -1;

    aes128_setkey(&k, kek);

    a[0]=0xA6; a[1]=0xA6; a[2]=0xA6; a[3]=0xA6; a[4]=0xA6; a[5]=0xA6; a[6]=0xA6; a[7]=0xA6;
    for (i = 0; i < nblocks; i++)
        memcpy(r[i], in + 8*i, 8);

    for (j = 0; j <= 5; j++) {
        for (i = 1; i <= nblocks; i++) {
            uint8_t blk[16];
            uint64_t t = (uint64_t)nblocks * (uint64_t)j + i;
            int b;

            memcpy(blk, a, 8);
            memcpy(blk + 8, r[i-1], 8);
            aes128_encrypt(&k, blk, blk);

            memcpy(a, blk, 8);
            for (b = 0; b < 8; b++)
                a[7-b] ^= (uint8_t)(t >> (8*b));
            memcpy(r[i-1], blk + 8, 8);
        }
    }

    memcpy(out, a, 8);
    for (i = 0; i < nblocks; i++)
        memcpy(out + 8 + 8*i, r[i], 8);
    return 0;
}

int aes_key_unwrap(const uint8_t kek[16], const uint8_t *in, size_t n, uint8_t *out)
{
    static const uint8_t iv[8] = {0xA6,0xA6,0xA6,0xA6,0xA6,0xA6,0xA6,0xA6};
    size_t nblocks, i;
    int j;
    aes128_key k;
    uint8_t a[8];
    uint8_t r[AES_WRAP_MAX_BLOCKS][8];

    if (n < 16 || (n % 8) != 0)
        return -1;
    nblocks = n / 8 - 1;
    if (nblocks == 0 || nblocks > AES_WRAP_MAX_BLOCKS)
        return -1;

    aes128_setkey(&k, kek);

    memcpy(a, in, 8);
    for (i = 0; i < nblocks; i++)
        memcpy(r[i], in + 8 + 8*i, 8);

    for (j = 5; j >= 0; j--) {
        for (i = nblocks; i >= 1; i--) {
            uint64_t t = (uint64_t)nblocks * (uint64_t)j + i;
            uint8_t blk[16], dec[16];
            int b;

            memcpy(blk, a, 8);
            for (b = 0; b < 8; b++)
                blk[7-b] ^= (uint8_t)(t >> (8*b));
            memcpy(blk + 8, r[i-1], 8);

            aes128_decrypt_local(&k, blk, dec);
            memcpy(a, dec, 8);
            memcpy(r[i-1], dec + 8, 8);
        }
    }

    if (crypto_memcmp(a, iv, 8) != 0)
        return -1;

    for (i = 0; i < nblocks; i++)
        memcpy(out + 8*i, r[i], 8);
    return 0;
}

/* ================= AES-128-CCM (CCMP: M=8, L=2, 13-byte nonce) =================
 * RFC 3610 / NIST SP 800-38C. AAD is encoded with the short (2-byte length
 * prefix) form only, which covers every CCMP AAD (a handful of 802.11
 * header bytes). */

static void ccm_b0(uint8_t b0[16], const uint8_t nonce[13], size_t alen, size_t mlen)
{
    b0[0] = (uint8_t)((alen ? 0x40 : 0) | (((8-2)/2) << 3) | (2-1));
    memcpy(b0 + 1, nonce, 13);
    b0[14] = (uint8_t)(mlen >> 8);
    b0[15] = (uint8_t)(mlen & 0xff);
}

static void ccm_a0(uint8_t a0[16], const uint8_t nonce[13])
{
    a0[0] = (uint8_t)(2-1);
    memcpy(a0 + 1, nonce, 13);
    a0[14] = 0;
    a0[15] = 0;
}

/* CBC-MAC over B0 || AAD (length-prefixed, zero-padded) || msg (zero-padded);
 * result (full 16-byte block) left in tag. */
static void ccm_cbc_mac(const aes128_key *k, const uint8_t nonce[13],
                        const uint8_t *aad, size_t alen,
                        const uint8_t *msg, size_t len, uint8_t tag[16])
{
    uint8_t b0[16], x[16], blk[16];
    size_t pos;
    int i;

    ccm_b0(b0, nonce, alen, len);
    aes128_encrypt(k, b0, x);

    if (alen) {
        size_t first = 16 - 2;
        size_t take = alen < first ? alen : first;
        size_t apos;

        memset(blk, 0, 16);
        blk[0] = (uint8_t)(alen >> 8);
        blk[1] = (uint8_t)(alen & 0xff);
        memcpy(blk + 2, aad, take);
        for (i = 0; i < 16; i++) x[i] ^= blk[i];
        aes128_encrypt(k, x, x);

        apos = take;
        while (apos < alen) {
            size_t rem = alen - apos;
            size_t chunk = rem < 16 ? rem : 16;
            memset(blk, 0, 16);
            memcpy(blk, aad + apos, chunk);
            for (i = 0; i < 16; i++) x[i] ^= blk[i];
            aes128_encrypt(k, x, x);
            apos += chunk;
        }
    }

    pos = 0;
    while (pos < len) {
        size_t rem = len - pos;
        size_t chunk = rem < 16 ? rem : 16;
        memset(blk, 0, 16);
        memcpy(blk, msg + pos, chunk);
        for (i = 0; i < 16; i++) x[i] ^= blk[i];
        aes128_encrypt(k, x, x);
        pos += chunk;
    }

    memcpy(tag, x, 16);
}

/* CTR-mode keystream XOR, counter blocks A_1, A_2, ... derived from a0
 * (whose 16-bit counter field starts at 0). in may alias out. */
static void ccm_ctr(const aes128_key *k, const uint8_t a0[16],
                    const uint8_t *in, size_t len, uint8_t *out)
{
    uint8_t actr[16], ks[16];
    size_t pos = 0;

    memcpy(actr, a0, 16);
    while (pos < len) {
        uint16_t ctr = (uint16_t)(((uint16_t)actr[14] << 8) | actr[15]);
        size_t rem = len - pos;
        size_t chunk = rem < 16 ? rem : 16;
        size_t i;

        ctr++;
        actr[14] = (uint8_t)(ctr >> 8);
        actr[15] = (uint8_t)(ctr & 0xff);
        aes128_encrypt(k, actr, ks);
        for (i = 0; i < chunk; i++)
            out[pos+i] = (uint8_t)(in[pos+i] ^ ks[i]);
        pos += chunk;
    }
}

void aes_ccm_seal(const uint8_t key[16], const uint8_t nonce[13],
                  const uint8_t *aad, size_t alen,
                  const uint8_t *pt, size_t len, uint8_t *ct, uint8_t mic[8])
{
    aes128_key k;
    uint8_t a0[16], s0[16], tag[16];
    int i;

    aes128_setkey(&k, key);

    /* CBC-MAC over the plaintext first (ct may alias pt; ct is not written
     * until the CTR pass below, so this reads the untouched plaintext). */
    ccm_cbc_mac(&k, nonce, aad, alen, pt, len, tag);

    ccm_a0(a0, nonce);
    aes128_encrypt(&k, a0, s0);       /* S0, counter = 0 */
    for (i = 0; i < 8; i++)
        mic[i] = (uint8_t)(tag[i] ^ s0[i]);

    ccm_ctr(&k, a0, pt, len, ct);      /* counters 1, 2, ... */
}

int aes_ccm_open(const uint8_t key[16], const uint8_t nonce[13],
                 const uint8_t *aad, size_t alen,
                 const uint8_t *ct, size_t len, const uint8_t mic[8], uint8_t *pt)
{
    aes128_key k;
    uint8_t a0[16], s0[16], tag[16], expect[8];
    int i;

    aes128_setkey(&k, key);

    ccm_a0(a0, nonce);
    aes128_encrypt(&k, a0, s0);

    /* Recover the candidate plaintext (CCM authenticates the plaintext, not
     * the ciphertext, so decryption must happen before the MIC can be
     * recomputed). With in-place (ct == pt) and no allocation allowed,
     * pt necessarily holds the unauthenticated candidate briefly; on a MIC
     * mismatch it is wiped before returning so no unauthenticated data is
     * left for the caller to read. */
    ccm_ctr(&k, a0, ct, len, pt);

    ccm_cbc_mac(&k, nonce, aad, alen, pt, len, tag);
    for (i = 0; i < 8; i++)
        expect[i] = (uint8_t)(tag[i] ^ s0[i]);

    if (crypto_memcmp(expect, mic, 8) != 0) {
        memset(pt, 0, len);
        return -1;
    }
    return 0;
}
