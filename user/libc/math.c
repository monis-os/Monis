/*
 * Minimal freestanding math library for Monis user space.
 *
 * floor/ceil/trunc/round/fabs/copysign/modf/frexp use direct IEEE-754 bit
 * manipulation (correct for negatives, |x| >= 2^52, NaN, +-Inf and -0.0).
 * sqrt uses the SSE2 sqrtsd/sqrtss instructions directly (no SSE4.1 - the
 * QEMU default CPU model does not have it).
 * The transcendental functions (exp/log/log2/log10/pow/sin/cos/tan/atan/
 * atan2/asin/acos/hypot) use argument reduction plus Taylor/series
 * approximations. They are not correctly-rounded, but stay within a few
 * ULP over their domain, which is enough for NetSurf's layout/graphics use.
 *
 * The float (`f`-suffixed) entry points, other than sqrtf, are implemented
 * by promoting to double and demoting the result: double has 52 mantissa
 * bits, more than enough to represent the exact rounding of any float
 * result for these functions, so this is both simple and accurate.
 */

#include <math.h>
#include <stdint.h>

/* ---- bit-level helpers -------------------------------------------------- */

typedef union { double d; uint64_t u; } d_bits;
typedef union { float f; uint32_t u; } f_bits;

/* ---- fabs / copysign / fmin / fmax -------------------------------------- */

double fabs(double x)
{
    d_bits v = { .d = x };
    v.u &= 0x7fffffffffffffffULL;
    return v.d;
}

double copysign(double x, double y)
{
    d_bits vx = { .d = x }, vy = { .d = y };
    vx.u = (vx.u & 0x7fffffffffffffffULL) | (vy.u & 0x8000000000000000ULL);
    return vx.d;
}

double fmin(double x, double y)
{
    if (isnan(x)) return y;
    if (isnan(y)) return x;
    return x < y ? x : y;
}

double fmax(double x, double y)
{
    if (isnan(x)) return y;
    if (isnan(y)) return x;
    return x > y ? x : y;
}

/* ---- floor / ceil / trunc / round ---------------------------------------- */

double floor(double x)
{
    d_bits u = { .d = x };
    int e = (int)((u.u >> 52) & 0x7ff) - 0x3ff;
    uint64_t m;

    if (e >= 52)
        return x; /* integral, NaN or Inf */
    if (e >= 0) {
        m = 0x000fffffffffffffULL >> e;
        if ((u.u & m) == 0)
            return x;
        if (u.u >> 63)
            u.u += m;
        u.u &= ~m;
    } else {
        if ((u.u >> 63) == 0)
            u.u = 0; /* 0 <= x < 1 -> +0 */
        else if ((u.u << 1) != 0)
            u.d = -1.0; /* -1 < x < 0 -> -1 (but -0.0 stays -0.0) */
    }
    return u.d;
}

double ceil(double x)
{
    d_bits u = { .d = x };
    int e = (int)((u.u >> 52) & 0x7ff) - 0x3ff;
    uint64_t m;

    if (e >= 52)
        return x;
    if (e >= 0) {
        m = 0x000fffffffffffffULL >> e;
        if ((u.u & m) == 0)
            return x;
        if ((u.u >> 63) == 0)
            u.u += m;
        u.u &= ~m;
    } else {
        if (u.u >> 63)
            u.d = -0.0;
        else if ((u.u << 1) != 0)
            u.d = 1.0;
    }
    return u.d;
}

double trunc(double x)
{
    d_bits u = { .d = x };
    int e = (int)((u.u >> 52) & 0x7ff) - 0x3ff + 12;
    uint64_t m;

    if (e >= 52 + 12)
        return x;
    if (e < 12)
        e = 1;
    m = (uint64_t)-1 >> e;
    if ((u.u & m) == 0)
        return x;
    u.u &= ~m;
    return u.d;
}

double round(double x)
{
    d_bits u = { .d = x };
    int e = (u.u >> 52) & 0x7ff;
    double y, ax = x;
    int neg = (int)(u.u >> 63);

    if (e >= 0x3ff + 52)
        return x; /* integral, NaN or Inf */
    if (neg)
        ax = -x;
    if (e < 0x3ff - 1) {
        /* |x| < 0.5 */
        return neg ? -0.0 * 1.0 : 0.0 * ax;
    }
    y = (ax + 0x1p52) - 0x1p52; /* round-to-nearest-even at integer boundary */
    if (y < ax) {
        if (ax - y >= 0.5)
            y += 1.0;
    } else if (y - ax > 0.5) {
        y -= 1.0;
    }
    return neg ? -y : y;
}

long lround(double x)
{
    return (long)round(x);
}

/* ---- fmod ----------------------------------------------------------------- */

double fmod(double x, double y)
{
    d_bits ux = { .d = x }, uy = { .d = y };
    int ex = (int)((ux.u >> 52) & 0x7ff);
    int ey = (int)((uy.u >> 52) & 0x7ff);
    int sx = (int)(ux.u >> 63);
    uint64_t i;

    if ((uy.u << 1) == 0 || isnan(y) || ex == 0x7ff)
        return (x * y) / (x * y);
    if ((ux.u << 1) <= (uy.u << 1)) {
        if ((ux.u << 1) == (uy.u << 1))
            return 0 * x;
        return x;
    }

    if (!ex) {
        for (i = ux.u << 12; (i >> 63) == 0; ex--, i <<= 1)
            ;
        ux.u <<= -ex + 1;
    } else {
        ux.u &= (uint64_t)-1 >> 12;
        ux.u |= 1ULL << 52;
    }
    if (!ey) {
        for (i = uy.u << 12; (i >> 63) == 0; ey--, i <<= 1)
            ;
        uy.u <<= -ey + 1;
    } else {
        uy.u &= (uint64_t)-1 >> 12;
        uy.u |= 1ULL << 52;
    }

    for (; ex > ey; ex--) {
        i = ux.u - uy.u;
        if ((i >> 63) == 0) {
            if (i == 0)
                return 0 * x;
            ux.u = i;
        }
        ux.u <<= 1;
    }
    i = ux.u - uy.u;
    if ((i >> 63) == 0) {
        if (i == 0)
            return 0 * x;
        ux.u = i;
    }
    for (; (ux.u >> 52) == 0; ux.u <<= 1, ex--)
        ;

    if (ex > 0) {
        ux.u -= 1ULL << 52;
        ux.u |= (uint64_t)ex << 52;
    } else {
        ux.u >>= -ex + 1;
    }
    ux.u |= (uint64_t)sx << 63;
    return ux.d;
}

/* ---- sqrt ------------------------------------------------------------------ */

double sqrt(double x)
{
    double r;
    __asm__ __volatile__("sqrtsd %1, %0" : "=x"(r) : "x"(x));
    return r;
}

float sqrtf(float x)
{
    float r;
    __asm__ __volatile__("sqrtss %1, %0" : "=x"(r) : "x"(x));
    return r;
}

/* ---- modf / frexp / ldexp --------------------------------------------------- */

double modf(double x, double *iptr)
{
    if (isinf(x)) {
        *iptr = x;
        return copysign(0.0, x);
    }
    double ip = trunc(x);
    *iptr = ip;
    if (isnan(x))
        return x;
    return copysign(x - ip, x);
}

double frexp(double x, int *e)
{
    d_bits y = { .d = x };
    int ee = (int)((y.u >> 52) & 0x7ff);

    if (!ee) {
        if (x != 0.0) {
            d_bits scaled = { .d = x * 0x1p64 };
            int ee2 = (int)((scaled.u >> 52) & 0x7ff);
            *e = ee2 - 0x3fe - 64;
            scaled.u &= 0x800fffffffffffffULL;
            scaled.u |= 0x3fe0000000000000ULL;
            return scaled.d;
        }
        *e = 0;
        return x;
    } else if (ee == 0x7ff) {
        *e = 0;
        return x;
    }

    *e = ee - 0x3fe;
    y.u &= 0x800fffffffffffffULL;
    y.u |= 0x3fe0000000000000ULL;
    return y.d;
}

double ldexp(double x, int e)
{
    if (e > 1023) {
        x *= 0x1p1023;
        e -= 1023;
        if (e > 1023) {
            x *= 0x1p1023;
            e -= 1023;
            if (e > 1023)
                e = 1023;
        }
    } else if (e < -1022) {
        x *= 0x1p-1022;
        e += 1022;
        if (e < -1022) {
            x *= 0x1p-1022;
            e += 1022;
            if (e < -1022)
                e = -1022;
        }
    }
    d_bits scale = { .u = (uint64_t)(e + 1023) << 52 };
    return x * scale.d;
}

/* ---- exp / log / log2 / log10 / pow ------------------------------------------ */

double exp(double x)
{
    if (isnan(x))
        return x;
    if (x > 709.78)
        return HUGE_VAL;
    if (x < -745.13)
        return 0.0;

    double kf = round(x * M_LOG2E);
    int k = (int)kf;
    double r = x - kf * M_LN2;

    /* Taylor series for exp(r), |r| <= ln2/2 ~= 0.3466 */
    double term = 1.0, sum = 1.0;
    for (int n = 1; n <= 17; n++) {
        term *= r / n;
        sum += term;
    }

    return ldexp(sum, k);
}

double log(double x)
{
    if (isnan(x) || x < 0.0)
        return NAN;
    if (x == 0.0)
        return -HUGE_VAL;
    if (isinf(x))
        return x;

    int e;
    double m = frexp(x, &e); /* x = m * 2^e, 0.5 <= m < 1 */
    /* bring m into [sqrt(2)/2, sqrt(2)) for faster series convergence */
    if (m < M_SQRT1_2) {
        m *= 2.0;
        e -= 1;
    }

    double y = (m - 1.0) / (m + 1.0);
    double y2 = y * y;
    double term = y, sum = 0.0;
    for (int n = 1; n <= 15; n += 2) {
        sum += term / n;
        term *= y2;
    }
    return (double)e * M_LN2 + 2.0 * sum;
}

double log2(double x)
{
    return log(x) * M_LOG2E;
}

double log10(double x)
{
    return log(x) * M_LOG10E;
}

double pow(double x, double y)
{
    if (y == 0.0)
        return 1.0;
    if (isnan(x) || isnan(y))
        return NAN;
    if (x == 0.0) {
        if (y < 0.0)
            return HUGE_VAL;
        return 0.0;
    }

    double ay = fabs(y);
    double iy = trunc(ay);
    int y_is_int = (iy == ay) && isfinite(ay);
    int y_is_odd = y_is_int && (fmod(iy, 2.0) != 0.0);

    if (x < 0.0 && !y_is_int)
        return NAN;

    double r = exp(y * log(fabs(x)));
    if (x < 0.0 && y_is_odd)
        r = -r;
    return r;
}

/* ---- sin / cos / tan (range reduction + Taylor kernels) ---------------------- */

/* valid for |r| <= pi/4 */
static double sin_kernel(double r)
{
    double r2 = r * r;
    double term = r, sum = r;
    for (int n = 1; n <= 7; n++) {
        term *= -r2 / ((2 * n) * (2 * n + 1));
        sum += term;
    }
    return sum;
}

static double cos_kernel(double r)
{
    double r2 = r * r;
    double term = 1.0, sum = 1.0;
    for (int n = 1; n <= 7; n++) {
        term *= -r2 / ((2 * n - 1) * (2 * n));
        sum += term;
    }
    return sum;
}

/* reduce x to r in [-pi/4, pi/4] and a quadrant 0..3 */
static double reduce_quadrant(double x, int *quadrant)
{
    double y = x * (2.0 / M_PI);
    double ky = round(y);
    /* (x - ky*pi/2) done in two steps for a bit of extra precision */
    double r = x - ky * 1.5707963267341256;
    r -= ky * 6.077100506506192e-11;
    r -= ky * 4.984695244098926e-19;
    long k = (long)ky;
    *quadrant = (int)(((k % 4) + 4) % 4);
    return r;
}

double sin(double x)
{
    if (isnan(x) || isinf(x))
        return NAN;
    int q;
    double r = reduce_quadrant(x, &q);
    switch (q) {
    case 0: return sin_kernel(r);
    case 1: return cos_kernel(r);
    case 2: return -sin_kernel(r);
    default: return -cos_kernel(r);
    }
}

double cos(double x)
{
    if (isnan(x) || isinf(x))
        return NAN;
    int q;
    double r = reduce_quadrant(x, &q);
    switch (q) {
    case 0: return cos_kernel(r);
    case 1: return -sin_kernel(r);
    case 2: return -cos_kernel(r);
    default: return sin_kernel(r);
    }
}

double tan(double x)
{
    if (isnan(x) || isinf(x))
        return NAN;
    int q;
    double r = reduce_quadrant(x, &q);
    double s, c;
    switch (q) {
    case 0: s = sin_kernel(r); c = cos_kernel(r); break;
    case 1: s = cos_kernel(r); c = -sin_kernel(r); break;
    case 2: s = -sin_kernel(r); c = -cos_kernel(r); break;
    default: s = -cos_kernel(r); c = sin_kernel(r); break;
    }
    return s / c;
}

/* ---- atan / atan2 / asin / acos / hypot --------------------------------------- */

/* Taylor series for atan, valid (and fast-converging) for |t| small */
static double atan_series(double t)
{
    double t2 = t * t;
    double term = t, sum = t;
    for (int n = 1; n <= 12; n++) {
        term *= -t2;
        sum += term / (2 * n + 1);
    }
    return sum;
}

double atan(double x)
{
    if (isnan(x))
        return x;
    int neg = x < 0.0;
    double ax = neg ? -x : x;

    int recip = ax > 1.0;
    if (recip)
        ax = 1.0 / ax;

    /* half-angle reduction: atan(a) = 2*atan(a/(1+sqrt(1+a^2))) */
    double a1 = ax / (1.0 + sqrt(1.0 + ax * ax));
    double a2 = a1 / (1.0 + sqrt(1.0 + a1 * a1));
    double r = 4.0 * atan_series(a2);

    if (recip)
        r = M_PI_2 - r;
    return neg ? -r : r;
}

double atan2(double y, double x)
{
    if (isnan(x) || isnan(y))
        return NAN;
    if (x > 0.0)
        return atan(y / x);
    if (x < 0.0)
        return y >= 0.0 ? atan(y / x) + M_PI : atan(y / x) - M_PI;
    /* x == 0 */
    if (y > 0.0)
        return M_PI_2;
    if (y < 0.0)
        return -M_PI_2;
    return 0.0; /* x==0, y==0 */
}

double asin(double x)
{
    if (isnan(x) || x < -1.0 || x > 1.0)
        return NAN;
    if (x == 1.0)
        return M_PI_2;
    if (x == -1.0)
        return -M_PI_2;
    return atan2(x, sqrt((1.0 - x) * (1.0 + x)));
}

double acos(double x)
{
    if (isnan(x) || x < -1.0 || x > 1.0)
        return NAN;
    return M_PI_2 - asin(x);
}

double hypot(double x, double y)
{
    double a = fabs(x), b = fabs(y);
    if (isinf(a) || isinf(b))
        return HUGE_VAL;
    if (a < b) { double t = a; a = b; b = t; }
    if (a == 0.0)
        return 0.0;
    double r = b / a;
    return a * sqrt(1.0 + r * r);
}

/* ---- float wrappers (promote to double, demote result) ------------------------ */

float floorf(float x)     { return (float)floor((double)x); }
float ceilf(float x)      { return (float)ceil((double)x); }
float truncf(float x)     { return (float)trunc((double)x); }
float roundf(float x)     { return (float)round((double)x); }
long  lroundf(float x)    { return (long)round((double)x); }
float fabsf(float x)      { return (float)fabs((double)x); }
float fmodf(float x, float y) { return (float)fmod((double)x, (double)y); }
float powf(float x, float y)  { return (float)pow((double)x, (double)y); }
float expf(float x)       { return (float)exp((double)x); }
float logf(float x)       { return (float)log((double)x); }
float log10f(float x)     { return (float)log10((double)x); }
float log2f(float x)      { return (float)log2((double)x); }
float sinf(float x)       { return (float)sin((double)x); }
float cosf(float x)       { return (float)cos((double)x); }
float tanf(float x)       { return (float)tan((double)x); }
float atanf(float x)      { return (float)atan((double)x); }
float atan2f(float y, float x) { return (float)atan2((double)y, (double)x); }
float asinf(float x)      { return (float)asin((double)x); }
float acosf(float x)      { return (float)acos((double)x); }
float hypotf(float x, float y) { return (float)hypot((double)x, (double)y); }
float modff(float x, float *iptr)
{
    double di;
    float r = (float)modf((double)x, &di);
    *iptr = (float)di;
    return r;
}
float frexpf(float x, int *e) { return (float)frexp((double)x, e); }
float ldexpf(float x, int e)  { return (float)ldexp((double)x, e); }
float fminf(float x, float y) { return (float)fmin((double)x, (double)y); }
float fmaxf(float x, float y) { return (float)fmax((double)x, (double)y); }
float copysignf(float x, float y) { return (float)copysign((double)x, (double)y); }
