/* X25519 (RFC 7748) Diffie-Hellman over Curve25519.
 * Field arithmetic in radix 2^51 (5 limbs), using unsigned __int128 only
 * for multiplication/addition -- never division or modulo, so no libgcc
 * helper calls are needed on a freestanding x86_64 target. */
#include <crypto.h>
#include <stdint.h>
#include <stddef.h>
#include <string.h>

typedef uint64_t fe[5];   /* field element mod 2^255-19, 5 limbs of 51 bits */

#define MASK51 0x7ffffffffffffULL

/* out = a + b (mod 2^255-19, unreduced carry propagation deferred to caller) */
static void fe_add(fe out, const fe a, const fe b)
{
    for (int i = 0; i < 5; i++)
        out[i] = a[i] + b[i];
}

/* out = a - b (mod 2^255-19); adds a multiple of p to each limb first so
 * every limb stays non-negative before the subtraction. */
static void fe_sub(fe out, const fe a, const fe b)
{
    static const uint64_t bias[5] = {
        0xfffffffffffdaULL, 0xffffffffffffeULL, 0xffffffffffffeULL,
        0xffffffffffffeULL, 0xffffffffffffeULL
    };
    for (int i = 0; i < 5; i++)
        out[i] = (a[i] + bias[i]) - b[i];
}

/* out = a * b (mod 2^255-19) */
static void fe_mul(fe out, const fe a, const fe b)
{
    unsigned __int128 t0, t1, t2, t3, t4;
    uint64_t b0 = b[0], b1 = b[1], b2 = b[2], b3 = b[3], b4 = b[4];
    uint64_t b1_19 = b1 * 19, b2_19 = b2 * 19, b3_19 = b3 * 19, b4_19 = b4 * 19;
    uint64_t a0 = a[0], a1 = a[1], a2 = a[2], a3 = a[3], a4 = a[4];

    t0 = (unsigned __int128)a0 * b0 + (unsigned __int128)a1 * b4_19
       + (unsigned __int128)a2 * b3_19 + (unsigned __int128)a3 * b2_19
       + (unsigned __int128)a4 * b1_19;
    t1 = (unsigned __int128)a0 * b1 + (unsigned __int128)a1 * b0
       + (unsigned __int128)a2 * b4_19 + (unsigned __int128)a3 * b3_19
       + (unsigned __int128)a4 * b2_19;
    t2 = (unsigned __int128)a0 * b2 + (unsigned __int128)a1 * b1
       + (unsigned __int128)a2 * b0 + (unsigned __int128)a3 * b4_19
       + (unsigned __int128)a4 * b3_19;
    t3 = (unsigned __int128)a0 * b3 + (unsigned __int128)a1 * b2
       + (unsigned __int128)a2 * b1 + (unsigned __int128)a3 * b0
       + (unsigned __int128)a4 * b4_19;
    t4 = (unsigned __int128)a0 * b4 + (unsigned __int128)a1 * b3
       + (unsigned __int128)a2 * b2 + (unsigned __int128)a3 * b1
       + (unsigned __int128)a4 * b0;

    /* carry propagate, feeding overflow of limb4 back in *19 (2^255 = 19 mod p) */
    uint64_t r0, r1, r2, r3, r4;
    unsigned __int128 c;

    c = t0; r0 = (uint64_t)c & MASK51; c >>= 51;
    t1 += c; c = t1; r1 = (uint64_t)c & MASK51; c >>= 51;
    t2 += c; c = t2; r2 = (uint64_t)c & MASK51; c >>= 51;
    t3 += c; c = t3; r3 = (uint64_t)c & MASK51; c >>= 51;
    t4 += c; c = t4; r4 = (uint64_t)c & MASK51; c >>= 51;
    r0 += (uint64_t)c * 19;
    /* one more carry step in case r0 overflowed 51 bits */
    uint64_t carry = r0 >> 51;
    r0 &= MASK51;
    r1 += carry;

    out[0] = r0; out[1] = r1; out[2] = r2; out[3] = r3; out[4] = r4;
}

/* out = a * a (mod 2^255-19) */
static void fe_sqr(fe out, const fe a)
{
    fe_mul(out, a, a);
}

/* out = a * 121665 (mod 2^255-19), the (A-2)/4 curve constant */
static void fe_mul121665(fe out, const fe a)
{
    unsigned __int128 t[5];
    for (int i = 0; i < 5; i++)
        t[i] = (unsigned __int128)a[i] * 121665;

    unsigned __int128 c;
    uint64_t r0, r1, r2, r3, r4;

    c = t[0]; r0 = (uint64_t)c & MASK51; c >>= 51;
    t[1] += c; c = t[1]; r1 = (uint64_t)c & MASK51; c >>= 51;
    t[2] += c; c = t[2]; r2 = (uint64_t)c & MASK51; c >>= 51;
    t[3] += c; c = t[3]; r3 = (uint64_t)c & MASK51; c >>= 51;
    t[4] += c; c = t[4]; r4 = (uint64_t)c & MASK51; c >>= 51;
    r0 += (uint64_t)c * 19;
    uint64_t carry = r0 >> 51;
    r0 &= MASK51;
    r1 += carry;

    out[0] = r0; out[1] = r1; out[2] = r2; out[3] = r3; out[4] = r4;
}

/* fully reduce a mod 2^255-19 and carry-propagate all limbs to < 2^51 */
static void fe_reduce(fe a)
{
    uint64_t c;

    c = a[0] >> 51; a[0] &= MASK51; a[1] += c;
    c = a[1] >> 51; a[1] &= MASK51; a[2] += c;
    c = a[2] >> 51; a[2] &= MASK51; a[3] += c;
    c = a[3] >> 51; a[3] &= MASK51; a[4] += c;
    c = a[4] >> 51; a[4] &= MASK51; a[0] += c * 19;
    c = a[0] >> 51; a[0] &= MASK51; a[1] += c;

    /* conditional subtraction of p = 2^255-19, done unconditionally via
     * a constant-time compare/mask so timing does not depend on the value */
    uint64_t q = (a[0] + 19) >> 51;
    q = (a[1] + q) >> 51;
    q = (a[2] + q) >> 51;
    q = (a[3] + q) >> 51;
    q = (a[4] + q) >> 51;

    a[0] += 19 * q;
    c = a[0] >> 51; a[0] &= MASK51; a[1] += c;
    c = a[1] >> 51; a[1] &= MASK51; a[2] += c;
    c = a[2] >> 51; a[2] &= MASK51; a[3] += c;
    c = a[3] >> 51; a[3] &= MASK51; a[4] += c;
    a[4] &= MASK51;
}

/* out = a^(2^250 - 1), a^11 helper chain used by the inversion below */
static void fe_pow_2_5_1(fe out, const fe a, fe a11_out)
{
    fe t0, t1, t2, a2, a9, a11;

    fe_sqr(a2, a);              /* a^2 */
    fe_sqr(t0, a2);             /* a^4 */
    fe_sqr(t0, t0);             /* a^8 */
    fe_mul(a9, t0, a);          /* a^9 */
    fe_mul(a11, a9, a2);        /* a^11 */
    fe_sqr(t0, a11);            /* a^22 */
    fe_mul(out, t0, a9);        /* a^31 = 2^5 - 1 */
    memcpy(a11_out, a11, sizeof(fe));
    (void)t1; (void)t2;
}

/* out = 1/a (mod 2^255-19) via Fermat's little theorem: a^(p-2) */
static void fe_invert(fe out, const fe a)
{
    fe a11, t0, t1, t2, t3;

    fe_pow_2_5_1(t0, a, a11);   /* t0 = a^(2^5-1) */

    fe_sqr(t1, t0);
    for (int i = 1; i < 5; i++) fe_sqr(t1, t1);
    fe_mul(t0, t1, t0);         /* t0 = a^(2^10-1) */

    fe_sqr(t1, t0);
    for (int i = 1; i < 10; i++) fe_sqr(t1, t1);
    fe_mul(t1, t1, t0);         /* t1 = a^(2^20-1) */

    fe_sqr(t2, t1);
    for (int i = 1; i < 20; i++) fe_sqr(t2, t2);
    fe_mul(t2, t2, t1);         /* t2 = a^(2^40-1) */

    fe_sqr(t1, t2);
    for (int i = 1; i < 10; i++) fe_sqr(t1, t1);
    fe_mul(t0, t1, t0);         /* t0 = a^(2^50-1) */

    fe_sqr(t1, t0);
    for (int i = 1; i < 50; i++) fe_sqr(t1, t1);
    fe_mul(t1, t1, t0);         /* t1 = a^(2^100-1) */

    fe_sqr(t2, t1);
    for (int i = 1; i < 100; i++) fe_sqr(t2, t2);
    fe_mul(t2, t2, t1);         /* t2 = a^(2^200-1) */

    fe_sqr(t1, t2);
    for (int i = 1; i < 50; i++) fe_sqr(t1, t1);
    fe_mul(t0, t1, t0);         /* t0 = a^(2^250-1) */

    fe_sqr(t0, t0);
    fe_sqr(t0, t0);
    fe_sqr(t0, t0);
    fe_sqr(t0, t0);
    fe_sqr(t0, t0);             /* t0 = a^(2^255-32) */

    fe_mul(out, t0, a11);       /* out = a^(2^255-21) = a^(p-2) */

    (void)t3;
}

/* constant-time conditional swap of a and b when swap != 0 */
static void fe_cswap(fe a, fe b, uint64_t swap)
{
    uint64_t mask = (uint64_t)0 - (swap & 1);
    for (int i = 0; i < 5; i++) {
        uint64_t x = mask & (a[i] ^ b[i]);
        a[i] ^= x;
        b[i] ^= x;
    }
}

/* little-endian byte load/store into a 51-bit-limb field element */
static void fe_from_bytes(fe out, const uint8_t in[32])
{
    uint64_t w[4];
    for (int i = 0; i < 4; i++) {
        w[i] = 0;
        for (int j = 0; j < 8; j++)
            w[i] |= (uint64_t)in[i * 8 + j] << (8 * j);
    }
    /* top byte (index 31) has its high bit already masked by caller */
    out[0] = w[0] & MASK51;
    out[1] = ((w[0] >> 51) | (w[1] << 13)) & MASK51;
    out[2] = ((w[1] >> 38) | (w[2] << 26)) & MASK51;
    out[3] = ((w[2] >> 25) | (w[3] << 39)) & MASK51;
    out[4] = (w[3] >> 12) & MASK51;
}

static void fe_to_bytes(uint8_t out[32], fe a)
{
    fe_reduce(a);

    uint64_t w0 = a[0] | (a[1] << 51);
    uint64_t w1 = (a[1] >> 13) | (a[2] << 38);
    uint64_t w2 = (a[2] >> 26) | (a[3] << 25);
    uint64_t w3 = (a[3] >> 39) | (a[4] << 12);

    uint64_t w[4] = { w0, w1, w2, w3 };
    for (int i = 0; i < 4; i++)
        for (int j = 0; j < 8; j++)
            out[i * 8 + j] = (uint8_t)(w[i] >> (8 * j));
}

/* scalar multiplication: out = scalar * point, via the Montgomery ladder */
static void x25519_core(uint8_t out[32], const uint8_t scalar[32], const uint8_t point[32])
{
    uint8_t e[32];
    memcpy(e, scalar, 32);
    e[0] &= 248;
    e[31] &= 127;
    e[31] |= 64;

    uint8_t clamped_point[32];
    memcpy(clamped_point, point, 32);
    clamped_point[31] &= 127;   /* mask top bit of the u-coordinate (RFC 7748) */

    fe x1;
    fe_from_bytes(x1, clamped_point);

    fe x2 = {1, 0, 0, 0, 0};
    fe z2 = {0, 0, 0, 0, 0};
    fe x3, z3;
    memcpy(x3, x1, sizeof(fe));
    z3[0] = 1; z3[1] = z3[2] = z3[3] = z3[4] = 0;

    uint64_t swap = 0;

    for (int pos = 254; pos >= 0; pos--) {
        uint64_t bit = (e[pos / 8] >> (pos % 8)) & 1;
        swap ^= bit;
        fe_cswap(x2, x3, swap);
        fe_cswap(z2, z3, swap);
        swap = bit;

        fe A, AA, B, BB, E, C, D, DA, CB;

        fe_add(A, x2, z2);
        fe_reduce(A);
        fe_sqr(AA, A);

        fe_sub(B, x2, z2);
        fe_reduce(B);
        fe_sqr(BB, B);

        fe_sub(E, AA, BB);
        fe_reduce(E);

        fe_add(C, x3, z3);
        fe_reduce(C);
        fe_sub(D, x3, z3);
        fe_reduce(D);

        fe_mul(DA, D, A);
        fe_mul(CB, C, B);

        fe_add(x3, DA, CB);
        fe_reduce(x3);
        fe_sqr(x3, x3);

        fe_sub(z3, DA, CB);
        fe_reduce(z3);
        fe_sqr(z3, z3);
        fe_mul(z3, x1, z3);

        fe_mul(x2, AA, BB);

        fe_mul121665(z2, E);
        fe_add(z2, AA, z2);
        fe_reduce(z2);
        fe_mul(z2, E, z2);
    }

    fe_cswap(x2, x3, swap);
    fe_cswap(z2, z3, swap);

    fe zinv;
    fe_invert(zinv, z2);
    fe result;
    fe_mul(result, x2, zinv);

    fe_to_bytes(out, result);
}

void x25519(uint8_t out[32], const uint8_t scalar[32], const uint8_t point[32])
{
    x25519_core(out, scalar, point);
}

void x25519_base(uint8_t out[32], const uint8_t scalar[32])
{
    static const uint8_t base[32] = { 9, 0 };
    x25519_core(out, scalar, base);
}
