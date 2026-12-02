#ifndef _LINUXKPI_AVERAGE_H
#define _LINUXKPI_AVERAGE_H
#include <linux/types.h>
#define DECLARE_EWMA(name, _precision, _weight_rcp) \
    struct ewma_##name { unsigned long internal; }; \
    static inline void ewma_##name##_init(struct ewma_##name *e) { e->internal = 0; } \
    static inline unsigned long ewma_##name##_read(struct ewma_##name *e) { return e->internal >> (_precision); } \
    static inline void ewma_##name##_add(struct ewma_##name *e, unsigned long val) { \
        unsigned long v = val << (_precision); \
        e->internal = e->internal ? (((e->internal * ((_weight_rcp) - 1)) + v) / (_weight_rcp)) : v; \
    }
#endif
