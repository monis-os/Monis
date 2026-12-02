/* Cryptography for TLS: SHA-256/HMAC/HKDF, X25519, ChaCha20-Poly1305 and
 * AES-128-GCM. Portable C, no allocation; the implementations also build on
 * a normal Linux host so they can be checked against reference vectors.
 * Output buffers may alias input buffers (in-place encryption). */
#ifndef _CRYPTO_H
#define _CRYPTO_H

#include <stddef.h>
#include <stdint.h>

/* ---- SHA-256, HMAC-SHA256, HKDF-SHA256 (RFC 6234, 2104, 5869) ---- */
typedef struct {
    uint32_t h[8];
    uint64_t total;          /* bytes hashed so far */
    uint8_t buf[64];
    size_t n;                /* bytes waiting in buf */
} sha256_ctx;

void sha256_init(sha256_ctx *c);
void sha256_update(sha256_ctx *c, const void *data, size_t len);
void sha256_final(sha256_ctx *c, uint8_t out[32]);       /* c may be copied first to peek */
void sha256(const void *data, size_t len, uint8_t out[32]);
void hmac_sha256(const uint8_t *key, size_t klen, const void *msg, size_t mlen, uint8_t out[32]);
void hkdf_extract(const uint8_t *salt, size_t slen, const uint8_t *ikm, size_t ilen, uint8_t prk[32]);
void hkdf_expand(const uint8_t prk[32], const uint8_t *info, size_t ilen, uint8_t *out, size_t olen); /* olen <= 8160 */

/* ---- X25519 (RFC 7748) ---- */
void x25519(uint8_t out[32], const uint8_t scalar[32], const uint8_t point[32]);
void x25519_base(uint8_t out[32], const uint8_t scalar[32]);   /* scalar * 9 */

/* ---- ChaCha20-Poly1305 AEAD (RFC 8439) ---- */
void chacha20_poly1305_seal(const uint8_t key[32], const uint8_t nonce[12],
                            const uint8_t *aad, size_t alen,
                            const uint8_t *pt, size_t len, uint8_t *ct, uint8_t tag[16]);
/* returns 0 and writes pt, or -1 (pt untouched... or garbage) when the tag is wrong */
int chacha20_poly1305_open(const uint8_t key[32], const uint8_t nonce[12],
                           const uint8_t *aad, size_t alen,
                           const uint8_t *ct, size_t len, const uint8_t tag[16], uint8_t *pt);

/* ---- AES-128-GCM (FIPS 197, SP 800-38D), 96-bit IVs only ---- */
typedef struct {
    uint32_t rk[44];         /* expanded key */
    uint8_t h[16];           /* hash subkey E(K, 0^128) */
} aes128_gcm_ctx;

void aes128_gcm_init(aes128_gcm_ctx *c, const uint8_t key[16]);
void aes128_gcm_seal(const aes128_gcm_ctx *c, const uint8_t iv[12],
                     const uint8_t *aad, size_t alen,
                     const uint8_t *pt, size_t len, uint8_t *ct, uint8_t tag[16]);
int aes128_gcm_open(const aes128_gcm_ctx *c, const uint8_t iv[12],
                    const uint8_t *aad, size_t alen,
                    const uint8_t *ct, size_t len, const uint8_t tag[16], uint8_t *pt);

/* constant-time comparison: 0 when equal */
int crypto_memcmp(const void *a, const void *b, size_t n);

/* ---- AES-128 block cipher (FIPS 197), exported for WPA2/CCMP use ---- */
typedef struct {
    uint32_t rk[44];          /* expanded key */
} aes128_key;

void aes128_setkey(aes128_key *k, const uint8_t key[16]);
void aes128_encrypt(const aes128_key *k, const uint8_t in[16], uint8_t out[16]);

/* ---- SHA-1, HMAC-SHA1, PBKDF2-SHA1 (FIPS 180-4, RFC 2104, RFC 2898) ---- */
typedef struct {
    uint32_t h[5];
    uint64_t total;           /* bytes hashed so far */
    uint8_t buf[64];
    size_t n;                 /* bytes waiting in buf */
} sha1_ctx;

void sha1_init(sha1_ctx *c);
void sha1_update(sha1_ctx *c, const void *d, size_t n);
void sha1_final(sha1_ctx *c, uint8_t out[20]);
void hmac_sha1(const uint8_t *key, size_t klen, const void *msg, size_t mlen, uint8_t out[20]);
void pbkdf2_sha1(const char *pass, size_t plen, const uint8_t *salt, size_t slen,
                 unsigned iterations, uint8_t *out, size_t olen);

/* IEEE 802.11 PRF: out = PRF-(olen*8)(key, label, data) using HMAC-SHA1 */
void ieee80211_prf(const uint8_t *key, size_t klen, const char *label,
                   const uint8_t *data, size_t dlen, uint8_t *out, size_t olen);

/* RFC 3394 AES key unwrap/wrap with a 128-bit KEK. n counts bytes of the
 * wrapped blob (in for unwrap, in for wrap) and must be a multiple of 8. */
int aes_key_unwrap(const uint8_t kek[16], const uint8_t *in, size_t n, uint8_t *out); /* out: n-8 bytes; 0, or -1 if the integrity check fails */
int aes_key_wrap(const uint8_t kek[16], const uint8_t *in, size_t n, uint8_t *out);   /* out: n+8 bytes; 0, or -1 if n is out of range */

/* AES-128-CCM as used by CCMP: M = 8-byte MIC, L = 2, 13-byte nonce. */
void aes_ccm_seal(const uint8_t key[16], const uint8_t nonce[13],
                  const uint8_t *aad, size_t alen,
                  const uint8_t *pt, size_t len, uint8_t *ct, uint8_t mic[8]);
int aes_ccm_open(const uint8_t key[16], const uint8_t nonce[13],
                 const uint8_t *aad, size_t alen,
                 const uint8_t *ct, size_t len, const uint8_t mic[8], uint8_t *pt); /* 0, or -1 on MIC failure (checked before pt is trusted) */

#endif
