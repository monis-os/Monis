/* The formatting core of printf: vsnprintf, snprintf, vsprintf, sprintf.
 * Supports flags - + space 0 #, width/precision (numbers or *), length
 * modifiers hh h l ll z j t L, and d i u o x X c s p % f F e E g G. */
#include <stdio.h>
#include <stdarg.h>
#include <stddef.h>
#include <stdint.h>
#include <string.h>
#include <stdbool.h>

#define MAX_PREC 120

struct out {
    char *buf;
    size_t cap, len;
};

struct spec {
    bool left, plus, space, zero, alt;
    int width, prec;
};

static void put(struct out *o, char c)
{
    if (o->len + 1 < o->cap)
        o->buf[o->len] = c;
    o->len++;
}

static void pad(struct out *o, char c, int n)
{
    while (n-- > 0)
        put(o, c);
}

static void put_n(struct out *o, const char *s, size_t n)
{
    for (size_t i = 0; i < n; i++)
        put(o, s[i]);
}

/* prefix (sign, 0x), then zeros, then body, all padded to the field width */
static void emit(struct out *o, const struct spec *s, const char *prefix, const char *body,
                 size_t blen, int zeros, bool allow_zero_pad)
{
    size_t pl = strlen(prefix);
    int total = (int)(pl + blen) + zeros;
    if (allow_zero_pad && s->zero && !s->left && total < s->width) {
        zeros += s->width - total;
        total = s->width;
    }
    if (!s->left)
        pad(o, ' ', s->width - total);
    put_n(o, prefix, pl);
    pad(o, '0', zeros);
    put_n(o, body, blen);
    if (s->left)
        pad(o, ' ', s->width - total);
}

static void fmt_int(struct out *o, const struct spec *s, uint64_t v, bool neg, bool is_signed,
                    unsigned base, bool upper)
{
    const char *dig = upper ? "0123456789ABCDEF" : "0123456789abcdef";
    char tmp[32], body[32];
    int n = 0;
    uint64_t orig = v;
    while (v) {
        tmp[n++] = dig[v % base];
        v /= base;
    }
    if (orig == 0 && s->prec != 0)
        tmp[n++] = '0';
    for (int i = 0; i < n; i++)
        body[i] = tmp[n - 1 - i];

    int zeros = s->prec > n ? s->prec - n : 0;
    char prefix[4];
    int pl = 0;
    if (is_signed) {
        if (neg) prefix[pl++] = '-';
        else if (s->plus) prefix[pl++] = '+';
        else if (s->space) prefix[pl++] = ' ';
    }
    if (s->alt && base == 16 && orig != 0) {
        prefix[pl++] = '0';
        prefix[pl++] = upper ? 'X' : 'x';
    }
    if (s->alt && base == 8 && zeros == 0 && (n == 0 || body[0] != '0'))
        zeros = 1;
    prefix[pl] = 0;
    emit(o, s, prefix, body, (size_t)n, zeros, s->prec < 0);
}

/* ---- floating point ---- */

static bool is_neg(double v)
{
    union { double d; uint64_t u; } x = { v };
    return x.u >> 63;
}

static bool is_nan(double v)
{
    return v != v;
}

static bool is_inf(double v)
{
    return !is_nan(v) && (v - v) != 0.0;
}

/* n significant digits of v (> 0), rounded; *exp = decimal exponent of the first digit. */
static void get_digits(double v, int n, char *dig, int *exp)
{
    int real = n > 17 ? 17 : n;
    int e = 0;
    if (v == 0.0) {
        memset(dig, '0', (size_t)n);
        *exp = 0;
        return;
    }
    while (v >= 1e32) { v /= 1e32; e += 32; }
    while (v >= 10.0) { v /= 10.0; e++; }
    while (v < 1e-32) { v *= 1e32; e -= 32; }
    while (v < 1.0)   { v *= 10.0; e--; }
    for (int i = 0; i < real; i++) {
        int d = (int)v;
        if (d < 0) d = 0;
        if (d > 9) d = 9;
        dig[i] = (char)('0' + d);
        v = (v - d) * 10.0;
    }
    if (v >= 5.0) {
        int i = real - 1;
        while (i >= 0 && dig[i] == '9')
            dig[i--] = '0';
        if (i >= 0) {
            dig[i]++;
        } else {
            memmove(dig + 1, dig, (size_t)real - 1);
            dig[0] = '1';
            e++;
        }
    }
    for (int i = real; i < n; i++)
        dig[i] = '0';
    *exp = e;
}

static int exp10_of(double v)
{
    int e = 0;
    while (v >= 1e32) { v /= 1e32; e += 32; }
    while (v >= 10.0) { v /= 10.0; e++; }
    while (v < 1e-32) { v *= 1e32; e -= 32; }
    while (v < 1.0)   { v *= 10.0; e--; }
    return e;
}

/* %f body for v >= 0 */
static size_t body_f(double v, int prec, bool alt, char *body)
{
    size_t b = 0;
    char dig[400];
    int cnt, e;
    if (v == 0.0) {
        cnt = 1;
        dig[0] = '0';
        e = 0;
    } else {
        int e0 = exp10_of(v);
        cnt = e0 + 1 + prec;
        if (cnt <= 0) {
            /* Everything is below the last printed digit: rounds to 0 or to one unit. */
            double scaled = v;
            for (int i = 0; i < prec; i++)
                scaled *= 10.0;
            cnt = 1;
            e = -prec;
            dig[0] = scaled >= 0.5 ? '1' : '0';
            if (dig[0] == '0')
                e = 0;
        } else {
            if (cnt > (int)sizeof dig)
                cnt = (int)sizeof dig;
            get_digits(v, cnt, dig, &e);
        }
    }
    if (e < 0) {
        body[b++] = '0';
    } else {
        for (int i = 0; i <= e; i++)
            body[b++] = i < cnt ? dig[i] : '0';
    }
    if (prec > 0 || alt)
        body[b++] = '.';
    for (int k = 1; k <= prec; k++) {
        int idx = e + k;
        body[b++] = (idx >= 0 && idx < cnt) ? dig[idx] : '0';
    }
    return b;
}

/* %e body for v >= 0 */
static size_t body_e(double v, int prec, bool alt, bool upper, char *body)
{
    size_t b = 0;
    char dig[MAX_PREC + 2];
    int e;
    get_digits(v, prec + 1, dig, &e);
    body[b++] = dig[0];
    if (prec > 0 || alt)
        body[b++] = '.';
    for (int i = 1; i <= prec; i++)
        body[b++] = dig[i];
    body[b++] = upper ? 'E' : 'e';
    body[b++] = e < 0 ? '-' : '+';
    int ae = e < 0 ? -e : e;
    if (ae >= 100)
        body[b++] = (char)('0' + ae / 100);
    body[b++] = (char)('0' + ae / 10 % 10);
    body[b++] = (char)('0' + ae % 10);
    return b;
}

/* removes trailing zeros (and a trailing '.') from the fraction part */
static size_t strip_zeros(char *body, size_t len)
{
    char *dot = memchr(body, '.', len);
    if (!dot)
        return len;
    size_t exp_at = len;
    for (size_t i = 0; i < len; i++)
        if (body[i] == 'e' || body[i] == 'E') {
            exp_at = i;
            break;
        }
    size_t end = exp_at;
    while (end > (size_t)(dot - body) + 1 && body[end - 1] == '0')
        end--;
    if (end == (size_t)(dot - body) + 1)
        end--;
    memmove(body + end, body + exp_at, len - exp_at);
    return end + (len - exp_at);
}

static void fmt_float(struct out *o, const struct spec *s, double v, char conv)
{
    bool upper = conv == 'F' || conv == 'E' || conv == 'G';
    char lc = (char)(conv | 0x20);
    bool neg = is_neg(v);
    if (neg)
        v = -v;
    char prefix[2] = { 0, 0 };
    if (neg) prefix[0] = '-';
    else if (s->plus) prefix[0] = '+';
    else if (s->space) prefix[0] = ' ';

    if (is_nan(v) || is_inf(v)) {
        const char *t = is_nan(v) ? (upper ? "NAN" : "nan") : (upper ? "INF" : "inf");
        emit(o, s, prefix, t, 3, 0, false);
        return;
    }

    int prec = s->prec < 0 ? 6 : s->prec;
    if (prec > MAX_PREC)
        prec = MAX_PREC;
    static char body[520];
    size_t len;

    if (lc == 'f') {
        len = body_f(v, prec, s->alt, body);
    } else if (lc == 'e') {
        len = body_e(v, prec, s->alt, upper, body);
    } else {
        int p = prec == 0 ? 1 : prec;
        int x = 0;
        if (v != 0.0) {
            char dig[MAX_PREC + 2];
            get_digits(v, p > 17 ? 17 : p, dig, &x);
        }
        if (p > x && x >= -4)
            len = body_f(v, p - 1 - x, s->alt, body);
        else
            len = body_e(v, p - 1, s->alt, upper, body);
        if (!s->alt)
            len = strip_zeros(body, len);
    }
    emit(o, s, prefix, body, len, 0, true);
}

int vsnprintf(char *buf, size_t cap, const char *fmt, va_list ap)
{
    struct out o = { buf, cap, 0 };

    for (; *fmt; fmt++) {
        if (*fmt != '%') {
            put(&o, *fmt);
            continue;
        }
        fmt++;
        struct spec s = { false, false, false, false, false, 0, -1 };
        for (;; fmt++) {
            if (*fmt == '-') s.left = true;
            else if (*fmt == '+') s.plus = true;
            else if (*fmt == ' ') s.space = true;
            else if (*fmt == '0') s.zero = true;
            else if (*fmt == '#') s.alt = true;
            else break;
        }
        if (*fmt == '*') {
            s.width = va_arg(ap, int);
            if (s.width < 0) {
                s.left = true;
                s.width = -s.width;
            }
            fmt++;
        } else {
            while (*fmt >= '0' && *fmt <= '9')
                s.width = s.width * 10 + (*fmt++ - '0');
        }
        if (*fmt == '.') {
            fmt++;
            s.prec = 0;
            if (*fmt == '*') {
                s.prec = va_arg(ap, int);
                if (s.prec < 0)
                    s.prec = -1;
                fmt++;
            } else {
                while (*fmt >= '0' && *fmt <= '9')
                    s.prec = s.prec * 10 + (*fmt++ - '0');
            }
        }

        int size = 0;             /* -2 hh, -1 h, 0 int, 1 long, 2 long long/size_t/intmax, 3 long double */
        for (;; fmt++) {
            if (*fmt == 'h') size = size == -1 ? -2 : -1;
            else if (*fmt == 'l') size = size == 1 ? 2 : 1;
            else if (*fmt == 'z' || *fmt == 'j' || *fmt == 't') size = 2;
            else if (*fmt == 'L') size = 3;
            else break;
        }

        char conv = *fmt;
        switch (conv) {
        case 'd':
        case 'i': {
            int64_t v;
            if (size >= 1 && size <= 2) v = va_arg(ap, long long);
            else v = va_arg(ap, int);
            if (size == -1) v = (short)v;
            if (size == -2) v = (signed char)v;
            fmt_int(&o, &s, v < 0 ? (uint64_t)0 - (uint64_t)v : (uint64_t)v, v < 0, true, 10, false);
            break;
        }
        case 'u':
        case 'o':
        case 'x':
        case 'X': {
            uint64_t v;
            if (size >= 1 && size <= 2) v = va_arg(ap, unsigned long long);
            else v = va_arg(ap, unsigned int);
            if (size == -1) v = (unsigned short)v;
            if (size == -2) v = (unsigned char)v;
            unsigned base = conv == 'u' ? 10 : conv == 'o' ? 8 : 16;
            fmt_int(&o, &s, v, false, false, base, conv == 'X');
            break;
        }
        case 'p': {
            uint64_t v = (uint64_t)(uintptr_t)va_arg(ap, void *);
            s.alt = true;
            fmt_int(&o, &s, v, false, false, 16, false);
            if (v == 0 && s.prec != 0) {
                /* "0x0" style for NULL is friendlier than a bare 0 */
            }
            break;
        }
        case 'c': {
            char c = (char)va_arg(ap, int);
            emit(&o, &s, "", &c, 1, 0, false);
            break;
        }
        case 's': {
            const char *str = va_arg(ap, const char *);
            if (!str)
                str = "(null)";
            size_t len = s.prec >= 0 ? strnlen(str, (size_t)s.prec) : strlen(str);
            emit(&o, &s, "", str, len, 0, false);
            break;
        }
        case 'f':
        case 'F':
        case 'e':
        case 'E':
        case 'g':
        case 'G': {
            double v = size == 3 ? (double)va_arg(ap, long double) : va_arg(ap, double);
            fmt_float(&o, &s, v, conv);
            break;
        }
        case 'n':
            (void)va_arg(ap, int *);
            break;
        case '%':
            put(&o, '%');
            break;
        case '\0':
            fmt--;
            break;
        default:
            put(&o, '%');
            put(&o, conv);
            break;
        }
    }
    if (cap)
        buf[o.len < cap ? o.len : cap - 1] = 0;
    return (int)o.len;
}

int snprintf(char *buf, size_t n, const char *fmt, ...)
{
    va_list ap;
    va_start(ap, fmt);
    int r = vsnprintf(buf, n, fmt, ap);
    va_end(ap);
    return r;
}

int vsprintf(char *buf, const char *fmt, va_list ap)
{
    return vsnprintf(buf, (size_t)-1 / 2, fmt, ap);
}

int sprintf(char *buf, const char *fmt, ...)
{
    va_list ap;
    va_start(ap, fmt);
    int r = vsprintf(buf, fmt, ap);
    va_end(ap);
    return r;
}
