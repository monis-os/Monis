#ifndef _LINUXKPI_ASM_BARRIER_H
#define _LINUXKPI_ASM_BARRIER_H

#define mb()    __asm__ volatile("mfence" ::: "memory")
#define rmb()   __asm__ volatile("lfence" ::: "memory")
#define wmb()   __asm__ volatile("sfence" ::: "memory")
#define dma_rmb() rmb()
#define dma_wmb() wmb()
#define smp_mb()  __sync_synchronize()
#define smp_rmb() __asm__ volatile("" ::: "memory")
#define smp_wmb() __asm__ volatile("" ::: "memory")
#define smp_store_release(p, v) do { smp_wmb(); WRITE_ONCE(*(p), (v)); } while (0)
#define smp_load_acquire(p) ({ typeof(*(p)) ___v = READ_ONCE(*(p)); smp_rmb(); ___v; })

#endif /* _LINUXKPI_ASM_BARRIER_H */
