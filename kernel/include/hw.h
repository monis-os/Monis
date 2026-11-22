#pragma once
#include "types.h"

/* delay.c: busy-wait timing (works with interrupts disabled, uses the TSC) */
void udelay(uint64_t us);
void mdelay(uint64_t ms);
uint64_t tsc_now_us(void);
void boot_stamp(const char *label);     /* record a boot milestone (WP-216) */
void boot_stamp_report(void);           /* print stamps not shown yet, in ms since the first */

/* Uncached kernel mapping of device registers (MMIO). */
void *mmio_map(uint64_t phys, uint64_t size);
void *mmio_map_wc(uint64_t phys, uint64_t size);
/* A zeroed physical page below 4 GiB for devices that do 32-bit DMA; 0 if none. */
uint64_t dma_alloc_page(void);
