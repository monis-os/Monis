/* sscanf / fscanf / vsscanf: a small scanf core shared by both front ends
 * through a getch/ungetch pair, supporting the subset of conversions this
 * libc's callers need: %d %i %u %x %o %s %c %[...] %n %f %lf and the l/ll/h/hh
 * length modifiers on the integer conversions, '*' suppression, and width. */
#include <stdio.h>
#include <stdarg.h>
#include <stdlib.h>
#include <string.h>
#include <ctype.h>

struct scan_src {
    int (*getch)(struct scan_src *);
    void (*ungetch)(struct scan_src *, int);
    const char *s;   /* for sscanf */
    FILE *f;         /* for fscanf */
    int consumed;
};

static int str_getch(struct scan_src *src)
{
    if (!*src->s)
        return EOF;
    src->consumed++;
    return (unsigned char)*src->s++;
}

static void str_ungetch(struct scan_src *src, int c)
{
    (void)c;
    if (src->consumed > 0) {
        src->s--;
        src->consumed--;
    }
}

static int file_getch(struct scan_src *src)
{
    int c = fgetc(src->f);
    if (c != EOF)
        src->consumed++;
    return c;
}

static void file_ungetch(struct scan_src *src, int c)
{
    if (c != EOF) {
        ungetc(c, src->f);
        src->consumed--;
    }
}

enum len_mod { LEN_NONE, LEN_HH, LEN_H, LEN_L, LEN_LL };

static int do_vscan(struct scan_src *src, const char *fmt, va_list ap)
{
    int assigned = 0;
    int c = 0;
    int any_input_seen = 0;

    while (*fmt) {
        if (*fmt == ' ' || *fmt == '\t' || *fmt == '\n') {
            while (*fmt == ' ' || *fmt == '\t' || *fmt == '\n')
                fmt++;
            while ((c = src->getch(src)) != EOF &&
                   (c == ' ' || c == '\t' || c == '\n'))
                any_input_seen = 1;
            if (c != EOF)
                src->ungetch(src, c);
            continue;
        }
        if (*fmt != '%') {
            c = src->getch(src);
            if (c == EOF)
                return assigned ? assigned : EOF;
            any_input_seen = 1;
            if ((char)c != *fmt) {
                src->ungetch(src, c);
                return assigned;
            }
            fmt++;
            continue;
        }

        fmt++; /* skip '%' */
        if (*fmt == '%') {
            c = src->getch(src);
            if (c != '%') {
                if (c != EOF)
                    src->ungetch(src, c);
                return assigned;
            }
            fmt++;
            continue;
        }

        int suppress = 0;
        if (*fmt == '*') {
            suppress = 1;
            fmt++;
        }

        int width = -1;
        if (isdigit((unsigned char)*fmt)) {
            width = 0;
            while (isdigit((unsigned char)*fmt))
                width = width * 10 + (*fmt++ - '0');
        }

        enum len_mod lm = LEN_NONE;
        if (*fmt == 'h') {
            fmt++;
            if (*fmt == 'h') { lm = LEN_HH; fmt++; }
            else lm = LEN_H;
        } else if (*fmt == 'l') {
            fmt++;
            if (*fmt == 'l') { lm = LEN_LL; fmt++; }
            else lm = LEN_L;
        }

        char conv = *fmt++;

        if (conv == 'n') {
            if (!suppress)
                *va_arg(ap, int *) = src->consumed;
            continue;
        }

        if (conv == 'c') {
            int n = width < 0 ? 1 : width;
            char *out = suppress ? NULL : va_arg(ap, char *);
            int got = 0;
            for (int i = 0; i < n; i++) {
                c = src->getch(src);
                if (c == EOF)
                    break;
                any_input_seen = 1;
                if (out)
                    out[got] = (char)c;
                got++;
            }
            if (got == 0)
                return assigned ? assigned : EOF;
            if (!suppress)
                assigned++;
            continue;
        }

        if (conv == 's' || conv == '[') {
            char set[256] = {0};
            int negate = 0;
            if (conv == '[') {
                if (*fmt == '^') { negate = 1; fmt++; }
                const char *start = fmt;
                if (*fmt == ']') fmt++;
                while (*fmt && *fmt != ']')
                    fmt++;
                for (const char *p = start; p < fmt; p++)
                    set[(unsigned char)*p] = 1;
                if (*fmt == ']')
                    fmt++;
            }

            while ((c = src->getch(src)) != EOF &&
                   (c == ' ' || c == '\t' || c == '\n') && conv == 's')
                ;
            if (conv == 's' && c != EOF)
                any_input_seen = 1;

            char *out = suppress ? NULL : va_arg(ap, char *);
            int got = 0;
            while (c != EOF) {
                int stop;
                if (conv == 's')
                    stop = (c == ' ' || c == '\t' || c == '\n');
                else
                    stop = negate ? set[(unsigned char)c] : !set[(unsigned char)c];
                if (stop)
                    break;
                if (width >= 0 && got >= width)
                    break;
                if (out)
                    out[got] = (char)c;
                got++;
                any_input_seen = 1;
                c = src->getch(src);
            }
            if (c != EOF)
                src->ungetch(src, c);
            if (out)
                out[got] = 0;
            if (got == 0)
                return assigned ? assigned : (any_input_seen ? assigned : EOF);
            if (!suppress)
                assigned++;
            continue;
        }

        if (conv == 'f' || conv == 'e' || conv == 'g' ||
            conv == 'F' || conv == 'E' || conv == 'G') {
            while ((c = src->getch(src)) != EOF &&
                   (c == ' ' || c == '\t' || c == '\n'))
                ;
            int input_failure = (c == EOF);
            char buf[64];
            int n = 0;
            #define WROOM (n < 62 && (width < 0 || n < width))
            if (c != EOF && (c == '+' || c == '-') && WROOM) { buf[n++] = (char)c; c = src->getch(src); }
            while (c != EOF && isdigit((unsigned char)c) && WROOM) { buf[n++] = (char)c; c = src->getch(src); }
            if (c == '.' && WROOM) {
                buf[n++] = (char)c; c = src->getch(src);
                while (c != EOF && isdigit((unsigned char)c) && WROOM) { buf[n++] = (char)c; c = src->getch(src); }
            }
            if ((c == 'e' || c == 'E') && WROOM) {
                buf[n++] = (char)c; c = src->getch(src);
                if ((c == '+' || c == '-') && WROOM) { buf[n++] = (char)c; c = src->getch(src); }
                while (c != EOF && isdigit((unsigned char)c) && WROOM) { buf[n++] = (char)c; c = src->getch(src); }
            }
            #undef WROOM
            buf[n] = 0;
            if (c != EOF)
                src->ungetch(src, c);
            if (n == 0)
                return (assigned || !input_failure) ? assigned : EOF;
            any_input_seen = 1;
            double v = strtod(buf, NULL);
            if (!suppress) {
                if (lm == LEN_L)
                    *va_arg(ap, double *) = v;
                else
                    *va_arg(ap, float *) = (float)v;
                assigned++;
            }
            continue;
        }

        /* integer conversions: d i u x X o */
        while ((c = src->getch(src)) != EOF &&
               (c == ' ' || c == '\t' || c == '\n'))
            ;
        int input_failure = (c == EOF);
        int base = (conv == 'x' || conv == 'X') ? 16 :
                   (conv == 'o') ? 8 :
                   (conv == 'u') ? 10 : (conv == 'i') ? 0 : 10;
        char buf[64];
        int n = 0;
        #define WROOM (n < 62 && (width < 0 || n < width))
        if (c != EOF && (c == '+' || c == '-') && WROOM) { buf[n++] = (char)c; c = src->getch(src); }
        int got_digit = 0;
        if (base == 0 || base == 16) {
            if (c == '0' && WROOM) {
                buf[n++] = (char)c;
                got_digit = 1; /* '0' is itself a valid digit */
                c = src->getch(src);
                if ((c == 'x' || c == 'X') && WROOM) {
                    buf[n++] = (char)c;
                    c = src->getch(src);
                    base = 16;
                } else {
                    base = (base == 0) ? 8 : base;
                }
            } else if (base == 0) {
                base = 10;
            }
        }
        while (c != EOF && WROOM) {
            int isdig = (base == 16) ? isxdigit((unsigned char)c) : isdigit((unsigned char)c);
            if (!isdig)
                break;
            buf[n++] = (char)c;
            got_digit = 1;
            c = src->getch(src);
        }
        #undef WROOM
        if (c != EOF)
            src->ungetch(src, c);
        buf[n] = 0;
        if (!got_digit)
            return (assigned || !input_failure) ? assigned : EOF;
        any_input_seen = 1;

        long long v = strtoll(buf, NULL, base);
        if (!suppress) {
            switch (lm) {
            case LEN_HH: *va_arg(ap, signed char *) = (signed char)v; break;
            case LEN_H:  *va_arg(ap, short *) = (short)v; break;
            case LEN_L:  *va_arg(ap, long *) = (long)v; break;
            case LEN_LL: *va_arg(ap, long long *) = v; break;
            default:     *va_arg(ap, int *) = (int)v; break;
            }
            assigned++;
        }
    }

    (void)any_input_seen;
    return assigned;
}

int vsscanf(const char *s, const char *fmt, va_list ap)
{
    struct scan_src src = { str_getch, str_ungetch, s, NULL, 0 };
    return do_vscan(&src, fmt, ap);
}

int sscanf(const char *s, const char *fmt, ...)
{
    va_list ap;
    va_start(ap, fmt);
    int r = vsscanf(s, fmt, ap);
    va_end(ap);
    return r;
}

int fscanf(FILE *f, const char *fmt, ...)
{
    struct scan_src src = { file_getch, file_ungetch, NULL, f, 0 };
    va_list ap;
    va_start(ap, fmt);
    int r = do_vscan(&src, fmt, ap);
    va_end(ap);
    return r;
}
