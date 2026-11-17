#ifndef _LINUXKPI_DMA_MAPPING_H
#define _LINUXKPI_DMA_MAPPING_H

#include <linux/types.h>
#include <linux/device.h>
#include <linux/gfp.h>
#include <linux/skbuff.h>
#include <linux/scatterlist.h>

enum dma_data_direction {
    DMA_BIDIRECTIONAL = 0,
    DMA_TO_DEVICE = 1,
    DMA_FROM_DEVICE = 2,
    DMA_NONE = 3,
};

#define DMA_BIT_MASK(n) (((n) == 64) ? ~0ULL : ((1ULL << (n)) - 1))

void *lkpi_dma_alloc_coherent(struct device *dev, size_t size, dma_addr_t *dma_handle, gfp_t gfp);
void  lkpi_dma_free_coherent(struct device *dev, size_t size, void *cpu_addr, dma_addr_t dma_handle);
dma_addr_t lkpi_dma_map_single(struct device *dev, void *ptr, size_t size, enum dma_data_direction dir);

static inline void *dma_alloc_coherent(struct device *dev, size_t size, dma_addr_t *dma_handle, gfp_t gfp) {
    return lkpi_dma_alloc_coherent(dev, size, dma_handle, gfp);
}
static inline void dma_free_coherent(struct device *dev, size_t size, void *cpu_addr, dma_addr_t dma_handle) {
    lkpi_dma_free_coherent(dev, size, cpu_addr, dma_handle);
}
static inline dma_addr_t dma_map_single(struct device *dev, void *ptr, size_t size, enum dma_data_direction dir) {
    return lkpi_dma_map_single(dev, ptr, size, dir);
}
static inline void dma_unmap_single(struct device *dev, dma_addr_t addr, size_t size, enum dma_data_direction dir) {
    (void)dev; (void)addr; (void)size; (void)dir;
}
static inline dma_addr_t dma_map_page(struct device *dev, struct page *page, size_t offset, size_t size, enum dma_data_direction dir) {
    return lkpi_dma_map_single(dev, (u8 *)page_address(page) + offset, size, dir);
}
static inline void dma_unmap_page(struct device *dev, dma_addr_t addr, size_t size, enum dma_data_direction dir) {
    (void)dev; (void)addr; (void)size; (void)dir;
}
static inline dma_addr_t skb_frag_dma_map(struct device *dev, const skb_frag_t *frag,
                                          size_t offset, size_t size, enum dma_data_direction dir) {
    return dma_map_page(dev, frag->page, frag->page_offset + offset, size, dir);
}
static inline int dma_mapping_error(struct device *dev, dma_addr_t dma_addr) {
    (void)dev;
    return dma_addr == 0;
}
static inline void dma_sync_single_for_cpu(struct device *dev, dma_addr_t addr, size_t size, enum dma_data_direction dir) {
    (void)dev; (void)addr; (void)size; (void)dir;
}
static inline void dma_sync_single_for_device(struct device *dev, dma_addr_t addr, size_t size, enum dma_data_direction dir) {
    (void)dev; (void)addr; (void)size; (void)dir;
}
static inline int dma_set_mask_and_coherent(struct device *dev, u64 mask) {
    if (dev) dev->dma_mask = mask;
    return 0;
}
static inline int dma_set_mask(struct device *dev, u64 mask) {
    if (dev) dev->dma_mask = mask;
    return 0;
}
static inline int dma_set_coherent_mask(struct device *dev, u64 mask) {
    (void)dev; (void)mask;
    return 0;
}

#endif /* _LINUXKPI_DMA_MAPPING_H */
