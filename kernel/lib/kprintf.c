/* Kernel printf, the kernel log ring buffer and boot status lines. */
#include "lib.h"
#include "drivers.h"

#define KLOG_SIZE 65536

static char klog_buf[KLOG_SIZE];
static size_t klog_total;             /* bytes ever logged */

static void klog_put(const char *s, size_t n)
{
    for (size_t i = 0; i < n; i++)
        klog_buf[(klog_total + i) % KLOG_SIZE] = s[i];
    klog_total += n;
}

/* off is relative to the oldest byte still in the ring. */
size_t klog_read(char *buf, size_t off, size_t n)
{
    size_t start = klog_total > KLOG_SIZE ? klog_total - KLOG_SIZE : 0;
    size_t avail = klog_total - start;
    if (off >= avail)
        return 0;
    if (n > avail - off)
        n = avail - off;
    for (size_t i = 0; i < n; i++)
        buf[i] = klog_buf[(start + off + i) % KLOG_SIZE];
    return n;
}

size_t klog_size(void)
{
    return klog_total > KLOG_SIZE ? KLOG_SIZE : klog_total;
}

struct out {
    char *buf;
    size_t cap;
    size_t len;
};

static void out_c(struct out *o, char c)
{
    if (o->len + 1 < o->cap)
        o->buf[o->len] = c;
    o->len++;
}

static void out_pad(struct out *o, char c, int n)
{
    while (n-- > 0)
        out_c(o, c);
}

static void out_int(struct out *o, uint64_t v, bool neg, unsigned base, bool upper,
                    int width, int prec, bool left, bool zero, bool plus, bool space, bool alt)
{
    const char *digits = upper ? "0123456789ABCDEF" : "0123456789abcdef";
    char tmp[24];
    int n = 0;
    bool was_zero = v == 0;
    if (v == 0 && prec != 0)
        tmp[n++] = '0';
    while (v) {
        tmp[n++] = digits[v % base];
        v /= base;
    }
    int zeros = prec > n ? prec - n : 0;
    char sign = neg ? '-' : plus ? '+' : space ? ' ' : 0;
    const char *prefix = "";
    if (alt && base == 16 && !was_zero)
        prefix = upper ? "0X" : "0x";
    else if (alt && base == 8 && zeros == 0 && tmp[n - 1] != '0')
        prefix = "0";
    int plen = (int)strlen(prefix);
    int total = n + zeros + (sign ? 1 : 0) + plen;
    if (zero && !left && prec < 0 && width > total) {
        zeros += width - total;
        total = width;
    }
    if (!left)
        out_pad(o, ' ', width - total);
    if (sign)
        out_c(o, sign);
    for (int i = 0; i < plen; i++)
        out_c(o, prefix[i]);
    out_pad(o, '0', zeros);
    while (n)
        out_c(o, tmp[--n]);
    if (left)
        out_pad(o, ' ', width - total);
}

int kvsnprintf(char *buf, size_t cap, const char *fmt, va_list ap)
{
    struct out o = { buf, cap, 0 };

    for (; *fmt; fmt++) {
        if (*fmt != '%') {
            out_c(&o, *fmt);
            continue;
        }
        fmt++;
        bool left = false, plus = false, space = false, zero = false, alt = false;
        for (;; fmt++) {
            if (*fmt == '-') left = true;
            else if (*fmt == '+') plus = true;
            else if (*fmt == ' ') space = true;
            else if (*fmt == '0') zero = true;
            else if (*fmt == '#') alt = true;
            else break;
        }
        int width = 0;
        if (*fmt == '*') {
            width = va_arg(ap, int);
            if (width < 0) {
                left = true;
                width = -width;
            }
            fmt++;
        } else {
            while (*fmt >= '0' && *fmt <= '9')
                width = width * 10 + (*fmt++ - '0');
        }
        int prec = -1;
        if (*fmt == '.') {
            fmt++;
            prec = 0;
            if (*fmt == '*') {
                prec = va_arg(ap, int);
                fmt++;
            } else {
                while (*fmt >= '0' && *fmt <= '9')
                    prec = prec * 10 + (*fmt++ - '0');
            }
        }
        int size = 0;                          /* -2 hh, -1 h, 0 int, 1 long/size_t */
        for (;; fmt++) {
            if (*fmt == 'l' || *fmt == 'z' || *fmt == 'j' || *fmt == 't') size = 1;
            else if (*fmt == 'h') size = size == -1 ? -2 : -1;
            else break;
        }

        switch (*fmt) {
        case 'd':
        case 'i': {
            int64_t v = size == 1 ? va_arg(ap, long) : va_arg(ap, int);
            if (size == -1) v = (short)v;
            if (size == -2) v = (signed char)v;
            out_int(&o, v < 0 ? -(uint64_t)v : (uint64_t)v, v < 0, 10, false,
                    width, prec, left, zero, plus, space, false);
            break;
        }
        case 'u':
        case 'x':
        case 'X':
        case 'o': {
            uint64_t v = size == 1 ? va_arg(ap, unsigned long) : va_arg(ap, unsigned int);
            if (size == -1) v = (uint16_t)v;
            if (size == -2) v = (uint8_t)v;
            unsigned base = *fmt == 'u' ? 10 : *fmt == 'o' ? 8 : 16;
            out_int(&o, v, false, base, *fmt == 'X', width, prec, left, zero, false, false, alt);
            break;
        }
        case 'p': {
            uint64_t v = (uint64_t)va_arg(ap, void *);
            out_c(&o, '0');
            out_c(&o, 'x');
            out_int(&o, v, false, 16, false, 16, -1, false, true, false, false, false);
            break;
        }
        case 's': {
            const char *s = va_arg(ap, const char *);
            if (!s)
                s = "(null)";
            int len = (int)(prec >= 0 ? strnlen(s, (size_t)prec) : strlen(s));
            if (!left)
                out_pad(&o, ' ', width - len);
            for (int i = 0; i < len; i++)
                out_c(&o, s[i]);
            if (left)
                out_pad(&o, ' ', width - len);
            break;
        }
        case 'c':
            if (!left)
                out_pad(&o, ' ', width - 1);
            out_c(&o, (char)va_arg(ap, int));
            if (left)
                out_pad(&o, ' ', width - 1);
            break;
        case '%':
            out_c(&o, '%');
            break;
        case '\0':
            fmt--;
            break;
        default:
            out_c(&o, '%');
            out_c(&o, *fmt);
            break;
        }
    }
    if (cap)
        buf[o.len < cap ? o.len : cap - 1] = 0;
    return (int)o.len;
}

int ksnprintf(char *buf, size_t n, const char *fmt, ...)
{
    va_list ap;
    va_start(ap, fmt);
    int r = kvsnprintf(buf, n, fmt, ap);
    va_end(ap);
    return r;
}

static void kwrite(const char *s, size_t n)
{
    console_write(s, n);
    serial_write(s, n);
    klog_put(s, n);
}

void kputs(const char *s)
{
    kwrite(s, strlen(s));
}

void kprintf(const char *fmt, ...)
{
    char buf[1024];
    va_list ap;
    va_start(ap, fmt);
    int n = kvsnprintf(buf, sizeof buf, fmt, ap);
    va_end(ap);
    if (n > (int)sizeof buf - 1)
        n = sizeof buf - 1;
    kwrite(buf, (size_t)n);
}

static void boot_line(const char *color, const char *tag, const char *fmt, va_list ap)
{
    char msg[512];
    kvsnprintf(msg, sizeof msg, fmt, ap);
    kprintf("\x1b[1;30m[\x1b[%sm%s\x1b[1;30m]\x1b[0m %s\n", color, tag, msg);
}

void boot_ok(const char *fmt, ...)
{
    va_list ap;
    va_start(ap, fmt);
    boot_line("1;32", "  OK  ", fmt, ap);
    va_end(ap);
}

void boot_warn(const char *fmt, ...)
{
    va_list ap;
    va_start(ap, fmt);
    boot_line("1;33", " WARN ", fmt, ap);
    va_end(ap);
}

void boot_fail(const char *fmt, ...)
{
    va_list ap;
    va_start(ap, fmt);
    boot_line("1;31", " FAIL ", fmt, ap);
    va_end(ap);
}
