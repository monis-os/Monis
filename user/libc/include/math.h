#ifndef _MATH_H
#define _MATH_H

/*
 * Minimal freestanding math library for Monis user space.
 * SSE2 only (no SSE4.1 ROUNDSD - QEMU's default CPU model lacks it), so
 * floor/ceil/trunc/round are implemented with manual bit manipulation
 * rather than the roundsd instruction.
 *
 * Accuracy target: a few ULP for the transcendental functions (sin, cos,
 * tan, atan, atan2, asin, acos, exp, log, log2, log10, pow, hypot). This
 * is sufficient for NetSurf's layout and graphics use, not for numerical
 * code that needs correctly-rounded results.
 */

#ifdef __cplusplus
extern "C" {
#endif

/* ---- special value macros -------------------------------------------- */

#define HUGE_VAL    (__builtin_huge_val())
#define HUGE_VALF   (__builtin_huge_valf())
#define INFINITY    (__builtin_inff())
#define NAN         (__builtin_nanf(""))

#define M_E         2.71828182845904523536
#define M_LOG2E     1.44269504088896340736
#define M_LOG10E    0.434294481903251827651
#define M_LN2       0.693147180559945309417
#define M_LN10      2.30258509299404568402
#define M_PI        3.14159265358979323846
#define M_PI_2      1.57079632679489661923
#define M_PI_4      0.785398163397448309616
#define M_1_PI      0.318309886183790671538
#define M_2_PI      0.636619772367581343076
#define M_SQRT2     1.41421356237309504880
#define M_SQRT1_2   0.707106781186547524401

#define isnan(x)      __builtin_isnan(x)
#define isinf(x)      __builtin_isinf(x)
#define isfinite(x)   __builtin_isfinite(x)
#define signbit(x)    __builtin_signbit(x)

/* ---- double precision -------------------------------------------------- */

double floor(double x);
double ceil(double x);
double trunc(double x);
double round(double x);
long   lround(double x);
double fabs(double x);
double fmod(double x, double y);
double sqrt(double x);
double pow(double x, double y);
double exp(double x);
double log(double x);
double log10(double x);
double log2(double x);
double sin(double x);
double cos(double x);
double tan(double x);
double atan(double x);
double atan2(double y, double x);
double asin(double x);
double acos(double x);
double hypot(double x, double y);
double modf(double x, double *iptr);
double frexp(double x, int *exp);
double ldexp(double x, int exp);
double fmin(double x, double y);
double fmax(double x, double y);
double copysign(double x, double y);

/* ---- single precision --------------------------------------------------- */

float floorf(float x);
float ceilf(float x);
float truncf(float x);
float roundf(float x);
long  lroundf(float x);
float fabsf(float x);
float fmodf(float x, float y);
float sqrtf(float x);
float powf(float x, float y);
float expf(float x);
float logf(float x);
float log10f(float x);
float log2f(float x);
float sinf(float x);
float cosf(float x);
float tanf(float x);
float atanf(float x);
float atan2f(float y, float x);
float asinf(float x);
float acosf(float x);
float hypotf(float x, float y);
float modff(float x, float *iptr);
float frexpf(float x, int *exp);
float ldexpf(float x, int exp);
float fminf(float x, float y);
float fmaxf(float x, float y);
float copysignf(float x, float y);

#ifdef __cplusplus
}
#endif

#endif
