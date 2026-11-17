#ifndef _LINUXKPI_STRING_H
#define _LINUXKPI_STRING_H

#include <linux/types.h>

void *memcpy(void *dst, const void *src, size_t n);
void *memmove(void *dst, const void *src, size_t n);
void *memset(void *dst, int c, size_t n);
int memcmp(const void *a, const void *b, size_t n);
void *memchr(const void *s, int c, size_t n);
size_t strlen(const char *s);
size_t strnlen(const char *s, size_t maxlen);
int strcmp(const char *a, const char *b);
int strncmp(const char *a, const char *b, size_t n);
char *strcpy(char *dst, const char *src);
char *strncpy(char *dst, const char *src, size_t n);
size_t strlcpy(char *dst, const char *src, size_t size);
char *strchr(const char *s, int c);
char *strrchr(const char *s, int c);
char *strstr(const char *hay, const char *needle);

static inline ssize_t strscpy(char *dest, const char *src, size_t count) {
    if (count == 0) return -7;
    size_t i = 0;
    while (i + 1 < count && src[i]) {
        dest[i] = src[i];
        i++;
    }
    dest[i] = '\0';
    return src[i] ? -7 : (ssize_t)i;
}

static inline void *kmemdup(const void *src, size_t len, gfp_t gfp) {
    extern void *lkpi_kmalloc(size_t size, gfp_t flags);
    void *p = lkpi_kmalloc(len, gfp);
    if (p) memcpy(p, src, len);
    return p;
}

static inline char *kstrdup(const char *s, gfp_t gfp) {
    if (!s) return NULL;
    size_t l = strlen(s) + 1;
    return (char *)kmemdup(s, l, gfp);
}

static inline void memzero_explicit(void *s, size_t count) {
    memset(s, 0, count);
    __asm__ volatile("" : : "r"(s) : "memory");
}

#endif /* _LINUXKPI_STRING_H */
