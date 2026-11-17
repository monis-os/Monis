#ifndef _LINUXKPI_SCATTERLIST_H
#define _LINUXKPI_SCATTERLIST_H

#include <linux/types.h>
#include <linux/gfp.h>
#include <linux/string.h>

struct scatterlist {
    unsigned long page_link;
    unsigned int offset;
    unsigned int length;
    dma_addr_t dma_address;
    unsigned int dma_length;
};

struct sg_table {
    struct scatterlist *sgl;
    unsigned int nents;
    unsigned int orig_nents;
};

static inline void sg_init_table(struct scatterlist *sgl, unsigned int nents) {
    memset(sgl, 0, sizeof(*sgl) * nents);
}
static inline void sg_set_page(struct scatterlist *sg, struct page *page, unsigned int len, unsigned int offset) {
    sg->page_link = (unsigned long)page;
    sg->offset = offset;
    sg->length = len;
}
static inline void sg_set_buf(struct scatterlist *sg, const void *buf, unsigned int buflen) {
    sg->page_link = (unsigned long)buf;
    sg->offset = 0;
    sg->length = buflen;
}
static inline struct scatterlist *sg_next(struct scatterlist *sg) { return sg + 1; }
static inline struct page *sg_page(struct scatterlist *sg) { return (struct page *)(sg->page_link & ~0x3UL); }
static inline int sg_nents(struct scatterlist *sg) { (void)sg; return 1; }
static inline size_t sg_pcopy_from_buffer(struct scatterlist *sgl, unsigned int nents,
                                          const void *buf, size_t buflen, off_t skip) {
    (void)sgl; (void)nents; (void)buf; (void)buflen; (void)skip; return 0;
}
#define for_each_sg(sglist, sg, nr, __i) for (__i = 0, sg = (sglist); __i < (nr); __i++, sg = sg_next(sg))
#define for_each_sgtable_sg(sgt, sg, i) for_each_sg((sgt)->sgl, sg, (sgt)->nents, i)

#endif /* _LINUXKPI_SCATTERLIST_H */
