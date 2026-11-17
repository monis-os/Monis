/* Physical memory manager: one bit per 4 KiB frame, built from the Multiboot2 map. */
#include "mm.h"
#include "lib.h"
#include "multiboot2.h"
#include "prof.h"
#include "arch.h"
#include "smp.h"

#define MAX_PHYS (64ULL << 30)            /* manage at most 64 GiB */

extern char _kernel_phys_start[], _kernel_end[];

static uint8_t *bitmap;
static uint64_t bitmap_bytes, max_pfn, free_count, total_count, hint, usable_top;

/* One refcount per usable frame (indexed by PFN), for COW sharing (WP-191). Frames
 * outside [0, max_pfn) - MMIO, framebuffer, anything not handed out by pmm_alloc* -
 * have no entry and must never be passed to page_ref/page_unref. */
struct page_info { uint32_t refs; };
static struct page_info *pages;
static bool warned_bad_free;

/* WP-250: leaf lock of the frame allocator: bitmap, free_count, hint and the refcount reset. Lock order is
 * BKL -> heap -> pmm; nothing is called while it is held (no kprintf, no profiler, no tlb code). */
static spinlock_t pmm_lock = SPINLOCK_INIT;

struct range {
    uint64_t start, end;
};

static inline bool frame_used(uint64_t pfn) { return bitmap[pfn >> 3] & (1u << (pfn & 7)); }
static inline void frame_set(uint64_t pfn)  { bitmap[pfn >> 3] |= (uint8_t)(1u << (pfn & 7)); }
static inline void frame_clr(uint64_t pfn)  { bitmap[pfn >> 3] &= (uint8_t)~(1u << (pfn & 7)); }

/* Find `bytes` of contiguous available memory below 4 GiB, clear of `nresv` reserved
 * ranges (used for both the bitmap and the page_info array, in that order). */
static uint64_t find_room(struct range *resv, int nresv, uint64_t bytes)
{
    for (uint32_t i = 0; i < bootinfo.mmap_count; i++) {
        struct mb2_mmap_entry *e = &bootinfo.mmap[i];
        if (e->type != MB2_MMAP_AVAILABLE)
            continue;
        uint64_t s = ALIGN_UP(MAX(e->addr, 0x100000ULL), PAGE_SIZE);
        uint64_t end = MIN(e->addr + e->len, 0x100000000ULL);
        bool moved = true;
        while (moved && s + bytes <= end) {
            moved = false;
            for (int r = 0; r < nresv; r++) {
                if (s < resv[r].end && s + bytes > resv[r].start) {
                    s = ALIGN_UP(resv[r].end, PAGE_SIZE);
                    moved = true;
                }
            }
        }
        if (s + bytes <= end)
            return s;
    }
    return 0;
}

static void reserve(uint64_t start, uint64_t end)
{
    uint64_t last = ALIGN_UP(end, PAGE_SIZE) / PAGE_SIZE;
    for (uint64_t pfn = start / PAGE_SIZE; pfn < last && pfn < max_pfn; pfn++) {
        if (!frame_used(pfn)) {
            frame_set(pfn);
            free_count--;
        }
    }
}

void pmm_init(void)
{
    struct range resv[3 + BOOT_MAX_MODS];
    int nresv = 0;
    resv[nresv++] = (struct range){ 0, 0x100000 };
    resv[nresv++] = (struct range){ (uint64_t)_kernel_phys_start, (uint64_t)_kernel_end - KERNEL_VMA };
    resv[nresv++] = (struct range){ bootinfo.mbi_start, bootinfo.mbi_end };
    for (uint32_t i = 0; i < bootinfo.mod_count; i++)
        resv[nresv++] = (struct range){ bootinfo.mods[i].start, bootinfo.mods[i].end };

    for (uint32_t i = 0; i < bootinfo.mmap_count; i++) {
        struct mb2_mmap_entry *e = &bootinfo.mmap[i];
        if (e->type == MB2_MMAP_AVAILABLE && e->addr + e->len > usable_top)
            usable_top = e->addr + e->len;
    }
    if (usable_top > MAX_PHYS)
        usable_top = MAX_PHYS;
    if (usable_top < 0x200000)
        panic("PMM: no usable memory in the boot memory map");
    max_pfn = usable_top / PAGE_SIZE;
    bitmap_bytes = (max_pfn + 7) / 8;

    /* Find room for the bitmap: available, below 4 GiB, clear of everything reserved. */
    uint64_t bm = find_room(resv, nresv, bitmap_bytes);
    if (!bm)
        panic("PMM: no room for the frame bitmap (%lu bytes)", (unsigned long)bitmap_bytes);

    /* Find room for the page_info array the same way, now also avoiding the bitmap. */
    uint64_t pages_bytes = max_pfn * sizeof(struct page_info);
    struct range resv2[4 + BOOT_MAX_MODS];
    memcpy(resv2, resv, (size_t)nresv * sizeof resv[0]);
    resv2[nresv] = (struct range){ bm, bm + bitmap_bytes };
    uint64_t pg = find_room(resv2, nresv + 1, pages_bytes);
    if (!pg)
        panic("PMM: no room for the page_info array (%lu bytes)", (unsigned long)pages_bytes);

    bitmap = P2V(bm);
    memset(bitmap, 0xFF, bitmap_bytes);
    pages = P2V(pg);
    memset(pages, 0, pages_bytes);
    free_count = 0;
    for (uint32_t i = 0; i < bootinfo.mmap_count; i++) {
        struct mb2_mmap_entry *e = &bootinfo.mmap[i];
        if (e->type != MB2_MMAP_AVAILABLE)
            continue;
        uint64_t first = ALIGN_UP(e->addr, PAGE_SIZE) / PAGE_SIZE;
        uint64_t last = ALIGN_DOWN(e->addr + e->len, PAGE_SIZE) / PAGE_SIZE;
        for (uint64_t pfn = first; pfn < last && pfn < max_pfn; pfn++) {
            if (frame_used(pfn)) {
                frame_clr(pfn);
                free_count++;
            }
        }
    }
    total_count = free_count;
    for (int r = 0; r < nresv; r++)
        reserve(resv[r].start, resv[r].end);
    reserve(bm, bm + bitmap_bytes);
    reserve(pg, pg + pages_bytes);
    hint = 0x100000 / PAGE_SIZE;
}

static uint64_t pmm_alloc_scan(void);

uint64_t pmm_alloc(void)
{
    uint64_t t0 = rdtsc();
    uint64_t fl = spin_lock_irqsave(&pmm_lock);
    uint64_t p = pmm_alloc_scan();
    spin_unlock_irqrestore(&pmm_lock, fl);
    prof_named(PN_PMM, rdtsc() - t0, 0);
    return p;
}

uint64_t pmm_alloc_contig(size_t npages)
{
    if (npages == 0) npages = 1;
    if (npages == 1) return pmm_alloc_zero();
    uint64_t fl = spin_lock_irqsave(&pmm_lock);
    uint64_t run = 0;
    uint64_t start_pfn = 0;
    uint64_t found = 0;
    for (uint64_t pfn = 0x100000 / PAGE_SIZE; pfn < max_pfn; pfn++) {
        if (!frame_used(pfn)) {
            if (run == 0) start_pfn = pfn;
            if (++run == npages) {
                for (uint64_t j = 0; j < npages; j++) {
                    frame_set(start_pfn + j);
                    free_count--;
                    __atomic_store_n(&pages[start_pfn + j].refs, 1, __ATOMIC_RELEASE);
                }
                found = start_pfn * PAGE_SIZE;
                break;
            }
        } else {
            run = 0;
        }
    }
    spin_unlock_irqrestore(&pmm_lock, fl);
    if (found)
        memset(P2V(found), 0, npages * PAGE_SIZE);
    return found;
}

static uint64_t pmm_alloc_scan(void)
{
    uint64_t start = hint >> 3;
    for (uint64_t k = 0; k < bitmap_bytes; k++) {
        uint64_t byte = (start + k) % bitmap_bytes;
        if (bitmap[byte] == 0xFF)
            continue;
        for (int bit = 0; bit < 8; bit++) {
            uint64_t pfn = byte * 8 + (uint64_t)bit;
            if (pfn >= max_pfn)
                break;
            if (!frame_used(pfn)) {
                frame_set(pfn);
                free_count--;
                hint = pfn + 1;
                __atomic_store_n(&pages[pfn].refs, 1, __ATOMIC_RELEASE);
                return pfn * PAGE_SIZE;
            }
        }
    }
    return 0;
}

uint64_t pmm_alloc_zero(void)
{
    uint64_t p = pmm_alloc();
    if (p)
        memset(P2V(p), 0, PAGE_SIZE);
    return p;
}

void pmm_free_now(uint64_t phys)
{
    uint64_t pfn = phys / PAGE_SIZE;
    uint64_t fl = spin_lock_irqsave(&pmm_lock);
    if (phys & (PAGE_SIZE - 1) || pfn >= max_pfn || !frame_used(pfn)) {
        spin_unlock_irqrestore(&pmm_lock, fl);
        kprintf("pmm: bad free of %p\n", (void *)phys);
        return;
    }
    uint32_t refs = pages[pfn].refs;
    bool warn = refs > 1 && !warned_bad_free;
    if (warn)
        warned_bad_free = true;
    __atomic_store_n(&pages[pfn].refs, 0, __ATOMIC_RELEASE);
    frame_clr(pfn);
    free_count++;
    if (pfn < hint)
        hint = pfn;
    spin_unlock_irqrestore(&pmm_lock, fl);
    if (warn)
        kprintf("pmm: pmm_free of %p with refs=%u (bug: use page_unref)\n", (void *)phys, refs);
}

/* WP-246: a frame whose last PTE was just removed must not be reused before every CPU that may still cache
 * the translation has flushed it; while a shootdown is pending the free is deferred to tlb_sync(). */
void pmm_free(uint64_t phys)
{
    if (!tlb_defer_free(phys))
        pmm_free_now(phys);
}

void page_ref(uint64_t phys)
{
    uint64_t pfn = phys / PAGE_SIZE;
    if (pfn >= max_pfn)
        return;                            /* not pmm-managed (MMIO/framebuffer): no-op */
    __atomic_add_fetch(&pages[pfn].refs, 1, __ATOMIC_ACQ_REL);
}

void page_unref(uint64_t phys)
{
    uint64_t pfn = phys / PAGE_SIZE;
    if (pfn >= max_pfn)
        return;                            /* not pmm-managed: nothing to release */
    uint32_t old = __atomic_load_n(&pages[pfn].refs, __ATOMIC_ACQUIRE);
    while (old > 1) {
        if (__atomic_compare_exchange_n(&pages[pfn].refs, &old, old - 1, false, __ATOMIC_ACQ_REL, __ATOMIC_ACQUIRE))
            return;
    }
    pmm_free(phys);
}

uint32_t page_refs(uint64_t phys)
{
    uint64_t pfn = phys / PAGE_SIZE;
    return pfn >= max_pfn ? 0 : __atomic_load_n(&pages[pfn].refs, __ATOMIC_ACQUIRE);
}

uint64_t pmm_total_pages(void) { return total_count; }
uint64_t pmm_free_pages(void)  { return free_count; }
uint64_t pmm_usable_top(void)  { return usable_top; }
