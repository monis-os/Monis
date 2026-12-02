#pragma once
#include "types.h"

void *memcpy(void *dst, const void *src, size_t n);
void *memmove(void *dst, const void *src, size_t n);
void *memset(void *dst, int c, size_t n);
int memcmp(const void *a, const void *b, size_t n);
size_t strlen(const char *s);
size_t strnlen(const char *s, size_t max);
int strcmp(const char *a, const char *b);
int strncmp(const char *a, const char *b, size_t n);
char *strcpy(char *dst, const char *src);
size_t strlcpy(char *dst, const char *src, size_t n);
size_t strlcat(char *dst, const char *src, size_t n);
char *strchr(const char *s, int c);
char *strrchr(const char *s, int c);
char *strstr(const char *haystack, const char *needle);

int kvsnprintf(char *buf, size_t n, const char *fmt, va_list ap);
int ksnprintf(char *buf, size_t n, const char *fmt, ...) __attribute__((format(printf, 3, 4)));
void kprintf(const char *fmt, ...) __attribute__((format(printf, 1, 2)));
void kputs(const char *s);

/* Kernel log ring buffer (dmesg). */
size_t klog_read(char *buf, size_t off, size_t n);
size_t klog_size(void);                                   /* bytes currently in the ring (WP-252 hang dump) */

uint32_t crc32(const void *data, size_t n);

/* Boot progress lines: "[  OK  ] ...", "[ WARN ] ...", "[ FAIL ] ..." */
void boot_ok(const char *fmt, ...) __attribute__((format(printf, 1, 2)));
void boot_warn(const char *fmt, ...) __attribute__((format(printf, 1, 2)));
void boot_fail(const char *fmt, ...) __attribute__((format(printf, 1, 2)));

struct regs;
NORETURN void panic(const char *fmt, ...) __attribute__((format(printf, 1, 2)));
NORETURN void panic_regs(struct regs *r, const char *fmt, ...) __attribute__((format(printf, 2, 3)));
void panic_debug(bool egg);                    /* hidden: Ctrl+Alt+Shift+F12 (F11 = easter egg variant) */
