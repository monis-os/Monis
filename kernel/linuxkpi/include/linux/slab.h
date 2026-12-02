#ifndef _LINUXKPI_SLAB_H
#define _LINUXKPI_SLAB_H

#include <linux/types.h>
#include <linux/string.h>

#define GFP_KERNEL   0x01u
#define GFP_ATOMIC   0x02u
#define GFP_DMA      0x04u
#define GFP_DMA32    0x08u
#define __GFP_ZERO   0x10u
#define __GFP_NOWARN 0x20u
#define __GFP_COMP   0x40u
#define GFP_NOWAIT   GFP_ATOMIC
#define SLAB_HWCACHE_ALIGN 0x00002000UL

void *lkpi_kmalloc(size_t size, gfp_t flags);
void *lkpi_kzalloc(size_t size, gfp_t flags);
void *lkpi_krealloc(const void *p, size_t new_size, gfp_t flags);
void  lkpi_kfree(const void *ptr);

static inline void *kmalloc(size_t size, gfp_t flags) { return lkpi_kmalloc(size, flags); }
static inline void *kzalloc(size_t size, gfp_t flags) { return lkpi_kzalloc(size, flags); }
static inline void *kcalloc(size_t n, size_t size, gfp_t flags) { return lkpi_kzalloc(n * size, flags); }
static inline void *kmalloc_array(size_t n, size_t size, gfp_t flags) { return lkpi_kmalloc(n * size, flags); }
static inline void *krealloc(const void *p, size_t new_size, gfp_t flags) { return lkpi_krealloc(p, new_size, flags); }
static inline void  kfree(const void *ptr) { lkpi_kfree(ptr); }
static inline void  kfree_sensitive(const void *ptr) { lkpi_kfree(ptr); }

static inline void *vmalloc(unsigned long size) { return lkpi_kmalloc(size, GFP_KERNEL); }
static inline void *vzalloc(unsigned long size) { return lkpi_kzalloc(size, GFP_KERNEL); }
static inline void  vfree(const void *addr) { lkpi_kfree(addr); }
static inline void *kvzalloc(size_t size, gfp_t flags) { return lkpi_kzalloc(size, flags); }
static inline void *kvmalloc(size_t size, gfp_t flags) { return lkpi_kmalloc(size, flags); }
static inline void  kvfree(const void *addr) { lkpi_kfree(addr); }

struct kmem_cache {
    size_t size;
    const char *name;
};

static inline struct kmem_cache *kmem_cache_create(const char *name, unsigned int size,
                                                   unsigned int align, unsigned long flags,
                                                   void (*ctor)(void *)) {
    struct kmem_cache *c = lkpi_kzalloc(sizeof(*c), GFP_KERNEL);
    if (c) { c->size = size; c->name = name; }
    return c;
}
static inline void kmem_cache_destroy(struct kmem_cache *c) { lkpi_kfree(c); }
static inline void *kmem_cache_alloc(struct kmem_cache *c, gfp_t flags) {
    return c ? lkpi_kmalloc(c->size, flags) : NULL;
}
static inline void *kmem_cache_zalloc(struct kmem_cache *c, gfp_t flags) {
    return c ? lkpi_kzalloc(c->size, flags) : NULL;
}
static inline void kmem_cache_free(struct kmem_cache *c, void *objp) { (void)c; lkpi_kfree(objp); }

#define DEFINE_FREE(name, type, free_fn)

#endif /* _LINUXKPI_SLAB_H */
