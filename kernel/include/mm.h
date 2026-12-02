#pragma once
#include "types.h"
#include "smp.h"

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
#define PTE_SHM  (1ULL << 10)      /* software bit: page of a shared memory object, never COW (WP-203) */
#define PTE_NX   (1ULL << 63)
#define PTE_ADDR 0x000FFFFFFFFFF000ULL

/* pmm.c: physical page frames */
void pmm_init(void);
uint64_t pmm_alloc(void);          /* physical address, 0 when out of memory */
uint64_t pmm_alloc_zero(void);
uint64_t pmm_alloc_contig(size_t npages);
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
void vmm_unmap_range(uint64_t pml4, uint64_t start, uint64_t end);
void vmm_protect_range(uint64_t pml4, uint64_t start, uint64_t end, uint32_t prot);
uint64_t vmm_query(uint64_t pml4, uint64_t va);        /* leaf PTE of a 4K page or 0 */
uint64_t vmm_new_space(void);
uint64_t vmm_clone_space(uint64_t src);
void vmm_free_space(uint64_t pml4);
uint64_t vmm_user_pages(uint64_t pml4);
bool vmm_user_ok(uint64_t pml4, uint64_t va, uint64_t len, bool write);
bool vmm_resolve_cow(uint64_t pml4, uint64_t va);      /* true if it was a COW page, now fixed up */
bool vmm_resolve_cow_fast(struct task *t, uint64_t va);/* lock-free fast path (caller holds t->mm->lock) */
uint64_t vmm_nx(void);                                 /* PTE_NX if the CPU has NX, else 0 */
static inline uint64_t vmm_current(void)
{
    uint64_t v;
    __asm__ volatile("mov %%cr3, %0" : "=r"(v));
    return v & PTE_ADDR;
}

/* vma.c: per-task VMA list, demand paging (WP-193). prot/flags share the
 * Linux PROT and MAP numbering (see linux_abi.h) so callers don't translate. */
#define VMA_PROT_READ  0x1
#define VMA_PROT_WRITE 0x2
#define VMA_PROT_EXEC  0x4

#define VMA_ANON   0x1
#define VMA_FILE   0x2
#define VMA_SHARED 0x4
#define VMA_STACK  0x8

struct inode;
struct task;

/* shm.c: shared memory objects (WP-203) */
struct shm {
    int refs;
    uint64_t size;
    uint64_t ncap;               /* entries in frames[] */
    uint64_t *frames;            /* physical page per index, 0 = not allocated yet */
    uint32_t seals;
};
struct shm *shm_new(uint64_t size);
void shm_ref(struct shm *s);
void shm_unref(struct shm *s);
int shm_resize(struct shm *s, uint64_t size);
uint64_t shm_frame(struct shm *s, uint64_t idx);
ssize_t shm_read(struct shm *s, uint64_t off, void *buf, size_t n);
ssize_t shm_write(struct shm *s, uint64_t off, const void *buf, size_t n);

/* Address space shared by every thread in a thread group (WP-195, Stage 3).
 * fork() gets a fresh mm (COW clone of pml4 + a copy of the vma list);
 * CLONE_VM shares the same mm (users++). The space is torn down when the
 * last thread referencing it drops its reference (mm_unref). */
struct mm {
    uint64_t pml4;
    struct vma *vmas;           /* sorted VMA list (WP-193) */
    uint64_t brk_start, brk;
    uint64_t mmap_next;         /* bump allocator for linux_syscall's anonymous mmap() */
    int users;                  /* thread-group refcount (atomic since WP-246) */
    uint64_t cpu_mask;          /* WP-246: CPUs whose current task uses this space (atomic) */
    spinlock_t lock;            /* WP-300: per-address-space lock (BKL -> mm->lock -> pc_lock -> heap -> pmm) */
    int32_t lock_owner;         /* 0 = unowned, else cpu_id + 1 */
    uint32_t lock_depth;
};

static inline uint64_t mm_lock(struct mm *mm)
{
    uint64_t fl;
    __asm__ volatile("pushfq; popq %0; cli" : "=r"(fl) : : "memory");
    int32_t me = this_cpu()->id + 1;
    if (mm->lock_owner == me) {
        mm->lock_depth++;
        return fl;
    }
    while (__atomic_exchange_n(&mm->lock.v, 1, __ATOMIC_ACQUIRE)) {
        while (__atomic_load_n(&mm->lock.v, __ATOMIC_RELAXED)) {
            __asm__ volatile("pause" ::: "memory");
            if (this_cpu()->flush_pending)
                tlb_flush_if_pending();
        }
    }
    mm->lock_owner = me;
    mm->lock_depth = 1;
    return fl;
}

static inline void mm_unlock(struct mm *mm, uint64_t fl)
{
    if (--mm->lock_depth == 0) {
        mm->lock_owner = 0;
        __atomic_store_n(&mm->lock.v, 0, __ATOMIC_RELEASE);
    }
    __asm__ volatile("pushq %0; popfq" : : "r"(fl) : "memory", "cc");
}

struct mm *mm_new(void);                                   /* fresh empty space, users=1 */
struct mm *mm_new_with(uint64_t pml4, struct vma *vmas, uint64_t brk);
struct mm *mm_fork(struct task *child, struct task *parent); /* COW clone of parent->mm into child->mm */
void mm_ref(struct mm *mm);
void mm_unref(struct task *t);        /* drops t->mm's refcount; frees the space at 0 */

struct vma {
    uint64_t start, end;        /* page-aligned, half-open [start,end) */
    uint32_t prot;               /* VMA_PROT_* */
    uint32_t flags;              /* VMA_* */
    struct shm *shm;             /* MAP_SHARED memfd/shm/anon object (a ref is held); off is a byte offset into it */
    struct inode *ino;           /* VMA_FILE: backing file (a ref is held) */
    uint64_t off;                /* VMA_FILE: file offset of `start` */
    struct vma *next;             /* sorted by start, singly linked */
};

struct vma *vma_find(struct task *t, uint64_t addr);
struct vma *vma_insert(struct task *t, uint64_t start, uint64_t end, uint32_t prot,
                        uint32_t flags, struct inode *ino, uint64_t off);
int vma_split(struct task *t, uint64_t addr);      /* 0 on success (or addr already a boundary) */
void vma_remove_range(struct task *t, uint64_t start, uint64_t end);
void vma_free_all(struct task *t);                 /* frees list + inode refs; does not touch PTEs */
int vma_clone_list(struct task *dst, struct task *src);
bool vma_overlaps(struct task *t, uint64_t start, uint64_t end);
uint64_t vma_find_gap_topdown(struct task *t, uint64_t below, uint64_t len);
bool vmm_fault(struct task *t, uint64_t va, bool write, bool exec);
bool vmm_fault_fast(struct task *t, uint64_t va, uint64_t err);
extern uint64_t st_fast_faults;

/* pagecache.c (WP-213) */
struct pagecache_stats {
    uint64_t hits, misses, evicted;
    uint64_t cached;        /* pages in the cache */
    uint64_t shared;        /* cached pages mapped by 2+ address spaces */
    uint64_t mapped_refs;   /* total PTEs pointing at cache pages */
};
#define PAGECACHE_ON 1   /* 0 = pre-WP-213 behaviour (eager ELF load, per-process file page copies) */
uint64_t pagecache_get(struct inode *ino, uint64_t idx);
uint64_t pagecache_peek(struct inode *ino, uint64_t idx);   /* frame if already cached, else 0 (never reads) */
uint64_t pagecache_peek_ref(struct inode *ino, uint64_t idx); /* atomic peek + page_ref under pc_lock */
void pagecache_invalidate(struct inode *ino);
uint64_t pagecache_shrink(void);
void pagecache_stats(struct pagecache_stats *s);
int vma_protect(struct task *t, uint64_t start, uint64_t end, uint32_t prot);
void vma_heap_sync(struct task *t, uint64_t start, uint64_t new_end);

/* heap.c: kernel heap */
void *kmalloc(size_t n);
void *kzalloc(size_t n);
void *krealloc(void *p, size_t n);
void kfree(void *p);
uint64_t heap_used(void);
uint64_t heap_size(void);
