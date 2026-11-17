/*
 * Monis-side bridge for LinuxKPI: avoids symbol/macro collisions between
 * Monis kernel headers (kmalloc, udelay, mdelay) and LinuxKPI headers.
 */
#include "types.h"
#include "mm.h"
#include "hw.h"
#include "lib.h"
#include "fs.h"

void *monis_kmalloc(size_t n) { return kmalloc(n); }
void *monis_kzalloc(size_t n) { return kzalloc(n); }
void *monis_krealloc(void *p, size_t n) { return krealloc(p, n); }
void  monis_kfree(void *p) { kfree(p); }
void  monis_udelay(uint64_t us) { udelay(us); }
void  monis_mdelay(uint64_t ms) { mdelay(ms); }
uint64_t monis_tsc_now_us(void) { return tsc_now_us(); }
