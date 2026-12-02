/* struct mm: the address space shared by a thread group (WP-195, Stage 3).
 * task->pml4/vmas/brk/brk_start/mmap_next (WP-191/WP-193) moved in here so
 * CLONE_VM threads can share one address space via a refcount. */
#include "mm.h"
#include "sched.h"
#include "lib.h"

struct mm *mm_new(void)
{
    struct mm *mm = kzalloc(sizeof *mm);
    if (!mm)
        return NULL;
    mm->pml4 = vmm_new_space();
    if (!mm->pml4) {
        kfree(mm);
        return NULL;
    }
    mm->mmap_next = 0x50000000ULL;
    mm->users = 1;
    return mm;
}

/* Wraps an already-built address space (load_image's pml4/vmas) into a fresh
 * struct mm, e.g. for proc_spawn/proc_exec. */
struct mm *mm_new_with(uint64_t pml4, struct vma *vmas, uint64_t brk)
{
    struct mm *mm = kzalloc(sizeof *mm);
    if (!mm)
        return NULL;
    mm->pml4 = pml4;
    mm->vmas = vmas;
    mm->brk_start = mm->brk = brk;
    mm->mmap_next = 0x50000000ULL;
    mm->users = 1;
    return mm;
}

/* fork(): child gets a new mm that is a COW clone of the parent's pml4 plus a
 * copy of its VMA list. On success child->mm is set and the new mm returned;
 * on failure child->mm is left NULL and NULL is returned. */
struct mm *mm_fork(struct task *child, struct task *parent)
{
    struct mm *mm = kzalloc(sizeof *mm);
    if (!mm)
        return NULL;
    uint64_t fl = mm_lock(parent->mm);
    mm->pml4 = vmm_clone_space(parent->mm->pml4);
    if (!mm->pml4) {
        mm_unlock(parent->mm, fl);
        kfree(mm);
        return NULL;
    }
    mm->brk_start = parent->mm->brk_start;
    mm->brk = parent->mm->brk;
    mm->mmap_next = parent->mm->mmap_next;
    mm->users = 1;
    child->mm = mm;
    if (vma_clone_list(child, parent) < 0) {
        mm_unlock(parent->mm, fl);
        child->mm = NULL;
        vmm_free_space(mm->pml4);
        kfree(mm);
        return NULL;
    }
    mm_unlock(parent->mm, fl);
    return mm;
}

void mm_ref(struct mm *mm)
{
    if (mm)
        __atomic_add_fetch(&mm->users, 1, __ATOMIC_ACQ_REL);
}

/* Drops t->mm's reference; frees the vma list and the address space itself
 * when the last thread in the group has gone. Always clears t->mm. */
void mm_unref(struct task *t)
{
    struct mm *mm = t->mm;
    if (!mm)
        return;
    if (__atomic_sub_fetch(&mm->users, 1, __ATOMIC_ACQ_REL) > 0) {
        t->mm = NULL;
        return;
    }
    vma_free_all(t);              /* frees mm->vmas via t->mm, which is still set here */
    vmm_free_space(mm->pml4);
    t->mm = NULL;
    kfree(mm);
}
