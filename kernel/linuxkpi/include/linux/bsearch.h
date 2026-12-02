#ifndef _LINUXKPI_BSEARCH_H
#define _LINUXKPI_BSEARCH_H
#include <linux/types.h>
static inline void *bsearch(const void *key, const void *base, size_t num, size_t size,
                            int (*cmp)(const void *key, const void *elt)) {
    size_t l = 0, r = num;
    while (l < r) {
        size_t m = l + (r - l) / 2;
        const void *p = (const char *)base + m * size;
        int c = cmp(key, p);
        if (c < 0) r = m;
        else if (c > 0) l = m + 1;
        else return (void *)p;
    }
    return NULL;
}
#endif
