#include <string.h>
#include <ctype.h>
#include <stdlib.h>
#include <stddef.h>
#include <stdint.h>
#if defined(__has_include)
#if __has_include(<errno.h>)
#include <errno.h>
#endif
#else
#include <errno.h>
#endif

#ifndef EPERM
#define EPERM         1
#endif
#ifndef ENOENT
#define ENOENT        2
#endif
#ifndef ESRCH
#define ESRCH         3
#endif
#ifndef EINTR
#define EINTR         4
#endif
#ifndef EIO
#define EIO           5
#endif
#ifndef E2BIG
#define E2BIG         7
#endif
#ifndef ENOEXEC
#define ENOEXEC       8
#endif
#ifndef EBADF
#define EBADF         9
#endif
#ifndef ECHILD
#define ECHILD        10
#endif
#ifndef EAGAIN
#define EAGAIN        11
#endif
#ifndef ENOMEM
#define ENOMEM        12
#endif
#ifndef EACCES
#define EACCES        13
#endif
#ifndef EFAULT
#define EFAULT        14
#endif
#ifndef EBUSY
#define EBUSY         16
#endif
#ifndef EEXIST
#define EEXIST        17
#endif
#ifndef EXDEV
#define EXDEV         18
#endif
#ifndef ENOTDIR
#define ENOTDIR       20
#endif
#ifndef EISDIR
#define EISDIR        21
#endif
#ifndef EINVAL
#define EINVAL        22
#endif
#ifndef EMFILE
#define EMFILE        24
#endif
#ifndef ENOTTY
#define ENOTTY        25
#endif
#ifndef EFBIG
#define EFBIG         27
#endif
#ifndef ENOSPC
#define ENOSPC        28
#endif
#ifndef ESPIPE
#define ESPIPE        29
#endif
#ifndef EPIPE
#define EPIPE         32
#endif
#ifndef ERANGE
#define ERANGE        34
#endif
#ifndef ENAMETOOLONG
#define ENAMETOOLONG  36
#endif
#ifndef ENOSYS
#define ENOSYS        38
#endif
#ifndef ENOTEMPTY
#define ENOTEMPTY     39
#endif

void *memcpy(void *dst, const void *src, size_t n) {
    unsigned char *d = (unsigned char *)dst;
    const unsigned char *s = (const unsigned char *)src;
    for (size_t i = 0; i < n; i++) {
        d[i] = s[i];
    }
    return dst;
}

void *memmove(void *dst, const void *src, size_t n) {
    unsigned char *d = (unsigned char *)dst;
    const unsigned char *s = (const unsigned char *)src;
    if (d == s || n == 0) {
        return dst;
    }
    if (d < s) {
        for (size_t i = 0; i < n; i++) {
            d[i] = s[i];
        }
    } else {
        for (size_t i = n; i > 0; i--) {
            d[i - 1] = s[i - 1];
        }
    }
    return dst;
}

void *memset(void *dst, int c, size_t n) {
    unsigned char *d = (unsigned char *)dst;
    unsigned char uc = (unsigned char)c;
    for (size_t i = 0; i < n; i++) {
        d[i] = uc;
    }
    return dst;
}

int memcmp(const void *a, const void *b, size_t n) {
    const unsigned char *ua = (const unsigned char *)a;
    const unsigned char *ub = (const unsigned char *)b;
    for (size_t i = 0; i < n; i++) {
        if (ua[i] != ub[i]) {
            return (int)ua[i] - (int)ub[i];
        }
    }
    return 0;
}

void *memchr(const void *s, int c, size_t n) {
    const unsigned char *p = (const unsigned char *)s;
    unsigned char uc = (unsigned char)c;
    for (size_t i = 0; i < n; i++) {
        if (p[i] == uc) {
            return (void *)(p + i);
        }
    }
    return NULL;
}

size_t strlen(const char *s) {
    size_t len = 0;
    while (s[len] != '\0') {
        len++;
    }
    return len;
}

size_t strnlen(const char *s, size_t max) {
    size_t len = 0;
    while (len < max && s[len] != '\0') {
        len++;
    }
    return len;
}

int strcmp(const char *a, const char *b) {
    while (*a != '\0' && *a == *b) {
        a++;
        b++;
    }
    return (int)(unsigned char)*a - (int)(unsigned char)*b;
}

int strncmp(const char *a, const char *b, size_t n) {
    for (size_t i = 0; i < n; i++) {
        if (a[i] != b[i]) {
            return (int)(unsigned char)a[i] - (int)(unsigned char)b[i];
        }
        if (a[i] == '\0') {
            break;
        }
    }
    return 0;
}

int strcasecmp(const char *a, const char *b) {
    while (*a != '\0') {
        int ca = tolower((unsigned char)*a);
        int cb = tolower((unsigned char)*b);
        if (ca != cb) {
            return ca - cb;
        }
        a++;
        b++;
    }
    return tolower((unsigned char)*a) - tolower((unsigned char)*b);
}

int strncasecmp(const char *a, const char *b, size_t n) {
    for (size_t i = 0; i < n; i++) {
        int ca = tolower((unsigned char)a[i]);
        int cb = tolower((unsigned char)b[i]);
        if (ca != cb) {
            return ca - cb;
        }
        if (a[i] == '\0') {
            break;
        }
    }
    return 0;
}

char *strcpy(char *dst, const char *src) {
    char *ret = dst;
    while ((*dst++ = *src++) != '\0') {
    }
    return ret;
}

char *strncpy(char *dst, const char *src, size_t n) {
    size_t i = 0;
    for (; i < n && src[i] != '\0'; i++) {
        dst[i] = src[i];
    }
    for (; i < n; i++) {
        dst[i] = '\0';
    }
    return dst;
}

char *strcat(char *dst, const char *src) {
    char *ret = dst;
    while (*dst != '\0') {
        dst++;
    }
    while ((*dst++ = *src++) != '\0') {
    }
    return ret;
}

char *strncat(char *dst, const char *src, size_t n) {
    char *ret = dst;
    while (*dst != '\0') {
        dst++;
    }
    size_t i = 0;
    while (i < n && src[i] != '\0') {
        *dst++ = src[i++];
    }
    *dst = '\0';
    return ret;
}

char *strchr(const char *s, int c) {
    char ch = (char)c;
    while (*s != '\0') {
        if (*s == ch) {
            return (char *)s;
        }
        s++;
    }
    if (ch == '\0') {
        return (char *)s;
    }
    return NULL;
}

char *strrchr(const char *s, int c) {
    char ch = (char)c;
    const char *last = NULL;
    while (*s != '\0') {
        if (*s == ch) {
            last = s;
        }
        s++;
    }
    if (ch == '\0') {
        return (char *)s;
    }
    return (char *)last;
}

char *strstr(const char *hay, const char *needle) {
    if (*needle == '\0') {
        return (char *)hay;
    }
    size_t nlen = strlen(needle);
    for (; *hay != '\0'; hay++) {
        if (*hay == *needle && strncmp(hay, needle, nlen) == 0) {
            return (char *)hay;
        }
    }
    return NULL;
}

char *strdup(const char *s) {
    if (s == NULL) {
        return NULL;
    }
    size_t len = strlen(s);
    char *copy = (char *)malloc(len + 1);
    if (copy == NULL) {
        return NULL;
    }
    memcpy(copy, s, len + 1);
    return copy;
}

char *strndup(const char *s, size_t n) {
    if (s == NULL) {
        return NULL;
    }
    size_t len = strnlen(s, n);
    char *copy = (char *)malloc(len + 1);
    if (copy == NULL) {
        return NULL;
    }
    memcpy(copy, s, len);
    copy[len] = '\0';
    return copy;
}

size_t strspn(const char *s, const char *accept) {
    size_t count = 0;
    while (*s != '\0' && strchr(accept, *s) != NULL) {
        count++;
        s++;
    }
    return count;
}

size_t strcspn(const char *s, const char *reject) {
    size_t count = 0;
    while (*s != '\0' && strchr(reject, *s) == NULL) {
        count++;
        s++;
    }
    return count;
}

char *strpbrk(const char *s, const char *accept) {
    while (*s != '\0') {
        if (strchr(accept, *s) != NULL) {
            return (char *)s;
        }
        s++;
    }
    return NULL;
}

char *strtok_r(char *s, const char *delim, char **save) {
    if (save == NULL) {
        return NULL;
    }
    if (s == NULL) {
        s = *save;
    }
    if (s == NULL) {
        return NULL;
    }

    s += strspn(s, delim);
    if (*s == '\0') {
        *save = NULL;
        return NULL;
    }

    char *token = s;
    s = strpbrk(token, delim);
    if (s == NULL) {
        *save = token + strlen(token);
    } else {
        *s = '\0';
        *save = s + 1;
    }
    return token;
}

char *strtok(char *s, const char *delim) {
    static char *save = NULL;
    return strtok_r(s, delim, &save);
}

char *strerror(int err) {
    switch (err) {
    case EPERM: return "Operation not permitted";
    case ENOENT: return "No such file or directory";
    case ESRCH: return "No such process";
    case EINTR: return "Interrupted system call";
    case EIO: return "Input/output error";
    case E2BIG: return "Argument list too long";
    case ENOEXEC: return "Exec format error";
    case EBADF: return "Bad file descriptor";
    case ECHILD: return "No child processes";
    case EAGAIN: return "Resource temporarily unavailable";
    case ENOMEM: return "Cannot allocate memory";
    case EACCES: return "Permission denied";
    case EFAULT: return "Bad address";
    case EBUSY: return "Device or resource busy";
    case EEXIST: return "File exists";
    case EXDEV: return "Invalid cross-device link";
    case ENOTDIR: return "Not a directory";
    case EISDIR: return "Is a directory";
    case EINVAL: return "Invalid argument";
    case EMFILE: return "Too many open files";
    case ENOTTY: return "Inappropriate ioctl for device";
    case EFBIG: return "File too large";
    case ENOSPC: return "No space left on device";
    case ESPIPE: return "Illegal seek";
    case EPIPE: return "Broken pipe";
    case ERANGE: return "Numerical result out of range";
    case ENAMETOOLONG: return "File name too long";
    case ENOSYS: return "Function not implemented";
    case ENOTEMPTY: return "Directory not empty";
    default: return "Unknown error";
    }
}

/* Monis: case-insensitive substring search. */
char *strcasestr(const char *haystack, const char *needle)
{
    if (!*needle)
        return (char *)haystack;
    for (; *haystack; haystack++) {
        const char *h = haystack, *n = needle;
        while (*h && *n && tolower((unsigned char)*h) == tolower((unsigned char)*n)) {
            h++;
            n++;
        }
        if (!*n)
            return (char *)haystack;
    }
    return NULL;
}
