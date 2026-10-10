/* Host-test shim for the kernel headers the Intel driver includes (types.h, net.h, pci.h, hw.h,
 * arch.h, mm.h, lib.h, fs.h all forward here). Used by scripts/iwlmock.c only. */
#pragma once
#include <stdint.h>
#include <stddef.h>
#include <stdbool.h>
#include <stdarg.h>
#include <string.h>
#include <sys/types.h>
#include <monis/abi.h>

#define PAGE_SIZE 4096ULL
#define P2V(p) ((void *)(uintptr_t)(p))
#define V2P(v) ((uint64_t)(uintptr_t)(v))
#define ALIGN_UP(x, a) (((uint64_t)(x) + ((uint64_t)(a) - 1)) & ~((uint64_t)(a) - 1))
#define ARRAY_SIZE(a) (sizeof(a) / sizeof((a)[0]))
#define MIN(a, b) ((a) < (b) ? (a) : (b))
#define MAX(a, b) ((a) > (b) ? (a) : (b))
#define PACKED __attribute__((packed))

struct pci_dev { uint8_t bus, slot, func; uint16_t vendor, device; uint8_t class_code, subclass, prog_if; };
struct pci_info { struct pci_dev dev; uint16_t sub_vendor, sub_device; const char *driver; uint32_t bar[6]; uint8_t hdr_type, sec_bus, sub_bus, rev; bool via_ecam; };
uint32_t pci_read32(const struct pci_dev *d, uint8_t off);
uint16_t pci_read16(const struct pci_dev *d, uint8_t off);
uint8_t pci_read8(const struct pci_dev *d, uint8_t off);
void pci_write32(const struct pci_dev *d, uint8_t off, uint32_t v);
void pci_write16(const struct pci_dev *d, uint8_t off, uint16_t v);
void pci_write8(const struct pci_dev *d, uint8_t off, uint8_t v);
uint64_t pci_bar(const struct pci_dev *d, int index);
uint64_t pci_bar_size(const struct pci_dev *d, int index);
void pci_enable_dma(const struct pci_dev *d);
void pci_claim(const struct pci_dev *d, const char *driver);

void udelay(uint64_t us);
void mdelay(uint64_t ms);
uint64_t tsc_now_us(void);
void *mmio_map(uint64_t phys, uint64_t size);
uint64_t dma_alloc_page(void);
void pmm_free(uint64_t phys);
uint64_t timer_ticks(void);
void *kmalloc(size_t n);
void *kzalloc(size_t n);
void kfree(void *p);

void kprintf(const char *fmt, ...) __attribute__((format(printf, 1, 2)));
int kvsnprintf(char *buf, size_t n, const char *fmt, va_list ap);
int ksnprintf(char *buf, size_t n, const char *fmt, ...) __attribute__((format(printf, 3, 4)));
void boot_ok(const char *fmt, ...) __attribute__((format(printf, 1, 2)));
void boot_warn(const char *fmt, ...) __attribute__((format(printf, 1, 2)));
size_t strlcpy(char *dst, const char *src, size_t n);

struct inode { uint64_t size; };
struct file { struct inode *ino; void *priv; };
struct file *vfs_open(const char *path, int flags, int *err);
ssize_t vfs_read(struct file *f, void *buf, size_t n);
void file_close(struct file *f);
bool cmdline_has(const char *word);
