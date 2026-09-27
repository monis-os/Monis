#pragma once
#include <stdint.h>
#include <stddef.h>
#include <stdbool.h>
#include <stdarg.h>

typedef int64_t ssize_t;
typedef int64_t off_t;

#define MONIS_VERSION "1.0.0"

#define PAGE_SIZE     4096ULL
#define KERNEL_VMA    0xFFFFFFFF80000000ULL
#define HHDM_BASE     0xFFFF800000000000ULL   /* all physical memory is mapped here */
#define KHEAP_BASE    0xFFFFC00000000000ULL   /* kmalloc arena                      */
#define USER_TOP      0x0000800000000000ULL   /* first non-user address             */

#define P2V(p)            ((void *)((uint64_t)(p) + HHDM_BASE))
#define V2P(v)            ((uint64_t)(v) - HHDM_BASE)
#define ALIGN_UP(x, a)    (((uint64_t)(x) + ((uint64_t)(a) - 1)) & ~((uint64_t)(a) - 1))
#define ALIGN_DOWN(x, a)  ((uint64_t)(x) & ~((uint64_t)(a) - 1))
#define ARRAY_SIZE(a)     (sizeof(a) / sizeof((a)[0]))
#define MIN(a, b)         ((a) < (b) ? (a) : (b))
#define MAX(a, b)         ((a) > (b) ? (a) : (b))

#define PACKED    __attribute__((packed))
#define NORETURN  __attribute__((noreturn))
