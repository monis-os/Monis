/* calc: a calculator. Operators + - * / % ^, parentheses, functions
 * sqrt sin cos tan abs ln log exp floor ceil round, constants pi e,
 * and 'ans' (the previous result).  calc "1+2*3"  or run it for a prompt. */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <ctype.h>
#include <stdbool.h>
#include <stdint.h>
#include <unistd.h>
#include <monis/i18n.h>

static const double PI = 3.14159265358979323846;
static const double LN2 = 0.69314718055994530942;

static const char *p;
static bool failed;
static char failmsg[80];
static double ans;

/* ---- a little math library (Monis has no libm) ---- */

static double nan_value(void)
{
    union { uint64_t u; double d; } v = { 0x7FF8000000000000ULL };
    return v.d;
}

static double inf_value(void)
{
    union { uint64_t u; double d; } v = { 0x7FF0000000000000ULL };
    return v.d;
}

static double m_abs(double x) { return x < 0 ? -x : x; }

static double m_sqrt(double x)
{
    double r;
    __asm__("sqrtsd %1, %0" : "=x"(r) : "x"(x));
    return r;
}

static double m_floor(double x)
{
    if (x != x || m_abs(x) >= 4.5e15)
        return x;
    double t = (double)(int64_t)x;
    return t > x ? t - 1.0 : t;
}

static double m_ceil(double x)
{
    double f = m_floor(x);
    return f < x ? f + 1.0 : f;
}

static double m_scale2(double x, int k)
{
    while (k > 60) { x *= 1152921504606846976.0; k -= 60; }
    while (k < -60) { x /= 1152921504606846976.0; k += 60; }
    if (k >= 0)
        return x * (double)(1ULL << k);
    return x / (double)(1ULL << -k);
}

static double m_exp(double x)
{
    if (x != x)
        return x;
    if (x > 709.7)
        return inf_value();
    if (x < -745.0)
        return 0.0;
    double kf = m_floor(x / LN2 + 0.5);
    double r = x - kf * LN2;
    double term = 1.0, sum = 1.0;
    for (int n = 1; n < 30; n++) {
        term *= r / n;
        sum += term;
    }
    return m_scale2(sum, (int)kf);
}

static double m_ln(double x)
{
    if (x != x || x < 0)
        return nan_value();
    if (x == 0)
        return -inf_value();
    int e = 0;
    while (x < 1e-300) { x *= 1e300; e -= 997; }     /* 1e300 ~ 2^996.6; corrected below */
    union { double d; uint64_t u; } v = { x };
    int ex = (int)((v.u >> 52) & 0x7FF) - 1023;
    v.u = (v.u & 0x000FFFFFFFFFFFFFULL) | 0x3FF0000000000000ULL;
    double m = v.d;
    if (m > 1.4142135623730951) {
        m /= 2.0;
        ex++;
    }
    double s = (m - 1.0) / (m + 1.0), s2 = s * s, term = s, sum = 0.0;
    for (int n = 1; n < 80; n += 2) {
        sum += term / n;
        term *= s2;
    }
    double result = 2.0 * sum + ex * LN2;
    if (e)
        result -= (double)(-e / 997) * 300.0 * 2.302585092994046;
    return result;
}

static double m_pow(double b, double x)
{
    if (x == m_floor(x) && m_abs(x) < 1e9) {
        int64_t n = (int64_t)x;
        bool neg = n < 0;
        if (neg)
            n = -n;
        double r = 1.0, base = b;
        while (n) {
            if (n & 1)
                r *= base;
            base *= base;
            n >>= 1;
        }
        return neg ? 1.0 / r : r;
    }
    if (b < 0)
        return nan_value();
    if (b == 0)
        return 0.0;
    return m_exp(x * m_ln(b));
}

static double m_sin(double x)
{
    if (x != x || m_abs(x) > 1e15)
        return nan_value();
    x -= 2 * PI * m_floor(x / (2 * PI) + 0.5);
    double term = x, sum = x, x2 = x * x;
    for (int n = 3; n < 40; n += 2) {
        term *= -x2 / ((n - 1) * n);
        sum += term;
    }
    return sum;
}

static double m_cos(double x) { return m_sin(x + PI / 2); }

/* ---- parser: expr := term (+|- term)* ; term := unary (*|/|% unary)* ;
 *               unary := (+|-) unary | power ; power := primary [^ unary] ---- */

static void fail(const char *msg)
{
    if (!failed) {
        failed = true;
        snprintf(failmsg, sizeof failmsg, "%s", msg);
    }
}

static void skip(void)
{
    while (*p == ' ' || *p == '\t')
        p++;
}

static double expr(void);
static double unary(void);

static double number(void)
{
    double v = 0;
    if (p[0] == '0' && (p[1] == 'x' || p[1] == 'X')) {
        p += 2;
        while (isxdigit((unsigned char)*p)) {
            int d = isdigit((unsigned char)*p) ? *p - '0' : (tolower((unsigned char)*p) - 'a' + 10);
            v = v * 16 + d;
            p++;
        }
        return v;
    }
    while (isdigit((unsigned char)*p))
        v = v * 10 + (*p++ - '0');
    if (*p == '.') {
        p++;
        double f = 0.1;
        while (isdigit((unsigned char)*p)) {
            v += (*p++ - '0') * f;
            f *= 0.1;
        }
    }
    if ((*p == 'e' || *p == 'E') && (isdigit((unsigned char)p[1]) ||
        ((p[1] == '-' || p[1] == '+') && isdigit((unsigned char)p[2])))) {
        p++;
        bool neg = *p == '-';
        if (*p == '-' || *p == '+')
            p++;
        int ex = 0;
        while (isdigit((unsigned char)*p))
            ex = ex * 10 + (*p++ - '0');
        v *= m_pow(10.0, neg ? -ex : ex);
    }
    return v;
}

static double call(const char *name, double x)
{
    if (!strcmp(name, "sqrt")) {
        if (x < 0) fail(T("square root of a negative number"));
        return m_sqrt(x);
    }
    if (!strcmp(name, "sin"))   return m_sin(x);
    if (!strcmp(name, "cos"))   return m_cos(x);
    if (!strcmp(name, "tan"))   return m_sin(x) / m_cos(x);
    if (!strcmp(name, "abs"))   return m_abs(x);
    if (!strcmp(name, "exp"))   return m_exp(x);
    if (!strcmp(name, "floor")) return m_floor(x);
    if (!strcmp(name, "ceil"))  return m_ceil(x);
    if (!strcmp(name, "round")) return m_floor(x + 0.5);
    if (!strcmp(name, "ln") || !strcmp(name, "log")) {
        if (x <= 0) fail(T("logarithm of a non-positive number"));
        double r = m_ln(x);
        return !strcmp(name, "log") ? r / 2.302585092994046 : r;
    }
    char msg[64];
    snprintf(msg, sizeof msg, "unknown function '%s'", name);
    fail(msg);
    return 0;
}

static double primary(void)
{
    skip();
    if (*p == '(') {
        p++;
        double v = expr();
        skip();
        if (*p == ')')
            p++;
        else
            fail(T("missing ')'"));
        return v;
    }
    if (isdigit((unsigned char)*p) || *p == '.')
        return number();
    if (isalpha((unsigned char)*p)) {
        char name[16];
        int n = 0;
        while (isalnum((unsigned char)*p) && n < 15)
            name[n++] = (char)tolower((unsigned char)*p++);
        name[n] = 0;
        skip();
        if (*p == '(') {
            p++;
            double arg = expr();
            skip();
            if (*p == ')')
                p++;
            else
                fail(T("missing ')'"));
            return call(name, arg);
        }
        if (!strcmp(name, "pi")) return PI;
        if (!strcmp(name, "e")) return m_exp(1.0);
        if (!strcmp(name, "ans")) return ans;
        char msg[64];
        snprintf(msg, sizeof msg, "unknown name '%s'", name);
        fail(msg);
        return 0;
    }
    if (*p)
        fail(T("unexpected character"));
    else
        fail(T("unexpected end of expression"));
    return 0;
}

static double power(void)
{
    double base = primary();
    skip();
    if (*p == '^') {
        p++;
        return m_pow(base, unary());
    }
    return base;
}

static double unary(void)
{
    skip();
    if (*p == '-') {
        p++;
        return -unary();
    }
    if (*p == '+') {
        p++;
        return unary();
    }
    return power();
}

static double term(void)
{
    double v = unary();
    for (;;) {
        skip();
        char op = *p;
        if (op != '*' && op != '/' && op != '%')
            return v;
        p++;
        double r = unary();
        if (op == '*') {
            v *= r;
        } else if (r == 0) {
            fail(T("division by zero"));
        } else if (op == '/') {
            v /= r;
        } else {
            v -= r * m_floor(v / r);
        }
    }
}

static double expr(void)
{
    double v = term();
    for (;;) {
        skip();
        if (*p == '+') { p++; v += term(); }
        else if (*p == '-') { p++; v -= term(); }
        else return v;
    }
}

static int evaluate(const char *text)
{
    p = text;
    failed = false;
    double v = expr();
    skip();
    if (!failed && *p && *p != '\n')
        fail(T("unexpected input after the expression"));
    if (failed) {
        fprintf(stderr, "\x1b[1;31m%s:\x1b[0m %s\n", T("error"), failmsg);
        return 1;
    }
    ans = v;
    printf("%.15g\n", v);
    return 0;
}

int main(int argc, char **argv)
{
    if (argc > 1) {
        char buf[512] = "";
        for (int i = 1; i < argc; i++) {
            strncat(buf, argv[i], sizeof buf - strlen(buf) - 2);
            strcat(buf, " ");
        }
        return evaluate(buf);
    }
    bool tty = isatty(0);
    if (tty)
        printf("%s", T("calc - type an expression, 'help' or 'quit'.\n"));
    char line[512];
    for (;;) {
        if (tty) {
            printf("\x1b[1;33mcalc>\x1b[0m ");
            fflush(stdout);
        }
        if (!fgets(line, sizeof line, stdin))
            break;
        char *s = line;
        while (*s == ' ')
            s++;
        if (*s == '\n' || !*s)
            continue;
        if (!strncmp(s, "quit", 4) || !strncmp(s, "exit", 4) || !strcmp(s, "q\n"))
            break;
        if (!strncmp(s, "help", 4)) {
            printf(T("operators: + - * / %% ^ ( )   functions: sqrt sin cos tan abs ln log exp\n"
                          "floor ceil round   constants: pi e ans   example: 2^10 + sqrt(2) * pi\n"));
            continue;
        }
        evaluate(s);
    }
    return 0;
}
