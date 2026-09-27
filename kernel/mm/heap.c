/* Kernel heap: first-fit free list over a region that grows page by page. */
#include "mm.h"
#include "lib.h"

#define HEAP_MAGIC 0x4D6F6E69u               /* "Moni" */
#define MIN_SPLIT  64

struct block {
    uint64_t size;                           /* payload bytes */
    uint32_t magic;
    uint32_t free;
    struct block *prev, *next;               /* address order */
};

static struct block *head, *tail;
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
}

static void absorb_next(struct block *b)
{
    struct block *n = b->next;
    b->size += sizeof(struct block) + n->size;
    b->next = n->next;
    if (n->next)
        n->next->prev = b;
    else
        tail = b;
    n->magic = 0;
}

void *kmalloc(size_t n)
{
    if (n == 0)
        n = 1;
    n = ALIGN_UP(n, 16);

    struct block *b;
    for (b = head; b; b = b->next)
        if (b->free && b->size >= n)
            break;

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
            if (tail)
                tail->next = b;
            else
                head = b;
            tail = b;
            if (!ok || b->size < n)
                return NULL;
        }
    }

    split(b, n);
    b->free = 0;
    used_bytes += b->size;
    return b + 1;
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
    if ((uint64_t)b < KHEAP_BASE || (uint64_t)b >= heap_end || b->magic != HEAP_MAGIC || b->free)
        panic("kfree: invalid or double free of %p", p);
    b->free = 1;
    used_bytes -= b->size;
    if (b->next && b->next->free)
        absorb_next(b);
    if (b->prev && b->prev->free)
        absorb_next(b->prev);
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

uint64_t heap_used(void) { return used_bytes; }
uint64_t heap_size(void) { return heap_end - KHEAP_BASE; }
