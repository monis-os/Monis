#pragma once
#include "types.h"

#define PTE_P    (1ULL << 0)
#define PTE_W    (1ULL << 1)
#define PTE_U    (1ULL << 2)
#define PTE_PWT  (1ULL << 3)
#define PTE_PCD  (1ULL << 4)
#define PTE_A    (1ULL << 5)
#define PTE_D    (1ULL << 6)
#define PTE_PS   (1ULL << 7)
#define PTE_G    (1ULL << 8)
#define PTE_COW  (1ULL << 9)       /* software bit: copy-on-write (WP-191) */
#define PTE_NX   (1ULL << 63)
#define PTE_ADDR 0x000FFFFFFFFFF000ULL

/* pmm.c: physical page frames */
void pmm_init(void);
uint64_t pmm_alloc(void);          /* physical address, 0 when out of memory */
uint64_t pmm_alloc_zero(void);
void pmm_free(uint64_t phys);
uint64_t pmm_total_pages(void);
uint64_t pmm_free_pages(void);
uint64_t pmm_usable_top(void);     /* end of the highest usable RAM region */

/* Per-frame refcounts for COW sharing. Only valid for frames handed out by
 * pmm_alloc*() (phys < pmm_usable_top()); no-ops/0 otherwise, e.g. MMIO. */
void page_ref(uint64_t phys);
void page_unref(uint64_t phys);    /* drops to 0 -> frees the frame */
uint32_t page_refs(uint64_t phys);

/* vmm.c: 4-level paging; the kernel half (PML4 256..511) is shared by every space */
extern uint64_t kernel_pml4;
void vmm_init(void);
uint64_t vmm_hhdm_size(void);
int vmm_map(uint64_t pml4, uint64_t va, uint64_t pa, uint64_t flags);
uint64_t vmm_unmap(uint64_t pml4, uint64_t va);        /* returns the old frame or 0 */
uint64_t vmm_query(uint64_t pml4, uint64_t va);        /* leaf PTE of a 4K page or 0 */
uint64_t vmm_new_space(void);
uint64_t vmm_clone_space(uint64_t src);
void vmm_free_space(uint64_t pml4);
uint64_t vmm_user_pages(uint64_t pml4);
bool vmm_user_ok(uint64_t pml4, uint64_t va, uint64_t len, bool write);
bool vmm_resolve_cow(uint64_t pml4, uint64_t va);      /* true if it was a COW page, now fixed up */
uint64_t vmm_nx(void);                                 /* PTE_NX if the CPU has NX, else 0 */
static inline uint64_t vmm_current(void)
{
    uint64_t v;
    __asm__ volatile("mov %%cr3, %0" : "=r"(v));
    return v & PTE_ADDR;
}

/* heap.c: kernel heap */
void *kmalloc(size_t n);
void *kzalloc(size_t n);
void *krealloc(void *p, size_t n);
void kfree(void *p);
uint64_t heap_used(void);
uint64_t heap_size(void);
