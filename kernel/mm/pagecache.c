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

static uint64_t pc_find(struct inode *ino, uint64_t idx)
{
    for (struct pc_entry *e = buckets[hash(ino, idx)]; e; e = e->next)
        if (e->ino == ino && e->idx == idx)
            return e->frame;
    return 0;
}

/* Inserts a new cache page for (ino, idx) filled with len bytes of src (zero-padded). */
static uint64_t pc_insert(struct inode *ino, uint64_t idx, const void *src, size_t len)
{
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
    if (len)
        memcpy(P2V(pa), src, len > PAGE_SIZE ? PAGE_SIZE : len);
    uint32_t b = hash(ino, idx);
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

#define LZ_READAHEAD 16     /* pages fetched per miss on a lazy (USB/payload) file: 64 KiB */

/* Returns the physical frame caching page `idx` of `ino` (zero-padded past EOF),
 * or 0 when out of memory. The cache keeps its own reference; callers page_ref
 * the frame for each PTE they map. A miss on a lazy payload file reads a whole
 * readahead window from the medium in one go. */
uint64_t pagecache_get(struct inode *ino, uint64_t idx)
{
    uint64_t fr = pc_find(ino, idx);
    if (fr) {
        pc_hits++;
        return fr;
    }
    uint64_t off = idx * PAGE_SIZE;
    if (ino->lz) {
        if (off >= ino->size)
            return pc_insert(ino, idx, NULL, 0);
        uint64_t n = 1;
        while (n < LZ_READAHEAD && (idx + n) * PAGE_SIZE < ino->size && !pc_find(ino, idx + n))
            n++;
        uint64_t bytes = MIN(n * PAGE_SIZE, ino->size - off);
        uint8_t *tmp = kmalloc((size_t)bytes);
        if (!tmp)
            return 0;
        if (ino->lz->read(ino->lz, ino->lz_off + off, tmp, (size_t)bytes) < 0) {
            kfree(tmp);
            return 0;
        }
        uint64_t first = 0;
        for (uint64_t k = 0; k < n; k++) {
            uint64_t o = k * PAGE_SIZE;
            uint64_t f = pc_insert(ino, idx + k, tmp + o, (size_t)MIN((uint64_t)PAGE_SIZE, bytes - o));
            if (k == 0)
                first = f;
        }
        kfree(tmp);
        return first;
    }
    size_t len = 0;
    if (ino->data && off < ino->size)
        len = (size_t)MIN((uint64_t)PAGE_SIZE, ino->size - off);
    return pc_insert(ino, idx, ino->data ? ino->data + off : NULL, len);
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
