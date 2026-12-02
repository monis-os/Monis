#ifndef _LINUXKPI_GFP_H
#define _LINUXKPI_GFP_H
#include <linux/slab.h>
#include <linux/bits.h>
struct page {
    void *addr;
    phys_addr_t phys;
    unsigned int order;
    int refcnt;
};
struct page *lkpi_alloc_pages(gfp_t gfp, unsigned int order);
void lkpi__free_pages(struct page *page, unsigned int order);
unsigned long lkpi_get_free_pages(gfp_t gfp, unsigned int order);
void lkpi_free_pages(unsigned long addr, unsigned int order);

static inline struct page *alloc_pages(gfp_t gfp, unsigned int order) { return lkpi_alloc_pages(gfp, order); }
static inline struct page *alloc_page(gfp_t gfp) { return alloc_pages(gfp, 0); }
static inline void __free_pages(struct page *page, unsigned int order) { lkpi__free_pages(page, order); }
static inline void __free_page(struct page *page) { lkpi__free_pages(page, 0); }
static inline unsigned long __get_free_pages(gfp_t gfp, unsigned int order) { return lkpi_get_free_pages(gfp, order); }
static inline void free_pages(unsigned long addr, unsigned int order) { lkpi_free_pages(addr, order); }
static inline void free_page(unsigned long addr) { lkpi_free_pages(addr, 0); }
static inline void *page_address(const struct page *page) { return page ? page->addr : NULL; }
static inline void put_page(struct page *page) { if (page) lkpi__free_pages(page, page->order); }
static inline void get_page(struct page *page) { if (page) page->refcnt++; }
#endif
