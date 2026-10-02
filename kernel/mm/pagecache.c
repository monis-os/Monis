/* Shared page cache for read-only file pages (WP-213). Files live in RAM
 * (ino->data), so a cache page is a refcounted copy of one file page, filled on
 * first access and shared by every process that maps the same (inode, page).
 * Mappings take their own page_ref; the cache holds one more. Writers
 * (vfs_write/vfs_truncate/inode free) call pagecache_invalidate(): the cache
 * forgets the pages, processes that already mapped them keep their frames. */
#include "mm.h"
#include "fs.h"
#include "lib.h"

#define PC_BUCKETS 8192

struct pc_entry {
    struct inode *ino;
    uint64_t idx;
    uint64_t frame;
    struct pc_entry *next;
};

static struct pc_entry *buckets[PC_BUCKETS];
static uint64_t pc_hits, pc_misses, pc_total, pc_evicted;

static inline uint32_t hash(struct inode *ino, uint64_t idx)
{
    uint64_t h = ((uint64_t)(uintptr_t)ino >> 4) * 0x9E3779B97F4A7C15ULL + idx * 0xC2B2AE3D27D4EB4FULL;
    return (uint32_t)(h >> 40) & (PC_BUCKETS - 1);
}

static void drop(struct pc_entry **pp)
{
    struct pc_entry *e = *pp;
    *pp = e->next;
    if (e->ino->pc_pages)
        e->ino->pc_pages--;
    page_unref(e->frame);
    kfree(e);
    pc_total--;
}

/* Frees cache pages nobody maps (refs == 1: the cache's own). Returns the count. */
uint64_t pagecache_shrink(void)
{
    uint64_t n = 0;
    for (uint32_t b = 0; b < PC_BUCKETS; b++) {
        struct pc_entry **pp = &buckets[b];
        while (*pp) {
            if (page_refs((*pp)->frame) <= 1) {
                drop(pp);
                n++;
            } else {
                pp = &(*pp)->next;
            }
        }
    }
    pc_evicted += n;
    return n;
}

/* Returns the physical frame caching page `idx` of `ino` (zero-padded past EOF),
 * or 0 when out of memory. The cache keeps its own reference; callers page_ref
 * the frame for each PTE they map. */
uint64_t pagecache_get(struct inode *ino, uint64_t idx)
{
    uint32_t b = hash(ino, idx);
    for (struct pc_entry *e = buckets[b]; e; e = e->next)
        if (e->ino == ino && e->idx == idx) {
            pc_hits++;
            return e->frame;
        }
    struct pc_entry *e = kzalloc(sizeof *e);
    uint64_t pa = e ? pmm_alloc_zero() : 0;
    if (e && !pa) {
        pagecache_shrink();
        pa = pmm_alloc_zero();
    }
    if (!e || !pa) {
        if (pa)
            pmm_free(pa);
        kfree(e);
        return 0;
    }
    uint64_t off = idx * PAGE_SIZE;
    if (ino->data && off < ino->size) {
        uint64_t n = ino->size - off;
        if (n > PAGE_SIZE)
            n = PAGE_SIZE;
        memcpy(P2V(pa), ino->data + off, n);
    }
    e->ino = ino;
    e->idx = idx;
    e->frame = pa;
    e->next = buckets[b];
    buckets[b] = e;
    ino->pc_pages++;
    pc_total++;
    pc_misses++;
    return pa;
}

void pagecache_invalidate(struct inode *ino)
{
    if (!ino->pc_pages)
        return;
    for (uint32_t b = 0; b < PC_BUCKETS && ino->pc_pages; b++) {
        struct pc_entry **pp = &buckets[b];
        while (*pp) {
            if ((*pp)->ino == ino)
                drop(pp);
            else
                pp = &(*pp)->next;
        }
    }
}

void pagecache_stats(struct pagecache_stats *s)
{
    memset(s, 0, sizeof *s);
    s->hits = pc_hits;
    s->misses = pc_misses;
    s->evicted = pc_evicted;
    s->cached = pc_total;
    for (uint32_t b = 0; b < PC_BUCKETS; b++)
        for (struct pc_entry *e = buckets[b]; e; e = e->next) {
            uint32_t r = page_refs(e->frame);
            if (r > 1)
                s->mapped_refs += r - 1;
            if (r > 2)
                s->shared++;
        }
}
