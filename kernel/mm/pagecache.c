/* Shared page cache for read-only file pages (WP-213). Files live in RAM
 * (ino->data), so a cache page is a refcounted copy of one file page, filled on
 * first access and shared by every process that maps the same (inode, page).
 * Mappings take their own page_ref; the cache holds one more. Writers
 * (vfs_write/vfs_truncate/inode free) call pagecache_invalidate(): the cache
 * forgets the pages, processes that already mapped them keep their frames. */
#include "mm.h"
#include "fs.h"
#include "lib.h"
#include "usb.h"
#include "prof.h"
#include "sched.h"

#define PC_BUCKETS 65536          /* WP-242: was 8192; Firefox caches ~90k pages, chains got ~11 long */

struct pc_entry {
    struct inode *ino;
    uint64_t idx;
    uint64_t frame;
    struct pc_entry *next;
};

static struct pc_entry *buckets[PC_BUCKETS];
static uint64_t pc_hits, pc_misses, pc_total, pc_evicted;
/* WP-300: leaf lock for the page-cache hash table (lock order: BKL -> mm->lock -> pc_lock -> heap -> pmm). */
static spinlock_t pc_lock = SPINLOCK_INIT;

static inline uint32_t hash(struct inode *ino, uint64_t idx)
{
    uint64_t h = ((uint64_t)(uintptr_t)ino >> 4) * 0x9E3779B97F4A7C15ULL + idx * 0xC2B2AE3D27D4EB4FULL;
    return (uint32_t)(h >> 40) & (PC_BUCKETS - 1);
}

static void drop_locked(struct pc_entry **pp)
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
    uint64_t fl = spin_lock_irqsave(&pc_lock);
    for (uint32_t b = 0; b < PC_BUCKETS; b++) {
        struct pc_entry **pp = &buckets[b];
        while (*pp) {
            if (page_refs((*pp)->frame) <= 1) {
                drop_locked(pp);
                n++;
            } else {
                pp = &(*pp)->next;
            }
        }
    }
    pc_evicted += n;
    spin_unlock_irqrestore(&pc_lock, fl);
    return n;
}

static uint64_t pc_find_locked(struct inode *ino, uint64_t idx)
{
    for (struct pc_entry *e = buckets[hash(ino, idx)]; e; e = e->next)
        if (e->ino == ino && e->idx == idx)
            return e->frame;
    return 0;
}

static uint64_t pc_find(struct inode *ino, uint64_t idx)
{
    uint64_t fl = spin_lock_irqsave(&pc_lock);
    uint64_t fr = pc_find_locked(ino, idx);
    spin_unlock_irqrestore(&pc_lock, fl);
    return fr;
}

uint64_t pagecache_peek(struct inode *ino, uint64_t idx)
{
    return pc_find(ino, idx);
}

/* WP-300: looks up (ino, idx) and takes a page_ref atomically under pc_lock so a concurrent
 * pagecache_shrink() or pagecache_invalidate() on another CPU cannot free the frame underneath us. */
uint64_t pagecache_peek_ref(struct inode *ino, uint64_t idx)
{
    uint64_t fl = spin_lock_irqsave(&pc_lock);
    uint64_t fr = pc_find_locked(ino, idx);
    if (fr) {
        pc_hits++;
        page_ref(fr);
    }
    spin_unlock_irqrestore(&pc_lock, fl);
    return fr;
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
    uint64_t fl = spin_lock_irqsave(&pc_lock);
    uint64_t existing = pc_find_locked(ino, idx);
    if (existing) {
        spin_unlock_irqrestore(&pc_lock, fl);
        pmm_free(pa);
        kfree(e);
        return existing;
    }
    e->ino = ino;
    e->idx = idx;
    e->frame = pa;
    e->next = buckets[b];
    buckets[b] = e;
    ino->pc_pages++;
    pc_total++;
    pc_misses++;
    spin_unlock_irqrestore(&pc_lock, fl);
    return pa;
}

/* WP-226: readahead on lazy (USB payload) files. The first miss reads 128 KiB; every miss that
 * continues exactly where the previous window ended grows it 128 KiB -> 512 KiB -> 1 MiB; a miss
 * anywhere else starts over. Pages are DMA-ed straight from the stick into freshly allocated
 * page-cache frames. Under memory pressure the window shrinks. */
#define RA_MIN   32u        /* pages */
#define RA_MID   128u
#define RA_MAX   256u
#define RA_LOW_MEM_PAGES 8192u      /* below 32 MiB free: small windows only */

/* Adds an already filled frame to the cache (the cache owns the reference; the frame is freed on failure). */
static uint64_t pc_add_frame(struct inode *ino, uint64_t idx, uint64_t pa)
{
    struct pc_entry *e = kzalloc(sizeof *e);
    if (!e) {
        pmm_free(pa);
        return 0;
    }
    uint32_t b = hash(ino, idx);
    uint64_t fl = spin_lock_irqsave(&pc_lock);
    uint64_t existing = pc_find_locked(ino, idx);
    if (existing) {
        spin_unlock_irqrestore(&pc_lock, fl);
        pmm_free(pa);
        kfree(e);
        return existing;
    }
    e->ino = ino;
    e->idx = idx;
    e->frame = pa;
    e->next = buckets[b];
    buckets[b] = e;
    ino->pc_pages++;
    pc_total++;
    pc_misses++;
    spin_unlock_irqrestore(&pc_lock, fl);
    return pa;
}

/* Returns the physical frame caching page `idx` of `ino` (zero-padded past EOF),
 * or 0 when out of memory or the medium failed. The cache keeps its own reference; callers
 * page_ref the frame for each PTE they map. */
/* WP-247: reads from the medium are slow, and the Big Kernel Lock is dropped while the controller is polled (and
 * the task may sleep on the device lock). The window being read is registered here first: a second fault on any
 * page of it sleeps until the read is done instead of starting a duplicate read (and a duplicate cache entry). */
#define PC_IO_MAX 32
static struct { struct inode *ino; uint64_t start, n; } pcio[PC_IO_MAX];
static char pc_io_chan;

static bool pc_io_busy(struct inode *ino, uint64_t idx)
{
    for (int i = 0; i < PC_IO_MAX; i++)
        if (pcio[i].ino == ino && idx >= pcio[i].start && idx < pcio[i].start + pcio[i].n)
            return true;
    return false;
}

static int pc_io_begin(struct inode *ino, uint64_t start, uint64_t n)
{
    for (int i = 0; i < PC_IO_MAX; i++)
        if (!pcio[i].ino) {
            pcio[i].ino = ino;
            pcio[i].start = start;
            pcio[i].n = n;
            return i;
        }
    return -1;
}

static void pc_io_end(int slot)
{
    pcio[slot].ino = NULL;
    wakeup_exact(&pc_io_chan);
}

/* WP-252: the windows being read right now (hang dump) */
int pagecache_io_text(char *buf, size_t n)
{
    int w = 0, used = 0;
    for (int i = 0; i < PC_IO_MAX && w < (int)n - 80; i++)
        if (pcio[i].ino) {
            w += ksnprintf(buf + w, n - w, "pcio slot %d: inode %p pages %lu..+%lu\n", i, (void *)pcio[i].ino,
                           (unsigned long)pcio[i].start, (unsigned long)pcio[i].n);
            used++;
        }
    w += ksnprintf(buf + w, n - w, "pcio: %d windows in flight, chan %p\n", used, (void *)&pc_io_chan);
    return w;
}

uint64_t pagecache_get(struct inode *ino, uint64_t idx)
{
    uint64_t fr;
    for (;;) {
        uint64_t fl = spin_lock_irqsave(&pc_lock);
        fr = pc_find_locked(ino, idx);
        if (fr)
            pc_hits++;
        spin_unlock_irqrestore(&pc_lock, fl);
        if (fr)
            return fr;
        if (!pc_io_busy(ino, idx) || !current || current->pid == 0 || current->killed)
            break;
        sleep_on(&pc_io_chan);                 /* someone else is reading this page: wait for them, then look again */
    }
    uint64_t off = idx * PAGE_SIZE;
    if (ino->lz) {
        if (off >= ino->size)
            return pc_insert(ino, idx, NULL, 0);
        uint32_t win = RA_MIN;
        if (ino->ra_next && idx == ino->ra_next)
            win = ino->ra_win >= RA_MID ? RA_MAX : ino->ra_win >= RA_MIN ? RA_MID : RA_MIN;
        if (!ino->lz->read_pages || usb_legacy_path)
            win = MIN(win, 16u);                          /* memory-backed source: no gain from big windows */
        if (pmm_free_pages() < RA_LOW_MEM_PAGES)
            win = MIN(win, 16u);
        uint64_t avail = ino->size - off;
        uint64_t n = 1;
        while (n < win && n * PAGE_SIZE < avail && !pc_find(ino, idx + n) && !pc_io_busy(ino, idx + n))
            n++;
        uint64_t fill0 = rdtsc();
        uint64_t *frames = kmalloc((size_t)n * sizeof(uint64_t));
        if (!frames)
            return 0;
        uint64_t got = 0;
        while (got < n) {
            uint64_t pa = pmm_alloc();
            if (!pa && pagecache_shrink())
                pa = pmm_alloc();
            if (!pa)
                break;
            frames[got++] = pa;
        }
        if (!got) {
            kfree(frames);
            return 0;
        }
        n = got;
        int io = pc_io_begin(ino, idx, n);
        if (io < 0) {                                    /* every slot busy: wait for one and start over */
            for (uint64_t k = 0; k < n; k++)
                pmm_free(frames[k]);
            kfree(frames);
            if (current && current->pid != 0 && !current->killed)
                sleep_on(&pc_io_chan);
            return pagecache_get(ino, idx);
        }
        vfs_iref(ino);                                   /* the file must outlive a munmap/unlink during the read */
        uint64_t nfull = MIN(n, avail / PAGE_SIZE);      /* whole pages that lie inside the file */
        int rc = 0;
        if (nfull && ino->lz->read_pages && !((ino->lz_off + off) & 511)) {
            rc = ino->lz->read_pages(ino->lz, ino->lz_off + off, frames, (size_t)nfull);
        } else {
            for (uint64_t k = 0; k < nfull && !rc; k++)
                rc = ino->lz->read(ino->lz, ino->lz_off + off + k * PAGE_SIZE, P2V(frames[k]), PAGE_SIZE);
        }
        if (!rc && n > nfull) {                           /* the last, partial page: zero padded */
            uint64_t tail = avail - nfull * PAGE_SIZE;
            memset(P2V(frames[nfull]), 0, PAGE_SIZE);
            rc = ino->lz->read(ino->lz, ino->lz_off + off + nfull * PAGE_SIZE, P2V(frames[nfull]), (size_t)tail);
        }
        /* The read may have yielded the BKL: other tasks ran. The window is still ours (registered above). */
        if (rc < 0) {
            for (uint64_t k = 0; k < n; k++)
                pmm_free(frames[k]);
            kfree(frames);
            pc_io_end(io);
            vfs_iput(ino);
            return 0;
        }
        uint64_t first = 0;
        for (uint64_t k = 0; k < n; k++) {
            uint64_t f = pc_find(ino, idx + k);          /* defensive: never two cache entries for one page */
            if (f) {
                pmm_free(frames[k]);
                if (k == 0)
                    first = f;
                continue;
            }
            f = pc_add_frame(ino, idx + k, frames[k]);
            if (k == 0)
                first = f;
        }
        kfree(frames);
        pc_io_end(io);
        vfs_iput(ino);
        ino->ra_next = idx + n;
        ino->ra_win = (uint32_t)win;
        prof_named(PN_PCFILL, rdtsc() - fill0, n);
        return first;
    }
    size_t len = 0;
    if (ino->data && off < ino->size)
        len = (size_t)MIN((uint64_t)PAGE_SIZE, ino->size - off);
    return pc_insert(ino, idx, ino->data ? ino->data + off : NULL, len);
}

void pagecache_invalidate(struct inode *ino)
{
    uint64_t fl = spin_lock_irqsave(&pc_lock);
    if (!ino->pc_pages) {
        spin_unlock_irqrestore(&pc_lock, fl);
        return;
    }
    for (uint32_t b = 0; b < PC_BUCKETS && ino->pc_pages; b++) {
        struct pc_entry **pp = &buckets[b];
        while (*pp) {
            if ((*pp)->ino == ino)
                drop_locked(pp);
            else
                pp = &(*pp)->next;
        }
    }
    spin_unlock_irqrestore(&pc_lock, fl);
}

void pagecache_stats(struct pagecache_stats *s)
{
    memset(s, 0, sizeof *s);
    uint64_t fl = spin_lock_irqsave(&pc_lock);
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
    spin_unlock_irqrestore(&pc_lock, fl);
}
