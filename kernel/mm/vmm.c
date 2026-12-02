/* Virtual memory: 4-level page tables. The kernel half (PML4 entries 256-511)
 * is created once and shared by every address space. */
#include "mm.h"
#include "lib.h"
#include "arch.h"
#include "sched.h"
#include "smp.h"

uint64_t kernel_pml4;
static uint64_t hhdm_size;
static uint64_t nx_bit;

extern char _kernel_end[];

static inline uint64_t *tbl(uint64_t phys)
{
    return (uint64_t *)P2V(phys & PTE_ADDR);
}

uint64_t vmm_nx(void) { return nx_bit; }
uint64_t vmm_hhdm_size(void) { return hhdm_size; }

static uint64_t *next_level(uint64_t *table, uint64_t idx, bool create, bool user)
{
    uint64_t e = table[idx];
    if (e & PTE_P) {
        if (e & PTE_PS)
            return NULL;
        if (user && !(e & PTE_U))
            table[idx] = e | PTE_U;
        return tbl(e);
    }
    if (!create)
        return NULL;
    uint64_t p = pmm_alloc_zero();
    if (!p)
        return NULL;
    table[idx] = p | PTE_P | PTE_W | (user ? PTE_U : 0);
    return tbl(p);
}

static uint64_t *walk(uint64_t pml4, uint64_t va, bool create)
{
    bool user = va < USER_TOP;
    uint64_t *t = tbl(pml4);
    if (!(t = next_level(t, (va >> 39) & 511, create, user))) return NULL;
    if (!(t = next_level(t, (va >> 30) & 511, create, user))) return NULL;
    if (!(t = next_level(t, (va >> 21) & 511, create, user))) return NULL;
    return &t[(va >> 12) & 511];
}

static void map_huge(uint64_t pml4, uint64_t va, uint64_t pa, uint64_t flags)
{
    uint64_t *t = tbl(pml4);
    t = next_level(t, (va >> 39) & 511, true, false);
    if (t)
        t = next_level(t, (va >> 30) & 511, true, false);
    if (!t)
        panic("VMM: out of memory while building the direct map");
    t[(va >> 21) & 511] = (pa & ~0x1FFFFFULL) | flags | PTE_P | PTE_PS;
}

void vmm_init(void)
{
    nx_bit = cpu.nx ? PTE_NX : 0;
    kernel_pml4 = pmm_alloc_zero();
    if (!kernel_pml4)
        panic("VMM: cannot allocate the kernel PML4");
    uint64_t *pml4 = tbl(kernel_pml4);
    for (int i = 256; i < 512; i++) {
        uint64_t p = pmm_alloc_zero();
        if (!p)
            panic("VMM: cannot allocate kernel page tables");
        pml4[i] = p | PTE_P | PTE_W;
    }

    /* Direct map of all RAM (at least 4 GiB so firmware tables and MMIO are reachable). */
    hhdm_size = ALIGN_UP(MAX(pmm_usable_top(), 0x100000000ULL), 0x200000ULL);
    for (uint64_t pa = 0; pa < hhdm_size; pa += 0x200000)
        map_huge(kernel_pml4, HHDM_BASE + pa, pa, PTE_W | nx_bit);

    /* The kernel image at -2 GiB. */
    uint64_t kend = ALIGN_UP((uint64_t)_kernel_end - KERNEL_VMA, 0x200000ULL);
    for (uint64_t pa = 0; pa < kend; pa += 0x200000)
        map_huge(kernel_pml4, KERNEL_VMA + pa, pa, PTE_W);

    write_cr3(kernel_pml4);
}

int vmm_map(uint64_t pml4, uint64_t va, uint64_t pa, uint64_t flags)
{
    uint64_t *pte = walk(pml4, va, true);
    if (!pte)
        return -1;
    bool was_present = (*pte & PTE_P) != 0;
    *pte = (pa & PTE_ADDR) | flags | PTE_P;
    if (was_present && va < USER_TOP)
        tlb_note_page(pml4, va);           /* WP-246/310: single-page invlpg shootdown (coalesces to CR3 if >1 page) */
    if (vmm_current() == (pml4 & PTE_ADDR))
        invlpg(va);
    return 0;
}

uint64_t vmm_unmap(uint64_t pml4, uint64_t va)
{
    uint64_t *pte = walk(pml4, va, false);
    if (!pte || !(*pte & PTE_P))
        return 0;
    uint64_t pa = *pte & PTE_ADDR;
    *pte = 0;
    if (va < USER_TOP)
        tlb_note_page(pml4, va);           /* WP-246/310: single-page invlpg shootdown (coalesces to CR3 if >1 page) */
    if (vmm_current() == (pml4 & PTE_ADDR))
        invlpg(va);
    return pa;
}

/* Hierarchical range unmap: skips non-present PML4/PDPT/PD subtrees in O(1)
 * instead of walking 4 KiB at a time across multi-GiB sparse reservations
 * (OpenJDK compressed-oops heap, LLVM/Mesa arenas, ld.so). */
void vmm_unmap_range(uint64_t pml4, uint64_t start, uint64_t end)
{
    if (start >= end)
        return;
    if (end > USER_TOP)
        end = USER_TOP;
    uint64_t *t4 = tbl(pml4);
    uint64_t va = ALIGN_DOWN(start, PAGE_SIZE);
    uint64_t unmapped = 0, last_va = 0;

    while (va < end) {
        uint64_t i4 = (va >> 39) & 511;
        if (!(t4[i4] & PTE_P)) {
            uint64_t next = (va & ~((1ULL << 39) - 1)) + (1ULL << 39);
            if (next <= va || next >= end)
                break;
            va = next;
            continue;
        }
        uint64_t *t3 = tbl(t4[i4]);
        uint64_t i3 = (va >> 30) & 511;
        if (!(t3[i3] & PTE_P) || (t3[i3] & PTE_PS)) {
            uint64_t next = (va & ~((1ULL << 30) - 1)) + (1ULL << 30);
            if (next <= va || next >= end)
                break;
            va = next;
            continue;
        }
        uint64_t *t2 = tbl(t3[i3]);
        uint64_t i2 = (va >> 21) & 511;
        if (!(t2[i2] & PTE_P) || (t2[i2] & PTE_PS)) {
            uint64_t next = (va & ~((1ULL << 21) - 1)) + (1ULL << 21);
            if (next <= va || next >= end)
                break;
            va = next;
            continue;
        }
        uint64_t *t1 = tbl(t2[i2]);
        uint64_t i1 = (va >> 12) & 511;
        uint64_t pt_end = (va & ~((1ULL << 21) - 1)) + (1ULL << 21);
        if (pt_end > end)
            pt_end = end;
        for (; va < pt_end; va += PAGE_SIZE, i1++) {
            uint64_t e = t1[i1];
            if (!(e & PTE_P))
                continue;
            uint64_t pa = e & PTE_ADDR;
            t1[i1] = 0;
            if (unmapped == 0)
                tlb_note_page(pml4, va);
            else if (unmapped == 1)
                tlb_note(pml4);
            page_unref(pa);
            unmapped++;
            last_va = va;
        }
    }
    if (unmapped == 1) {
        if (vmm_current() == (pml4 & PTE_ADDR))
            invlpg(last_va);
    } else if (unmapped > 1) {
        if (vmm_current() == (pml4 & PTE_ADDR))
            write_cr3(pml4);
    }
}

/* Hierarchical range mprotect: updates present PTEs in [start, end), skipping
 * empty page-table subtrees in O(1) and coalescing TLB invalidation. */
void vmm_protect_range(uint64_t pml4, uint64_t start, uint64_t end, uint32_t prot)
{
    if (start >= end)
        return;
    if (end > USER_TOP)
        end = USER_TOP;
    uint64_t *t4 = tbl(pml4);
    uint64_t va = ALIGN_DOWN(start, PAGE_SIZE);
    uint64_t nx = vmm_nx();
    uint64_t changed = 0, last_va = 0;

    while (va < end) {
        uint64_t i4 = (va >> 39) & 511;
        if (!(t4[i4] & PTE_P)) {
            uint64_t next = (va & ~((1ULL << 39) - 1)) + (1ULL << 39);
            if (next <= va || next >= end)
                break;
            va = next;
            continue;
        }
        uint64_t *t3 = tbl(t4[i4]);
        uint64_t i3 = (va >> 30) & 511;
        if (!(t3[i3] & PTE_P) || (t3[i3] & PTE_PS)) {
            uint64_t next = (va & ~((1ULL << 30) - 1)) + (1ULL << 30);
            if (next <= va || next >= end)
                break;
            va = next;
            continue;
        }
        uint64_t *t2 = tbl(t3[i3]);
        uint64_t i2 = (va >> 21) & 511;
        if (!(t2[i2] & PTE_P) || (t2[i2] & PTE_PS)) {
            uint64_t next = (va & ~((1ULL << 21) - 1)) + (1ULL << 21);
            if (next <= va || next >= end)
                break;
            va = next;
            continue;
        }
        uint64_t *t1 = tbl(t2[i2]);
        uint64_t i1 = (va >> 12) & 511;
        uint64_t pt_end = (va & ~((1ULL << 21) - 1)) + (1ULL << 21);
        if (pt_end > end)
            pt_end = end;
        for (; va < pt_end; va += PAGE_SIZE, i1++) {
            uint64_t e = t1[i1];
            if (!(e & PTE_P))
                continue;
            uint64_t frame = e & PTE_ADDR;
            uint64_t bits = PTE_U;
            if (e & PTE_SHM) {
                bits |= PTE_SHM;
                if (prot & VMA_PROT_WRITE)
                    bits |= PTE_W;
            } else if (e & PTE_COW) {
                bits |= PTE_COW;
            } else if (prot & VMA_PROT_WRITE) {
                bits |= PTE_W;
            }
            if (!(prot & VMA_PROT_EXEC))
                bits |= nx;
            uint64_t ne = frame | bits | PTE_P;
            if (ne != e) {
                t1[i1] = ne;
                changed++;
                last_va = va;
            }
        }
    }
    if (changed == 1) {
        tlb_note_page(pml4, last_va);
        if (vmm_current() == (pml4 & PTE_ADDR))
            invlpg(last_va);
    } else if (changed > 1) {
        tlb_note(pml4);
        if (vmm_current() == (pml4 & PTE_ADDR))
            write_cr3(pml4);
    }
}

uint64_t vmm_query(uint64_t pml4, uint64_t va)
{
    uint64_t *pte = walk(pml4, va, false);
    return (pte && (*pte & PTE_P)) ? *pte : 0;
}

uint64_t vmm_new_space(void)
{
    uint64_t p = pmm_alloc_zero();
    if (!p)
        return 0;
    uint64_t *n = tbl(p), *k = tbl(kernel_pml4);
    for (int i = 256; i < 512; i++)
        n[i] = k[i];
    return p;
}

void vmm_free_space(uint64_t pml4)
{
    if (!pml4 || pml4 == kernel_pml4)
        return;
    uint64_t *t4 = tbl(pml4);
    for (int i4 = 0; i4 < 256; i4++) {
        if (!(t4[i4] & PTE_P))
            continue;
        uint64_t *t3 = tbl(t4[i4]);
        for (int i3 = 0; i3 < 512; i3++) {
            if (!(t3[i3] & PTE_P))
                continue;
            uint64_t *t2 = tbl(t3[i3]);
            for (int i2 = 0; i2 < 512; i2++) {
                if (!(t2[i2] & PTE_P) || (t2[i2] & PTE_PS))
                    continue;
                uint64_t *t1 = tbl(t2[i2]);
                for (int i1 = 0; i1 < 512; i1++)
                    if (t1[i1] & PTE_P)
                        page_unref(t1[i1] & PTE_ADDR);
                pmm_free(t2[i2] & PTE_ADDR);
            }
            pmm_free(t3[i3] & PTE_ADDR);
        }
        pmm_free(t4[i4] & PTE_ADDR);
    }
    pmm_free(pml4);
}

/* Fork: share frames with COW instead of eagerly copying them.
 *   writable page  -> both PTEs become read-only + PTE_COW, refcount bumped
 *   read-only page -> simply shared (no fault will ever try to write it)
 * A present user page whose frame is outside the pmm range (phys >= usable_top,
 * e.g. a hypothetical direct MMIO/framebuffer mapping) is never refcounted or
 * shared this way - the pmm has no page_info entry for it, so page_ref/unref on
 * it would silently do nothing and the frame could end up used by both address
 * spaces with no way to know when it's safe to unmap the device resource. Those
 * pages keep the old eager-copy behaviour. In this kernel today no such mapping
 * exists (checked: kernel/gui/gui.c never calls vmm_map for the framebuffer or
 * app window surfaces - present() copies through uok()'d user memory instead),
 * so this branch is currently dead but kept as a safety net. */
uint64_t vmm_clone_space(uint64_t src)
{
    uint64_t dst = vmm_new_space();
    if (!dst)
        return 0;
    uint64_t *s4 = tbl(src);
    for (uint64_t i4 = 0; i4 < 256; i4++) {
        if (!(s4[i4] & PTE_P))
            continue;
        uint64_t *s3 = tbl(s4[i4]);
        for (uint64_t i3 = 0; i3 < 512; i3++) {
            if (!(s3[i3] & PTE_P))
                continue;
            uint64_t *s2 = tbl(s3[i3]);
            for (uint64_t i2 = 0; i2 < 512; i2++) {
                if (!(s2[i2] & PTE_P) || (s2[i2] & PTE_PS))
                    continue;
                uint64_t *s1 = tbl(s2[i2]);
                for (uint64_t i1 = 0; i1 < 512; i1++) {
                    uint64_t e = s1[i1];
                    if (!(e & PTE_P))
                        continue;
                    uint64_t va = (i4 << 39) | (i3 << 30) | (i2 << 21) | (i1 << 12);
                    uint64_t frame = e & PTE_ADDR;

                    if (frame >= pmm_usable_top()) {
                        /* Not pmm RAM: fall back to the old eager copy. */
                        uint64_t np = pmm_alloc();
                        if (!np || vmm_map(dst, va, np, e & (PTE_W | PTE_U | PTE_NX)) < 0) {
                            if (np)
                                pmm_free(np);
                            vmm_free_space(dst);
                            return 0;
                        }
                        memcpy(P2V(np), P2V(frame), PAGE_SIZE);
                        continue;
                    }

                    uint64_t flags = e & (PTE_U | PTE_NX);
                    if (e & PTE_SHM) {
                        flags |= PTE_SHM | (e & PTE_W);       /* shared memory object: no COW */
                    } else if (e & PTE_W) {
                        s1[i1] = (e & ~PTE_W) | PTE_COW;       /* parent becomes COW too */
                        flags |= PTE_COW;
                    } else if (e & PTE_COW) {
                        flags |= PTE_COW;
                    }
                    /* else: already read-only, plain share */
                    page_ref(frame);
                    if (vmm_map(dst, va, frame, flags) < 0) {
                        page_unref(frame);
                        vmm_free_space(dst);
                        return 0;
                    }
                }
            }
        }
    }
    if (vmm_current() == (src & PTE_ADDR))
        write_cr3(src);                    /* reload CR3: parent's now-COW PTEs must be re-walked */
    tlb_note(src);                         /* WP-246: threads of the parent on other CPUs may cache writable PTEs */
    return dst;
}

/* Resolve a copy-on-write write fault at `va` in address space `pml4`. Returns
 * false if the page isn't a COW page (caller should treat the fault as fatal). */
bool vmm_resolve_cow(uint64_t pml4, uint64_t va)
{
    struct mm *cur_mm = (current && current->mm && current->mm->pml4 == (pml4 & PTE_ADDR)) ? current->mm : NULL;
    uint64_t fl = cur_mm ? mm_lock(cur_mm) : 0;
    uint64_t *pte = walk(pml4, va, false);
    if (!pte || !(*pte & PTE_P) || !(*pte & PTE_COW)) {
        if (cur_mm)
            mm_unlock(cur_mm, fl);
        return false;
    }
    uint64_t frame = *pte & PTE_ADDR;
    /* WP-213: page-cache pages are mapped COW even into read-only VMAs; a write
     * the VMA doesn't allow must stay a fault. (Addresses with no VMA keep the
     * old always-resolve behaviour.) */
    if (cur_mm) {
        struct vma *cv = vma_find(current, va);
        if (cv && !(cv->prot & VMA_PROT_WRITE)) {
            mm_unlock(cur_mm, fl);
            return false;
        }
    }
    uint64_t flags = (*pte & (PTE_U | PTE_NX)) | PTE_W;
    if (page_refs(frame) <= 1) {
        *pte = (frame & PTE_ADDR) | flags | PTE_P;     /* sole owner: just make it writable */
    } else {
        uint64_t np = pmm_alloc();
        if (!np) {
            if (cur_mm)
                mm_unlock(cur_mm, fl);
            return false;                              /* OOM: let the caller kill the task */
        }
        memcpy(P2V(np), P2V(frame), PAGE_SIZE);
        *pte = (np & PTE_ADDR) | flags | PTE_P;
        tlb_note_page(pml4, va);                       /* WP-246/310: single-page invlpg shootdown on other CPUs */
        page_unref(frame);
    }
    if (vmm_current() == (pml4 & PTE_ADDR))
        invlpg(va);
    if (cur_mm)
        mm_unlock(cur_mm, fl);
    return true;
}

/* WP-300: resolve a COW write fault under t->mm->lock without the BKL when no cross-CPU TLB shootdown is needed. */
bool vmm_resolve_cow_fast(struct task *t, uint64_t va)
{
    struct mm *mm = t->mm;
    bool single_cpu = (__atomic_load_n(&mm->cpu_mask, __ATOMIC_ACQUIRE) & ~(1ULL << this_cpu()->id)) == 0;
    uint64_t *pte = walk(mm->pml4, va, false);
    if (!pte || !(*pte & PTE_P) || !(*pte & PTE_COW))
        return false;
    uint64_t frame = *pte & PTE_ADDR;
    if (page_refs(frame) > 1 && !single_cpu)
        return false;
    struct vma *cv = vma_find(t, va);
    if (cv && !(cv->prot & VMA_PROT_WRITE))
        return false;
    uint64_t flags = (*pte & (PTE_U | PTE_NX)) | PTE_W;
    if (page_refs(frame) <= 1) {
        *pte = (frame & PTE_ADDR) | flags | PTE_P;
    } else {
        uint64_t np = pmm_alloc();
        if (!np)
            return false;
        memcpy(P2V(np), P2V(frame), PAGE_SIZE);
        *pte = (np & PTE_ADDR) | flags | PTE_P;
        page_unref(frame);
    }
    invlpg(va);
    return true;
}

uint64_t vmm_user_pages(uint64_t pml4)
{
    if (!pml4 || pml4 == kernel_pml4)
        return 0;
    uint64_t count = 0;
    uint64_t *t4 = tbl(pml4);
    for (int i4 = 0; i4 < 256; i4++) {
        if (!(t4[i4] & PTE_P))
            continue;
        uint64_t *t3 = tbl(t4[i4]);
        for (int i3 = 0; i3 < 512; i3++) {
            if (!(t3[i3] & PTE_P))
                continue;
            uint64_t *t2 = tbl(t3[i3]);
            for (int i2 = 0; i2 < 512; i2++) {
                if (!(t2[i2] & PTE_P) || (t2[i2] & PTE_PS))
                    continue;
                uint64_t *t1 = tbl(t2[i2]);
                for (int i1 = 0; i1 < 512; i1++)
                    if (t1[i1] & PTE_P)
                        count++;
            }
        }
    }
    return count;
}

bool vmm_user_ok(uint64_t pml4, uint64_t va, uint64_t len, bool write)
{
    if (len == 0)
        return true;
    if (va >= USER_TOP || len > USER_TOP - va)
        return false;
    /* VMA-aware only for the caller's own address space (always true today -
     * every call site passes current->pml4); anything else falls back to the
     * old present-pages-only check. */
    struct task *t = (current && current->mm && current->mm->pml4 == pml4) ? current : NULL;
    for (uint64_t p = ALIGN_DOWN(va, PAGE_SIZE); p < va + len; p += PAGE_SIZE) {
        uint64_t e = vmm_query(pml4, p);
        if (!(e & PTE_P) || !(e & PTE_U)) {
            /* Not yet faulted in: a valid mmap'd-but-untouched page must be
             * accepted and faulted in here, not rejected (e.g. read() into a
             * fresh mmap buffer). */
            if (!t || !vmm_fault(t, p, write, false))
                return false;
            continue;
        }
        if (write && !(e & PTE_W)) {
            if (e & PTE_COW) {
                if (!vmm_resolve_cow(pml4, p))
                    return false;
            } else if (!t || !vmm_fault(t, p, write, false)) {
                return false;
            }
        }
    }
    return true;
}
