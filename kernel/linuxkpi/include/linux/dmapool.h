#ifndef _LINUXKPI_DMAPOOL_H
#define _LINUXKPI_DMAPOOL_H
#include <linux/dma-mapping.h>
struct dma_pool {
    struct device *dev;
    size_t size;
    size_t align;
};
static inline struct dma_pool *dma_pool_create(const char *name, struct device *dev,
                                               size_t size, size_t align, size_t allocation) {
    (void)name; (void)allocation;
    struct dma_pool *p = lkpi_kzalloc(sizeof(*p), GFP_KERNEL);
    if (p) { p->dev = dev; p->size = size; p->align = align; }
    return p;
}
static inline void dma_pool_destroy(struct dma_pool *pool) { lkpi_kfree(pool); }
static inline void *dma_pool_alloc(struct dma_pool *pool, gfp_t flags, dma_addr_t *handle) {
    return dma_alloc_coherent(pool->dev, pool->size, handle, flags);
}
static inline void *dma_pool_zalloc(struct dma_pool *pool, gfp_t flags, dma_addr_t *handle) {
    return dma_alloc_coherent(pool->dev, pool->size, handle, flags | __GFP_ZERO);
}
static inline void dma_pool_free(struct dma_pool *pool, void *vaddr, dma_addr_t addr) {
    dma_free_coherent(pool->dev, pool->size, vaddr, addr);
}
#define dmam_pool_create(name, dev, size, align, alloc) dma_pool_create(name, dev, size, align, alloc)
#endif
