/* Kernel heap: first-fit free list over a region that grows page by page. */
#include "mm.h"
#include "lib.h"
#include "arch.h"
#include "prof.h"
#include "smp.h"

/* WP-250: leaf lock of the kernel heap (block lists, heap_end, used_bytes). Lock order BKL -> heap -> pmm: grow()
 * allocates frames while it is held. Nothing in here sleeps, takes the BKL or prints, except the fatal kfree panic. */
static spinlock_t heap_lock = SPINLOCK_INIT;

#define HEAP_MAGIC 0x4D6F6E69u               /* "Moni" */
#define MIN_SPLIT  64

struct block {
    uint64_t size;                           /* payload bytes */
    uint32_t magic;
    uint32_t free;
    struct block *prev, *next;               /* address order */
};

/* WP-242: free blocks are kept on their own doubly linked list (links live in the free payload, which is
 * at least 16 bytes), so kmalloc no longer walks every live block: the old first-fit scan over the
 * address-ordered list made each allocation O(live blocks), i.e. quadratic while the page cache and
 * process tables grow (Firefox launch: 90k cache entries). */
struct flink { struct block *fnext, *fprev; };
static struct block *fhead, *head, *tail;
bool heap_tune_old;                          /* /proc/tune.kmold: scan the whole block list (the old behaviour) */

static inline struct flink *fl(struct block *b) { return (struct flink *)(b + 1); }

static void fl_insert(struct block *b)
{
    struct flink *l = fl(b);
    l->fprev = NULL;
    l->fnext = fhead;
    if (fhead)
        fl(fhead)->fprev = b;
    fhead = b;
}

static void fl_remove(struct block *b)
{
    struct flink *l = fl(b);
    if (l->fprev)
        fl(l->fprev)->fnext = l->fnext;
    else
        fhead = l->fnext;
    if (l->fnext)
        fl(l->fnext)->fprev = l->fprev;
}
static uint64_t heap_end = KHEAP_BASE;
static uint64_t used_bytes;

/* Map at least `bytes` more; returns false when memory ran out (heap_end still valid). */
static bool grow(uint64_t bytes)
{
    uint64_t target = heap_end + ALIGN_UP(bytes, PAGE_SIZE);
    while (heap_end < target) {
        uint64_t pa = pmm_alloc();
        if (!pa)
            return false;
        if (vmm_map(kernel_pml4, heap_end, pa, PTE_W | vmm_nx()) < 0) {
            pmm_free(pa);
            return false;
        }
        heap_end += PAGE_SIZE;
    }
    return true;
}

static void split(struct block *b, uint64_t n)
{
    if (b->size < n + sizeof(struct block) + MIN_SPLIT)
        return;
    struct block *nb = (struct block *)((uint8_t *)(b + 1) + n);
    nb->size = b->size - n - sizeof(struct block);
    nb->magic = HEAP_MAGIC;
    nb->free = 1;
    nb->prev = b;
    nb->next = b->next;
    if (b->next)
        b->next->prev = nb;
    else
        tail = nb;
    b->next = nb;
    b->size = n;
    fl_insert(nb);
}

static void absorb_next(struct block *b)
{
    struct block *n = b->next;
    /* the caller has already taken n off the free list */
    b->size += sizeof(struct block) + n->size;
    b->next = n->next;
    if (n->next)
        n->next->prev = b;
    else
        tail = b;
    n->magic = 0;
}

static void *kmalloc_locked(size_t n)
{
    struct block *b = NULL;
    bool listed = true;
    if (heap_tune_old) {
        for (b = head; b; b = b->next)
            if (b->free && b->size >= n)
                break;
    } else {
        for (b = fhead; b; b = fl(b)->fnext)
            if (b->size >= n)
                break;
    }

    if (!b) {
        uint64_t old_end = heap_end;
        if (tail && tail->free) {
            bool ok = grow(n - tail->size);
            tail->size += heap_end - old_end;
            if (!ok)
                return NULL;
            b = tail;
        } else {
            bool ok = grow(n + sizeof(struct block));
            if (heap_end - old_end < sizeof(struct block) + 16)
                return NULL;
            b = (struct block *)old_end;
            b->size = heap_end - old_end - sizeof(struct block);
            b->magic = HEAP_MAGIC;
            b->free = 1;
            b->prev = tail;
            b->next = NULL;
            listed = false;
            if (tail)
                tail->next = b;
            else
                head = b;
            tail = b;
            if (!ok || b->size < n)
                return NULL;
        }
    }

    if (listed)
        fl_remove(b);
    split(b, n);
    b->free = 0;
    used_bytes += b->size;
    return b + 1;
}

void *kmalloc(size_t n)
{
    if (n == 0)
        n = 1;
    n = ALIGN_UP(n, 16);
    uint64_t t0 = rdtsc();
    uint64_t fl = spin_lock_irqsave(&heap_lock);
    void *p = kmalloc_locked(n);
    spin_unlock_irqrestore(&heap_lock, fl);
    prof_named(PN_KMALLOC, rdtsc() - t0, 0);
    return p;
}

void *kzalloc(size_t n)
{
    void *p = kmalloc(n);
    if (p)
        memset(p, 0, n);
    return p;
}

void kfree(void *p)
{
    if (!p)
        return;
    struct block *b = (struct block *)p - 1;
    uint64_t fl = spin_lock_irqsave(&heap_lock);
    if ((uint64_t)b < KHEAP_BASE || (uint64_t)b >= heap_end || b->magic != HEAP_MAGIC || b->free) {
        spin_unlock_irqrestore(&heap_lock, fl);
        panic("kfree: invalid or double free of %p", p);
    }
    b->free = 1;
    used_bytes -= b->size;
    if (b->next && b->next->free) {
        fl_remove(b->next);
        absorb_next(b);
    }
    if (b->prev && b->prev->free)
        absorb_next(b->prev);               /* b melts into prev, which is already listed */
    else
        fl_insert(b);
    spin_unlock_irqrestore(&heap_lock, fl);
}

void *krealloc(void *p, size_t n)
{
    if (!p)
        return kmalloc(n);
    if (n == 0) {
        kfree(p);
        return NULL;
    }
    struct block *b = (struct block *)p - 1;
    if (b->size >= n)
        return p;
    void *q = kmalloc(n);
    if (!q)
        return NULL;
    memcpy(q, p, b->size);
    kfree(p);
    return q;
}

uint64_t heap_used(void) { return __atomic_load_n(&used_bytes, __ATOMIC_RELAXED); }
uint64_t heap_size(void) { return __atomic_load_n(&heap_end, __ATOMIC_RELAXED) - KHEAP_BASE; }
