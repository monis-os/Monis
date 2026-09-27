#include <stdlib.h>
#include <stdio.h>
#include <string.h>
#include <ctype.h>
#include <unistd.h>
#include <errno.h>
#include <limits.h>
#include <stddef.h>
#include <stdint.h>

#ifndef EINVAL
#define EINVAL 22
#endif

#ifndef ERANGE
#define ERANGE 34
#endif

/* ========================================================================= */
/* Memory Allocation (malloc, free, calloc, realloc)                         */
/* ========================================================================= */

/* Small blocks (payload up to SMALL_MAX, rounded to 16 bytes) have one free
 * list per size, so malloc and free are O(1). Bigger blocks go to a free list
 * kept in address order and merged with their neighbours. Everything is carved
 * from a bump region that grows with sbrk; realloc of the block at the end of
 * the heap grows in place. A 16-byte header in front of each block holds its
 * size and a magic value that catches double frees. */

#define HDR        16
#define SMALL_MAX  2048
#define NCLASS     (SMALL_MAX / 16)
#define GROW_MIN   (256 * 1024)
#define MAGIC_USED 0xA110C8EDu
#define MAGIC_FREE 0xF4EEB10Cu

struct hdr {
    uint64_t size;                 /* payload bytes, a multiple of 16 */
    uint32_t magic;
    uint32_t pad;
};

struct free_small {
    struct free_small *next;       /* stored in the free payload */
};

static struct free_small *bins[NCLASS];
static struct hdr *big_free;       /* address order; link in the payload */
static char *bump, *bump_end;

#define LINK(h) (*(struct hdr **)((char *)(h) + HDR))

/* makes sure the bump region has at least need bytes */
static int bump_reserve(size_t need)
{
    while ((size_t)(bump_end - bump) < need) {
        size_t grow = need > GROW_MIN ? (need + GROW_MIN - 1) / GROW_MIN * GROW_MIN : GROW_MIN;
        char *p = sbrk((intptr_t)grow);
        if (p == (char *)-1)
            return 0;
        if (p == bump_end && bump) {
            bump_end += grow;
        } else {                   /* first region, or the break moved: start afresh */
            size_t mis = (16 - ((uintptr_t)p & 15)) & 15;
            bump = p + mis;
            bump_end = p + grow;
        }
    }
    return 1;
}

static struct hdr *carve(size_t sz)
{
    if (!bump_reserve(HDR + sz))
        return NULL;
    struct hdr *h = (struct hdr *)bump;
    bump += HDR + sz;
    h->size = sz;
    return h;
}

static struct hdr *big_take(size_t sz)
{
    for (struct hdr **pp = &big_free; *pp; pp = &LINK(*pp)) {
        struct hdr *h = *pp;
        if (h->size < sz)
            continue;
        if (h->size >= sz + HDR + 4096) {       /* split: the tail stays free */
            struct hdr *rest = (struct hdr *)((char *)h + HDR + sz);
            rest->size = h->size - sz - HDR;
            rest->magic = MAGIC_FREE;
            LINK(rest) = LINK(h);
            *pp = rest;
            h->size = sz;
        } else {
            *pp = LINK(h);
        }
        return h;
    }
    return NULL;
}

static void big_put(struct hdr *h)
{
    struct hdr **pp = &big_free, *prev = NULL;
    while (*pp && *pp < h) {
        prev = *pp;
        pp = &LINK(*pp);
    }
    struct hdr *next = *pp;
    LINK(h) = next;
    *pp = h;
    if (next && (char *)h + HDR + h->size == (char *)next) {
        h->size += HDR + next->size;
        LINK(h) = LINK(next);
    }
    if (prev && (char *)prev + HDR + prev->size == (char *)h) {
        prev->size += HDR + h->size;
        LINK(prev) = LINK(h);
    }
}

void *malloc(size_t n)
{
    if (n == 0)
        n = 1;
    if (n > SIZE_MAX / 2)
        return NULL;
    size_t sz = (n + 15) & ~(size_t)15;
    struct hdr *h;
    if (sz <= SMALL_MAX) {
        struct free_small **bin = &bins[sz / 16 - 1];
        if (*bin) {
            h = (struct hdr *)((char *)*bin - HDR);
            *bin = (*bin)->next;
        } else if (!(h = carve(sz))) {
            return NULL;
        }
    } else if (!(h = big_take(sz)) && !(h = carve(sz))) {
        return NULL;
    }
    h->magic = MAGIC_USED;
    return (char *)h + HDR;
}

void free(void *p)
{
    if (!p)
        return;
    struct hdr *h = (struct hdr *)((char *)p - HDR);
    if (h->magic != MAGIC_USED)
        return;                    /* double free or a bad pointer: ignore it */
    h->magic = MAGIC_FREE;
    if (h->size <= SMALL_MAX) {
        struct free_small *f = p;
        f->next = bins[h->size / 16 - 1];
        bins[h->size / 16 - 1] = f;
    } else {
        big_put(h);
    }
}

void *calloc(size_t n, size_t size)
{
    if (n != 0 && size > SIZE_MAX / n)
        return NULL;
    size_t total = n * size;
    void *p = malloc(total);
    if (p)
        memset(p, 0, total);
    return p;
}

void *realloc(void *p, size_t n)
{
    if (!p)
        return malloc(n);
    if (n == 0) {
        free(p);
        return NULL;
    }
    struct hdr *h = (struct hdr *)((char *)p - HDR);
    if (h->magic != MAGIC_USED || n > SIZE_MAX / 2)
        return NULL;
    if (n <= h->size)
        return p;
    size_t sz = (n + 15) & ~(size_t)15;
    if ((char *)p + h->size == bump) {         /* last block of the heap: grow in place */
        size_t extra = sz - h->size;
        if (bump_reserve(extra) && (char *)p + h->size == bump) {
            bump += extra;
            h->size = sz;
            return p;
        }
    }
    void *q = malloc(n);
    if (!q)
        return NULL;
    memcpy(q, p, h->size);
    free(p);
    return q;
}

/* ========================================================================= */
/* Process Control (exit, abort, atexit)                                     */
/* ========================================================================= */

#define ATEXIT_MAX 64
static void (*atexit_funcs[ATEXIT_MAX])(void);
static int atexit_count = 0;

int atexit(void (*fn)(void)) {
    if (!fn || atexit_count >= ATEXIT_MAX) {
        return -1;
    }
    atexit_funcs[atexit_count++] = fn;
    return 0;
}

__attribute__((noreturn)) void exit(int code) {
    while (atexit_count > 0) {
        atexit_count--;
        if (atexit_funcs[atexit_count]) {
            atexit_funcs[atexit_count]();
        }
    }
    __stdio_flush_all();
    _exit(code);
    for (;;) {}
}

__attribute__((noreturn)) void abort(void) {
    write(2, "abort()\n", 8);
    _exit(134);
    for (;;) {}
}

/* ========================================================================= */
/* String to Integer Conversions                                             */
/* ========================================================================= */

unsigned long long strtoull(const char *s, char **end, int base) {
    const char *orig = s;
    if (end) {
        *end = (char *)orig;
    }

    if (!s) {
        return 0;
    }

    if (base < 0 || base == 1 || base > 36) {
        errno = EINVAL;
        return 0;
    }

    while (isspace((unsigned char)*s)) {
        s++;
    }

    int neg = 0;
    if (*s == '-') {
        neg = 1;
        s++;
    } else if (*s == '+') {
        s++;
    }

    if (base == 0) {
        if (*s == '0') {
            if ((s[1] == 'x' || s[1] == 'X') &&
                ((s[2] >= '0' && s[2] <= '9') ||
                 (s[2] >= 'a' && s[2] <= 'f') ||
                 (s[2] >= 'A' && s[2] <= 'F'))) {
                base = 16;
                s += 2;
            } else {
                base = 8;
            }
        } else {
            base = 10;
        }
    } else if (base == 16) {
        if (*s == '0' && (s[1] == 'x' || s[1] == 'X') &&
            ((s[2] >= '0' && s[2] <= '9') ||
             (s[2] >= 'a' && s[2] <= 'f') ||
             (s[2] >= 'A' && s[2] <= 'F'))) {
            s += 2;
        }
    }

    unsigned long long cutoff = ULLONG_MAX / (unsigned long long)base;
    int cutlim = (int)(ULLONG_MAX % (unsigned long long)base);
    unsigned long long acc = 0;
    int any = 0;
    int overflow = 0;

    for (;; s++) {
        int c = (unsigned char)*s;
        int dig;
        if (c >= '0' && c <= '9') dig = c - '0';
        else if (c >= 'a' && c <= 'z') dig = c - 'a' + 10;
        else if (c >= 'A' && c <= 'Z') dig = c - 'A' + 10;
        else break;

        if (dig >= base) break;

        any = 1;
        if (overflow) continue;

        if (acc > cutoff || (acc == cutoff && dig > cutlim)) {
            overflow = 1;
        } else {
            acc = acc * (unsigned long long)base + (unsigned long long)dig;
        }
    }

    if (!any) {
        if (end) {
            *end = (char *)orig;
        }
        return 0;
    }

    if (end) {
        *end = (char *)s;
    }

    if (overflow) {
        errno = ERANGE;
        return ULLONG_MAX;
    }

    return neg ? -acc : acc;
}

long long strtoll(const char *s, char **end, int base) {
    const char *orig = s;
    if (end) {
        *end = (char *)orig;
    }

    if (!s) {
        return 0;
    }

    if (base < 0 || base == 1 || base > 36) {
        errno = EINVAL;
        return 0;
    }

    while (isspace((unsigned char)*s)) {
        s++;
    }

    int neg = 0;
    if (*s == '-') {
        neg = 1;
        s++;
    } else if (*s == '+') {
        s++;
    }

    if (base == 0) {
        if (*s == '0') {
            if ((s[1] == 'x' || s[1] == 'X') &&
                ((s[2] >= '0' && s[2] <= '9') ||
                 (s[2] >= 'a' && s[2] <= 'f') ||
                 (s[2] >= 'A' && s[2] <= 'F'))) {
                base = 16;
                s += 2;
            } else {
                base = 8;
            }
        } else {
            base = 10;
        }
    } else if (base == 16) {
        if (*s == '0' && (s[1] == 'x' || s[1] == 'X') &&
            ((s[2] >= '0' && s[2] <= '9') ||
             (s[2] >= 'a' && s[2] <= 'f') ||
             (s[2] >= 'A' && s[2] <= 'F'))) {
            s += 2;
        }
    }

    unsigned long long limit = neg ?
        ((unsigned long long)LLONG_MAX + 1ULL) :
        (unsigned long long)LLONG_MAX;

    unsigned long long cutoff = limit / (unsigned long long)base;
    int cutlim = (int)(limit % (unsigned long long)base);
    unsigned long long acc = 0;
    int any = 0;
    int overflow = 0;

    for (;; s++) {
        int c = (unsigned char)*s;
        int dig;
        if (c >= '0' && c <= '9') dig = c - '0';
        else if (c >= 'a' && c <= 'z') dig = c - 'a' + 10;
        else if (c >= 'A' && c <= 'Z') dig = c - 'A' + 10;
        else break;

        if (dig >= base) break;

        any = 1;
        if (overflow) continue;

        if (acc > cutoff || (acc == cutoff && dig > cutlim)) {
            overflow = 1;
        } else {
            acc = acc * (unsigned long long)base + (unsigned long long)dig;
        }
    }

    if (!any) {
        if (end) {
            *end = (char *)orig;
        }
        return 0;
    }

    if (end) {
        *end = (char *)s;
    }

    if (overflow) {
        errno = ERANGE;
        return neg ? LLONG_MIN : LLONG_MAX;
    }

    if (neg) {
        if (acc == (unsigned long long)LLONG_MAX + 1ULL) {
            return LLONG_MIN;
        }
        return -(long long)acc;
    }
    return (long long)acc;
}

long strtol(const char *s, char **end, int base) {
    return (long)strtoll(s, end, base);
}

unsigned long strtoul(const char *s, char **end, int base) {
    return (unsigned long)strtoull(s, end, base);
}

int atoi(const char *s) {
    return (int)strtol(s, NULL, 10);
}

long atol(const char *s) {
    return strtol(s, NULL, 10);
}

long long atoll(const char *s) {
    return strtoll(s, NULL, 10);
}

/* Monis (WP-181): NetSurf 3.11's libsvgtiny (svgtiny.c, svgtiny_gradient.c)
 * calls atof() to parse SVG length/offset attributes. */
double atof(const char *s) {
    return strtod(s, NULL);
}

/* ========================================================================= */
/* Math & Utilities (abs, labs, rand, srand, getenv, qsort)                  */
/* ========================================================================= */

int abs(int x) {
    return (x < 0) ? -x : x;
}

long labs(long x) {
    return (x < 0) ? -x : x;
}

static unsigned long long next_rand = 1;

int rand(void) {
    next_rand = next_rand * 6364136223846793005ULL + 1ULL;
    return (int)((next_rand >> 33) & 0x7fffffff);
}

void srand(unsigned int seed) {
    next_rand = (unsigned long long)seed;
}

char *getenv(const char *name) {
    (void)name;
    return NULL;
}

static void swap_bytes(char *a, char *b, size_t size) {
    if (a == b) {
        return;
    }
    char tmp;
    while (size--) {
        tmp = *a;
        *a = *b;
        *b = tmp;
        a++;
        b++;
    }
}

static void heap_sift_down(char *base, size_t root, size_t n, size_t size, int (*cmp)(const void *, const void *)) {
    while (2 * root + 1 < n) {
        size_t left = 2 * root + 1;
        size_t right = left + 1;
        size_t max_idx = root;

        if (cmp(base + left * size, base + max_idx * size) > 0) {
            max_idx = left;
        }
        if (right < n && cmp(base + right * size, base + max_idx * size) > 0) {
            max_idx = right;
        }

        if (max_idx == root) {
            break;
        }

        swap_bytes(base + root * size, base + max_idx * size, size);
        root = max_idx;
    }
}

void qsort(void *base, size_t n, size_t size, int (*cmp)(const void *, const void *)) {
    if (!base || n < 2 || size == 0 || !cmp) {
        return;
    }
    char *b = (char *)base;

    for (size_t i = n / 2; i > 0; i--) {
        heap_sift_down(b, i - 1, n, size, cmp);
    }

    for (size_t i = n - 1; i > 0; i--) {
        swap_bytes(b, b + i * size, size);
        heap_sift_down(b, 0, i, size, cmp);
    }
}

void *bsearch(const void *key, const void *base, size_t n, size_t size,
              int (*cmp)(const void *, const void *)) {
    const char *b = (const char *)base;
    while (n > 0) {
        size_t mid = n / 2;
        const char *elem = b + mid * size;
        int c = cmp(key, elem);
        if (c == 0)
            return (void *)elem;
        if (c < 0) {
            n = mid;
        } else {
            b = elem + size;
            n -= mid + 1;
        }
    }
    return NULL;
}
