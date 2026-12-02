#ifndef _LINUXKPI_SORT_H
#define _LINUXKPI_SORT_H
#include <linux/types.h>
static inline void sort(void *base, size_t num, size_t size,
                        int (*cmp_func)(const void *, const void *),
                        void (*swap_func)(void *, void *, int)) {
    (void)swap_func;
    u8 *b = (u8 *)base;
    for (size_t i = 0; i < num; i++) {
        for (size_t j = i + 1; j < num; j++) {
            if (cmp_func(b + i * size, b + j * size) > 0) {
                for (size_t k = 0; k < size; k++) {
                    u8 t = b[i * size + k];
                    b[i * size + k] = b[j * size + k];
                    b[j * size + k] = t;
                }
            }
        }
    }
}
#endif
