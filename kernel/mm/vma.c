/* Per-task VMA list, demand paging, and the mechanics behind Linux mmap/munmap/
 * mprotect (WP-193, M2 stage 2). ELF PT_LOAD segments, the brk heap, the user
 * stack and every mmap() are all VMAs; Stage 3 will move this list into a
 * shared struct mm for threads, so every access goes through these functions
 * rather than task->vmas directly. */
#include "mm.h"
#include "fs.h"
#include "sched.h"
#include "lib.h"
#include "prof.h"

uint64_t st_fast_faults;

struct vma *vma_find(struct task *t, uint64_t addr)
{
    uint64_t fl = mm_lock(t->mm);
    for (struct vma *v = t->mm->vmas; v; v = v->next)
        if (addr >= v->start && addr < v->end) {
            mm_unlock(t->mm, fl);
            return v;
        }
    mm_unlock(t->mm, fl);
    return NULL;
}

bool vma_overlaps(struct task *t, uint64_t start, uint64_t end)
{
    uint64_t fl = mm_lock(t->mm);
    for (struct vma *v = t->mm->vmas; v; v = v->next)
        if (start < v->end && end > v->start) {
            mm_unlock(t->mm, fl);
            return true;
        }
    mm_unlock(t->mm, fl);
    return false;
}

/* Inserts a new VMA in sorted order. Caller must ensure [start,end) does not
 * overlap an existing VMA (vma_remove_range first for MAP_FIXED). */
struct vma *vma_insert(struct task *t, uint64_t start, uint64_t end, uint32_t prot,
                        uint32_t flags, struct inode *ino, uint64_t off)
{
    struct vma *n = kzalloc(sizeof *n);
    if (!n)
        return NULL;
    n->start = start;
    n->end = end;
    n->prot = prot;
    n->flags = flags;
    n->ino = ino;
    n->off = off;
    if (ino)
        vfs_iref(ino);

    uint64_t fl = mm_lock(t->mm);
    struct vma **pp = &t->mm->vmas;
    while (*pp && (*pp)->start < start)
        pp = &(*pp)->next;
    n->next = *pp;
    *pp = n;
    mm_unlock(t->mm, fl);
    return n;
}

/* Split the VMA covering `addr` into two adjacent VMAs at `addr`. No-op (0) if
 * addr already is a boundary or unmapped; -1 only on allocation failure. */
int vma_split(struct task *t, uint64_t addr)
{
    uint64_t fl = mm_lock(t->mm);
    struct vma *v = vma_find(t, addr);
    if (!v || addr == v->start) {
        mm_unlock(t->mm, fl);
        return 0;
    }
    struct vma *n = kzalloc(sizeof *n);
    if (!n) {
        mm_unlock(t->mm, fl);
        return -1;
    }
    n->start = addr;
    n->end = v->end;
    n->prot = v->prot;
    n->flags = v->flags;
    n->ino = v->ino;
    n->shm = v->shm;
    n->off = (v->ino || v->shm) ? v->off + (addr - v->start) : 0;
    if (n->ino)
        vfs_iref(n->ino);
    if (n->shm)
        shm_ref(n->shm);
    v->end = addr;
    n->next = v->next;
    v->next = n;
    mm_unlock(t->mm, fl);
    return 0;
}

static void vma_unmap_pages(struct task *t, uint64_t start, uint64_t end)
{
    for (uint64_t va = start; va < end; va += PAGE_SIZE) {
        uint64_t f = vmm_unmap(t->mm->pml4, va);
        if (f)
            page_unref(f);
    }
}

/* Splits at both ends, then unlinks and frees every VMA (or VMA remnant) fully
 * inside [start,end), unmapping and unref'ing its present pages. */
void vma_remove_range(struct task *t, uint64_t start, uint64_t end)
{
    uint64_t fl = mm_lock(t->mm);
    vma_split(t, start);
    vma_split(t, end);
    struct vma **pp = &t->mm->vmas;
    while (*pp) {
        struct vma *v = *pp;
        if (v->start >= start && v->end <= end && v->start < end) {
            vma_unmap_pages(t, v->start, v->end);
            *pp = v->next;
            if (v->ino)
                vfs_iput(v->ino);
            if (v->shm)
                shm_unref(v->shm);
            kfree(v);
        } else {
            pp = &v->next;
        }
    }
    mm_unlock(t->mm, fl);
}

void vma_free_all(struct task *t)
{
    uint64_t fl = mm_lock(t->mm);
    struct vma *v = t->mm->vmas;
    t->mm->vmas = NULL;
    mm_unlock(t->mm, fl);
    while (v) {
        struct vma *next = v->next;
        if (v->ino)
            vfs_iput(v->ino);
        if (v->shm)
            shm_unref(v->shm);
        kfree(v);
        v = next;
    }
}

int vma_clone_list(struct task *dst, struct task *src)
{
    uint64_t fl = mm_lock(src->mm);
    struct vma **pp = &dst->mm->vmas;
    for (struct vma *v = src->mm->vmas; v; v = v->next) {
        struct vma *n = kzalloc(sizeof *n);
        if (!n) {
            mm_unlock(src->mm, fl);
            vma_free_all(dst);
            return -1;
        }
        *n = *v;
        n->next = NULL;
        if (n->ino)
            vfs_iref(n->ino);
        if (n->shm)
            shm_ref(n->shm);
        *pp = n;
        pp = &n->next;
    }
    mm_unlock(src->mm, fl);
    return 0;
}

/* Update prot on [start,end) (already split to VMA boundaries by the caller's
 * mprotect path) and fix up present PTEs: keep COW pages read-only (COW
 * resolution re-checks the VMA's prot when it makes the page writable), plain
 * present pages get W set/cleared and NX set/cleared directly. */
int vma_protect(struct task *t, uint64_t start, uint64_t end, uint32_t prot)
{
    uint64_t fl = mm_lock(t->mm);
    vma_split(t, start);
    vma_split(t, end);
    bool any = false;
    uint64_t nx = vmm_nx();
    for (struct vma *v = t->mm->vmas; v; v = v->next) {
        if (v->start >= end || v->end <= start)
            continue;
        if (v->start < start || v->end > end)
            continue;   /* only whole VMAs after the split above are touched */
        any = true;
        v->prot = prot;
        for (uint64_t va = v->start; va < v->end; va += PAGE_SIZE) {
            uint64_t e = vmm_query(t->mm->pml4, va);
            if (!(e & PTE_P))
                continue;
            uint64_t flags = e & PTE_ADDR;
            uint64_t bits = PTE_U;
            if (e & PTE_SHM) {
                bits |= PTE_SHM;
                if (prot & VMA_PROT_WRITE)
                    bits |= PTE_W;
            } else if (e & PTE_COW) {
                bits |= PTE_COW;                 /* stays read-only; COW resolves against the new prot */
            } else if (prot & VMA_PROT_WRITE) {
                bits |= PTE_W;
            }
            if (!(prot & VMA_PROT_EXEC))
                bits |= nx;
            vmm_map(t->mm->pml4, va, flags, bits);
        }
    }
    mm_unlock(t->mm, fl);
    return any ? 0 : -1;
}

/* Grows or shrinks the single contiguous heap VMA starting at `start` (both
 * page-aligned) to end at `new_end`. Used by both the eager Monis brk/sbrk
 * (which maps/unmaps pages itself, then calls this to keep the VMA in sync)
 * and the lazy Linux brk (pages come on fault; only the VMA moves). */
void vma_heap_sync(struct task *t, uint64_t start, uint64_t new_end)
{
    uint64_t fl = mm_lock(t->mm);
    struct vma *v = vma_find(t, start);
    uint64_t old_end = v ? v->end : start;
    if (new_end > old_end) {
        if (v)
            v->end = new_end;
        else
            vma_insert(t, start, new_end, VMA_PROT_READ | VMA_PROT_WRITE, VMA_ANON, NULL, 0);
    } else if (new_end < old_end) {
        vma_remove_range(t, new_end, old_end);
    }
    mm_unlock(t->mm, fl);
}

/* Top-down placement for mmap() with no hint: the highest gap of `len` bytes
 * strictly below `below`, page-aligned. Small VMA counts make an O(n log n)
 * scan-and-sort unnecessary; walk candidate addresses against the sorted list. */
uint64_t vma_find_gap_topdown(struct task *t, uint64_t below, uint64_t len)
{
    uint64_t fl = mm_lock(t->mm);
    uint64_t candidate = ALIGN_DOWN(below - len, PAGE_SIZE);
    for (;;) {
        struct vma *hit = NULL;
        for (struct vma *v = t->mm->vmas; v; v = v->next) {
            if (candidate < v->end && candidate + len > v->start) {
                hit = v;
                break;
            }
        }
        if (!hit) {
            mm_unlock(t->mm, fl);
            return candidate;
        }
        if (hit->start < PAGE_SIZE || hit->start - PAGE_SIZE < len) {
            mm_unlock(t->mm, fl);
            return 0;                    /* out of address space */
        }
        candidate = ALIGN_DOWN(hit->start - len, PAGE_SIZE);
    }
}

/* WP-300: lock-free (no-BKL) fast path for user-mode page faults under t->mm->lock.
 * Handles:
 *   1. Stale TLB / already-resolved faults (another CPU mapped or widened the PTE).
 *   2. Single-CPU-active or sole-owner COW write faults.
 *   3. Anonymous demand-zero faults (stack, brk, MAP_ANONYMOUS).
 *   4. File-backed read/exec faults that hit in the page cache (plus 16-page fault-around).
 * Returns false on any miss, shm fault, cross-CPU COW shootdown, OOM, or protection violation
 * so the caller falls back cleanly to the BKL path. */
bool vmm_fault_fast(struct task *t, uint64_t va, uint64_t err)
{
    if (!t || !t->mm || va >= USER_TOP)
        return false;
    uint64_t f0 = rdtsc();
    uint64_t fl = mm_lock(t->mm);
    bool write = (err & 2) != 0;
    bool present = (err & 1) != 0;
    bool exec = !present && (err & 16);
    uint64_t page = ALIGN_DOWN(va, PAGE_SIZE);
    uint64_t nx = vmm_nx();
    uint64_t pe = vmm_query(t->mm->pml4, page);

    if (present && write && (pe & PTE_P) && (pe & PTE_COW)) {
        if (vmm_resolve_cow_fast(t, va)) {
            mm_unlock(t->mm, fl);
            prof_fault(rdtsc() - f0);
            __atomic_fetch_add(&st_fast_faults, 1, __ATOMIC_RELAXED);
            return true;
        }
        mm_unlock(t->mm, fl);
        return false;
    }

    if ((pe & PTE_P) && (!write || (pe & PTE_W)) && (!(err & 16) || !(pe & PTE_NX)) && (!(err & 4) || (pe & PTE_U))) {
        invlpg(va);
        mm_unlock(t->mm, fl);
        prof_fault(rdtsc() - f0);
        __atomic_fetch_add(&st_fast_faults, 1, __ATOMIC_RELAXED);
        return true;
    }

    if (present || (pe & PTE_P)) {
        mm_unlock(t->mm, fl);
        return false;
    }

    struct vma *v = vma_find(t, va);
    if (!v || (write && !(v->prot & VMA_PROT_WRITE)) || (exec && !(v->prot & VMA_PROT_EXEC)) || v->shm) {
        mm_unlock(t->mm, fl);
        return false;
    }

    if (!(v->flags & VMA_FILE)) {
        uint64_t pa = pmm_alloc_zero();
        if (!pa) {
            mm_unlock(t->mm, fl);
            return false;
        }
        uint64_t bits = PTE_U;
        if (v->prot & VMA_PROT_WRITE)
            bits |= PTE_W;
        if (!(v->prot & VMA_PROT_EXEC))
            bits |= nx;
        if (vmm_map(t->mm->pml4, page, pa, bits) < 0) {
            pmm_free(pa);
            mm_unlock(t->mm, fl);
            return false;
        }
        mm_unlock(t->mm, fl);
        prof_fault(rdtsc() - f0);
        __atomic_fetch_add(&st_fast_faults, 1, __ATOMIC_RELAXED);
        return true;
    }

    if (PAGECACHE_ON && v->ino && !write && !((v->flags & VMA_SHARED) && (v->prot & VMA_PROT_WRITE))) {
        uint64_t fidx = (v->off + (page - v->start)) / PAGE_SIZE;
        uint64_t fr = pagecache_peek_ref(v->ino, fidx);
        if (!fr) {
            mm_unlock(t->mm, fl);
            return false;
        }
        uint64_t cb = PTE_U | PTE_COW;
        if (!(v->prot & VMA_PROT_EXEC))
            cb |= nx;
        if (vmm_map(t->mm->pml4, page, fr, cb) < 0) {
            page_unref(fr);
            mm_unlock(t->mm, fl);
            return false;
        }
        uint64_t wbase = fidx & ~15ULL;
        for (uint64_t k = 0; k < 16; k++) {
            uint64_t fi = wbase + k;
            if (fi == fidx)
                continue;
            uint64_t va2 = page + (fi - fidx) * PAGE_SIZE;
            if (fi < fidx && va2 > page)
                continue;
            if (va2 < v->start || va2 >= v->end || (vmm_query(t->mm->pml4, va2) & PTE_P))
                continue;
            uint64_t f2 = pagecache_peek_ref(v->ino, fi);
            if (!f2)
                continue;
            if (vmm_map(t->mm->pml4, va2, f2, cb) < 0)
                page_unref(f2);
        }
        mm_unlock(t->mm, fl);
        prof_fault(rdtsc() - f0);
        __atomic_fetch_add(&st_fast_faults, 1, __ATOMIC_RELAXED);
        return true;
    }

    mm_unlock(t->mm, fl);
    return false;
}

/* The not-present-page and stale-protection fault path (mmap demand paging).
 * Called from the page fault handler for both real user-mode faults and
 * kernel-mode faults on user addresses taken while a syscall is copying to a
 * user buffer (vmm_user_ok already handles COW; this handles "never faulted
 * yet"). Returns false when the access isn't covered by any VMA or violates
 * its protection - the caller treats that as a fatal fault (SIGSEGV). */
bool vmm_fault(struct task *t, uint64_t va, bool write, bool exec)
{
    uint64_t fl = mm_lock(t->mm);
    struct vma *v = vma_find(t, va);
    if (!v || (write && !(v->prot & VMA_PROT_WRITE)) || (exec && !(v->prot & VMA_PROT_EXEC))) {
        mm_unlock(t->mm, fl);
        return false;
    }

    uint64_t page = ALIGN_DOWN(va, PAGE_SIZE);
    uint64_t nx = vmm_nx();
    uint64_t existing = vmm_query(t->mm->pml4, page);
    if (existing & PTE_P) {
        /* Present already: only a stale write-permission bit (e.g. mprotect
         * widened the VMA after the page was mapped) is fixed up here; a COW
         * write fault is resolved by vmm_resolve_cow before this is reached. */
        if (write && !(existing & PTE_W) && !(existing & PTE_COW)) {
            uint64_t bits = (existing & (PTE_U | PTE_NX | PTE_SHM)) | PTE_W;
            vmm_map(t->mm->pml4, page, existing & PTE_ADDR, bits);
            mm_unlock(t->mm, fl);
            return true;
        }
        mm_unlock(t->mm, fl);
        return false;
    }

    if (v->shm) {
        uint64_t idx = (v->off + (page - v->start)) / PAGE_SIZE;
        if (idx * PAGE_SIZE >= v->shm->size) {
            mm_unlock(t->mm, fl);
            return false;                       /* beyond the object's end: SIGBUS in Linux */
        }
        uint64_t fr = shm_frame(v->shm, idx);
        if (!fr) {
            mm_unlock(t->mm, fl);
            return false;
        }
        uint64_t sb = PTE_U | PTE_SHM;
        if (v->prot & VMA_PROT_WRITE)
            sb |= PTE_W;
        if (!(v->prot & VMA_PROT_EXEC))
            sb |= nx;
        page_ref(fr);
        if (vmm_map(t->mm->pml4, page, fr, sb) < 0) {
            page_unref(fr);
            mm_unlock(t->mm, fl);
            return false;
        }
        mm_unlock(t->mm, fl);
        return true;
    }

    /* WP-213: a read/exec fault on a file mapping (private or shared) maps the
     * shared page-cache frame read-only; PTE_COW makes a later write (private
     * mapping that is, or later becomes, writable) copy it first. A write fault
     * on a not-present page, and MAP_SHARED+PROT_WRITE mappings, fall through
     * to the per-process copy below. */
    if (PAGECACHE_ON && (v->flags & VMA_FILE) && v->ino && !write &&
        !((v->flags & VMA_SHARED) && (v->prot & VMA_PROT_WRITE))) {
        uint64_t fidx = (v->off + (page - v->start)) / PAGE_SIZE;
        /* WP-247: pagecache_get() can give the BKL up while the medium is read (USB waits, the device lock), so
         * other CPUs may have run munmap/mprotect/mmap on this address space or mapped this very page meanwhile.
         * Remember what the decision above was based on and re-check all of it afterwards. */
        struct inode *v_ino = v->ino;
        uint64_t v_start = v->start, v_end = v->end, v_off = v->off;
        uint32_t v_prot = v->prot, v_flags = v->flags;
        mm_unlock(t->mm, fl);
        uint64_t fr = pagecache_get(v_ino, fidx);
        fl = mm_lock(t->mm);
        if (fr) {
            struct vma *v2 = vma_find(t, va);
            if (v2 != v || v2->ino != v_ino || v2->start != v_start || v2->end != v_end || v2->off != v_off ||
                v2->prot != v_prot || v2->flags != v_flags) {
                mm_unlock(t->mm, fl);
                return true;                    /* the mapping changed under us: take the fault again */
            }
            if (vmm_query(t->mm->pml4, page) & PTE_P) {
                mm_unlock(t->mm, fl);
                return true;                    /* another thread of this process mapped the page meanwhile */
            }
            uint64_t cb = PTE_U | PTE_COW;
            if (!(v->prot & VMA_PROT_EXEC))
                cb |= nx;
            page_ref(fr);
            if (vmm_map(t->mm->pml4, page, fr, cb) < 0) {
                page_unref(fr);
                mm_unlock(t->mm, fl);
                return false;
            }
            /* WP-242: fault-around. A 16-page aligned window of this mapping that is already in the page
             * cache is mapped in one go (same read-only/COW flags), so sequential code and data of a big
             * library (libxul) cost one fault per 64 KiB instead of one per 4 KiB. */
            uint64_t wbase = fidx & ~15ULL;
            for (uint64_t k = 0; k < 16; k++) {
                uint64_t fi = wbase + k;
                if (fi == fidx)
                    continue;
                uint64_t va2 = page + (fi - fidx) * PAGE_SIZE;
                if (fi < fidx && va2 > page)
                    continue;                           /* wrapped below zero */
                if (va2 < v->start || va2 >= v->end || vmm_query(t->mm->pml4, va2) & PTE_P)
                    continue;
                uint64_t f2 = pagecache_peek_ref(v->ino, fi);
                if (!f2)
                    continue;
                if (vmm_map(t->mm->pml4, va2, f2, cb) < 0)
                    page_unref(f2);
            }
            mm_unlock(t->mm, fl);
            return true;
        }
        v = vma_find(t, va);
        if (!v || (write && !(v->prot & VMA_PROT_WRITE)) || (exec && !(v->prot & VMA_PROT_EXEC))) {
            mm_unlock(t->mm, fl);
            return false;
        }
    }

    uint64_t pa = pmm_alloc_zero();
    if (!pa) {
        mm_unlock(t->mm, fl);
        if (pagecache_shrink())
            pa = pmm_alloc_zero();
        fl = mm_lock(t->mm);
        v = vma_find(t, va);
        if (!v || (write && !(v->prot & VMA_PROT_WRITE)) || (exec && !(v->prot & VMA_PROT_EXEC))) {
            if (pa)
                pmm_free(pa);
            mm_unlock(t->mm, fl);
            return false;
        }
        if (vmm_query(t->mm->pml4, page) & PTE_P) {
            if (pa)
                pmm_free(pa);
            mm_unlock(t->mm, fl);
            return true;
        }
    }
    if (!pa) {
        mm_unlock(t->mm, fl);
        return false;
    }
    if (v->flags & VMA_FILE) {
        uint64_t file_off = v->off + (page - v->start);
        if (file_off < v->ino->size) {
            uint64_t n = v->ino->size - file_off;
            if (n > PAGE_SIZE)
                n = PAGE_SIZE;
            /* WP-247: the read may yield the BKL (page cache fill from the medium): re-validate afterwards */
            struct inode *v_ino = v->ino;
            uint64_t v_start = v->start, v_end = v->end, v_off = v->off;
            uint32_t v_prot = v->prot, v_flags = v->flags;
            mm_unlock(t->mm, fl);
            inode_read_at(v_ino, file_off, P2V(pa), n);
            fl = mm_lock(t->mm);
            struct vma *v2 = vma_find(t, va);
            if (v2 != v || v2->ino != v_ino || v2->start != v_start || v2->end != v_end || v2->off != v_off ||
                v2->prot != v_prot || v2->flags != v_flags || (vmm_query(t->mm->pml4, page) & PTE_P)) {
                pmm_free(pa);
                mm_unlock(t->mm, fl);
                return true;                    /* changed or already resolved meanwhile: retake the fault */
            }
        }
        /* tail (and everything past EOF) stays zero, courtesy of pmm_alloc_zero */
    }

    uint64_t bits = PTE_U;
    if (v->prot & VMA_PROT_WRITE)
        bits |= PTE_W;
    if (!(v->prot & VMA_PROT_EXEC))
        bits |= nx;
    if (vmm_map(t->mm->pml4, page, pa, bits) < 0) {
        pmm_free(pa);
        mm_unlock(t->mm, fl);
        return false;
    }
    mm_unlock(t->mm, fl);
    return true;
}
