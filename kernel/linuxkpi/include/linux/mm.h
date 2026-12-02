#ifndef _LINUXKPI_MM_H
#define _LINUXKPI_MM_H
#include <linux/gfp.h>
#include <linux/dma-mapping.h>
#define PAGE_ALIGN(addr) ALIGN(addr, PAGE_SIZE)
#define get_order(size) ((size) <= PAGE_SIZE ? 0 : fls(((size) - 1) >> PAGE_SHIFT))
#endif
