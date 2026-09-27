/* Physical memory manager: one bit per 4 KiB frame, built from the Multiboot2 map. */
#include "mm.h"
#include "lib.h"
#include "multiboot2.h"

#define MAX_PHYS (64ULL << 30)            /* manage at most 64 GiB */

extern char _kernel_phys_start[], _kernel_end[];

static uint8_t *bitmap;
static uint64_t bitmap_bytes, max_pfn, free_count, total_count, hint, usable_top;

struct range {
    uint64_t start, end;
};

static inline bool frame_used(uint64_t pfn) { return bitmap[pfn >> 3] & (1u << (pfn & 7)); }
static inline void frame_set(uint64_t pfn)  { bitmap[pfn >> 3] |= (uint8_t)(1u << (pfn & 7)); }
static inline void frame_clr(uint64_t pfn)  { bitmap[pfn >> 3] &= (uint8_t)~(1u << (pfn & 7)); }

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
    uint64_t bm = 0;
    for (uint32_t i = 0; i < bootinfo.mmap_count && !bm; i++) {
        struct mb2_mmap_entry *e = &bootinfo.mmap[i];
        if (e->type != MB2_MMAP_AVAILABLE)
            continue;
        uint64_t s = ALIGN_UP(MAX(e->addr, 0x100000ULL), PAGE_SIZE);
        uint64_t end = MIN(e->addr + e->len, 0x100000000ULL);
        bool moved = true;
        while (moved && s + bitmap_bytes <= end) {
            moved = false;
            for (int r = 0; r < nresv; r++) {
                if (s < resv[r].end && s + bitmap_bytes > resv[r].start) {
                    s = ALIGN_UP(resv[r].end, PAGE_SIZE);
                    moved = true;
                }
            }
        }
        if (s + bitmap_bytes <= end)
            bm = s;
    }
    if (!bm)
        panic("PMM: no room for the frame bitmap (%lu bytes)", (unsigned long)bitmap_bytes);

    bitmap = P2V(bm);
    memset(bitmap, 0xFF, bitmap_bytes);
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
    hint = 0x100000 / PAGE_SIZE;
}

uint64_t pmm_alloc(void)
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

void pmm_free(uint64_t phys)
{
    uint64_t pfn = phys / PAGE_SIZE;
    if (phys & (PAGE_SIZE - 1) || pfn >= max_pfn || !frame_used(pfn)) {
        kprintf("pmm: bad free of %p\n", (void *)phys);
        return;
    }
    frame_clr(pfn);
    free_count++;
    if (pfn < hint)
        hint = pfn;
}

uint64_t pmm_total_pages(void) { return total_count; }
uint64_t pmm_free_pages(void)  { return free_count; }
uint64_t pmm_usable_top(void)  { return usable_top; }
