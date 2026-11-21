/* futex(2): FUTEX_WAIT/WAKE (+ _PRIVATE, _BITSET, timeouts) and REQUEUE/
 * CMP_REQUEUE, keyed by (mm, uaddr) (WP-195, Stage 3). The kernel is
 * non-preemptive - nothing here runs concurrently with another task's
 * kernel-mode code, so the hash table needs no extra locking beyond that. */
#include "futex.h"
#include "sched.h"
#include "mm.h"
#include "lib.h"
#include "drivers.h"
#include "smp.h"
#include "../linux/linux_abi.h"

struct futex_waiter {
    struct mm *mm;
    uint64_t uaddr;
    uint32_t bitset;
    bool woken;
    struct task *task;
    struct futex_waiter *next;
};

#define FUTEX_HASH_SIZE 64
static struct futex_waiter *futex_table[FUTEX_HASH_SIZE];
/* WP-303 (SMP Stage 3c): leaf spinlock protecting futex_table[].
 * Lock order: BKL -> mm->lock -> futex_lock. */
static spinlock_t futex_lock = SPINLOCK_INIT;

/* WP-283: a shared (non _PRIVATE) futex is keyed by the physical address of its word, so a wake from
 * another process that maps the same page (glibc process-shared semaphores, which Firefox uses between
 * its processes) finds the waiter. Private futexes, and words whose page is not mapped here, stay keyed
 * by (mm, uaddr). The key is returned as (mm, addr); mm == NULL marks a physical key. */
static void futex_key(bool priv, uint64_t uaddr, struct mm **mm, uint64_t *addr)
{
    if (!priv) {
        uint64_t pte = vmm_query(current->mm->pml4, uaddr & ~0xFFFULL);
        if (pte & 1) {
            *mm = NULL;
            *addr = (pte & PTE_ADDR) | (uaddr & 0xFFF);
            return;
        }
    }
    *mm = current->mm;
    *addr = uaddr;
}

static unsigned futex_hash(struct mm *mm, uint64_t uaddr)
{
    uint64_t h = (uint64_t)(uintptr_t)mm ^ (uaddr >> 2) ^ (uaddr << 17);
    h *= 2654435761u;
    return (unsigned)((h >> 20) & (FUTEX_HASH_SIZE - 1));
}

int futex_wait(uint64_t uaddr, uint32_t val, uint32_t bitset, bool has_timeout, uint64_t deadline_ms, bool priv)
{
    if (!bitset)
        return -EINVAL;
    if (!vmm_user_ok(current->mm->pml4, uaddr, 4, false))
        return -EFAULT;

    struct futex_waiter w = { .bitset = bitset, .woken = false, .task = current, .next = NULL };
    futex_key(priv, uaddr, &w.mm, &w.uaddr);
    unsigned idx = futex_hash(w.mm, w.uaddr);
    uint64_t fl = spin_lock_irqsave(&futex_lock);
    if (*(volatile uint32_t *)uaddr != val) {
        spin_unlock_irqrestore(&futex_lock, fl);
        return -EAGAIN;
    }
    w.next = futex_table[idx];
    futex_table[idx] = &w;
    spin_unlock_irqrestore(&futex_lock, fl);

    if (has_timeout)
        current->wake_tick = deadline_ms ? deadline_ms : 1;
    sleep_on(&w);
    current->wake_tick = 0;

    /* Unlink ourselves; a no-op if futex_wake/requeue already did (the
     * common case - that's how w.woken got set). */
    fl = spin_lock_irqsave(&futex_lock);
    for (struct futex_waiter **pp = &futex_table[idx]; *pp; pp = &(*pp)->next) {
        if (*pp == &w) {
            *pp = w.next;
            break;
        }
    }
    spin_unlock_irqrestore(&futex_lock, fl);

    if (w.woken)
        return 0;
    if (current->killed)
        return -EINTR;
    if (signal_check_interrupt_ret2(-EINTR, false))
        return -EINTR;   /* futex WAIT is never transparently restarted, even with SA_RESTART */
    return -ETIMEDOUT;
}

int futex_wake(uint64_t uaddr, int n, uint32_t bitset, bool priv)
{
    if (n <= 0 || !bitset)
        return 0;
    struct mm *kmm;
    uint64_t kaddr;
    futex_key(priv, uaddr, &kmm, &kaddr);
    unsigned idx = futex_hash(kmm, kaddr);
    int count = 0;
    struct task *to_wake[64];
    int nwake = 0;
    uint64_t fl = spin_lock_irqsave(&futex_lock);
    struct futex_waiter **pp = &futex_table[idx];
    while (*pp && count < n) {
        struct futex_waiter *w = *pp;
        if (w->mm == kmm && w->uaddr == kaddr && (w->bitset & bitset)) {
            *pp = w->next;          /* unlink */
            w->woken = true;
            if (nwake < 64)
                to_wake[nwake++] = w->task;
            else if (w->task && w->task->state == TASK_SLEEPING)
                sched_wake_task(w->task);
            count++;
        } else {
            pp = &(*pp)->next;
        }
    }
    spin_unlock_irqrestore(&futex_lock, fl);
    for (int i = 0; i < nwake; i++)
        if (to_wake[i] && to_wake[i]->state == TASK_SLEEPING)
            sched_wake_task(to_wake[i]);
    return count;
}

/* WP-303: Lock-free (no-BKL) fast path for uncontended FUTEX_WAIT (-EAGAIN when *uaddr != val)
 * and FUTEX_WAKE (0 when the bucket has no matching waiter). */
bool futex_fast_try(uint64_t uaddr, int raw_op, uint32_t val, int64_t *ret_out)
{
    struct task *t = current;
    if (!t || !t->mm || uaddr >= USER_TOP || (uaddr & 3) != 0)
        return false;
    bool priv = (raw_op & LINUX_FUTEX_PRIVATE_FLAG) != 0;
    int op = raw_op & ~(LINUX_FUTEX_PRIVATE_FLAG | LINUX_FUTEX_CLOCK_REALTIME);
    if (op != LINUX_FUTEX_WAIT && op != LINUX_FUTEX_WAIT_BITSET &&
        op != LINUX_FUTEX_WAKE && op != LINUX_FUTEX_WAKE_BITSET)
        return false;

    uint64_t mfl = mm_lock(t->mm);
    uint64_t pte = vmm_query(t->mm->pml4, uaddr & ~0xFFFULL);
    if (!(pte & PTE_P) || !(pte & PTE_U)) {
        mm_unlock(t->mm, mfl);
        return false;
    }
    if (op == LINUX_FUTEX_WAIT || op == LINUX_FUTEX_WAIT_BITSET) {
        uint32_t cur_val = *(volatile uint32_t *)uaddr;
        mm_unlock(t->mm, mfl);
        if (cur_val != val) {
            *ret_out = -EAGAIN;
            return true;
        }
        return false;
    }

    /* FUTEX_WAKE / FUTEX_WAKE_BITSET: if bucket has no waiter for (kmm, kaddr), return 0 without BKL */
    struct mm *kmm = priv ? t->mm : NULL;
    uint64_t kaddr = priv ? uaddr : ((pte & PTE_ADDR) | (uaddr & 0xFFFULL));
    unsigned idx = futex_hash(kmm, kaddr);
    uint64_t ffl = spin_lock_irqsave(&futex_lock);
    bool found = false;
    for (struct futex_waiter *w = futex_table[idx]; w; w = w->next) {
        if (w->mm == kmm && w->uaddr == kaddr) {
            found = true;
            break;
        }
    }
    spin_unlock_irqrestore(&futex_lock, ffl);
    mm_unlock(t->mm, mfl);
    if (!found) {
        *ret_out = 0;
        return true;
    }
    return false;
}

int futex_requeue(uint64_t uaddr, int nr_wake, uint64_t uaddr2, int nr_requeue, bool cmp, uint32_t val3, bool priv)
{
    if (cmp) {
        if (!vmm_user_ok(current->mm->pml4, uaddr, 4, false))
            return -EFAULT;
        if (*(uint32_t *)uaddr != val3)
            return -EAGAIN;
    }
    struct mm *kmm, *kmm2;
    uint64_t kaddr, kaddr2;
    futex_key(priv, uaddr, &kmm, &kaddr);
    futex_key(priv, uaddr2, &kmm2, &kaddr2);
    unsigned idx = futex_hash(kmm, kaddr);
    unsigned idx2 = futex_hash(kmm2, kaddr2);

    /* Pull every waiter on `uaddr` out of bucket idx (bucket idx keeps
     * everyone else). */
    struct futex_waiter *matched = NULL, *rest = NULL;
    struct task *to_wake[64];
    int nwake = 0;
    uint64_t fl = spin_lock_irqsave(&futex_lock);
    struct futex_waiter *cur = futex_table[idx];
    futex_table[idx] = NULL;
    while (cur) {
        struct futex_waiter *next = cur->next;
        if (cur->mm == kmm && cur->uaddr == kaddr) {
            cur->next = matched;
            matched = cur;
        } else {
            cur->next = rest;
            rest = cur;
        }
        cur = next;
    }
    futex_table[idx] = rest;

    int woken = 0, moved = 0;
    while (matched) {
        struct futex_waiter *w = matched;
        matched = matched->next;
        if (woken < nr_wake) {
            w->woken = true;
            w->next = NULL;
            if (nwake < 64)
                to_wake[nwake++] = w->task;
            else if (w->task && w->task->state == TASK_SLEEPING)
                sched_wake_task(w->task);
            woken++;
        } else if (moved < nr_requeue) {
            w->mm = kmm2;
            w->uaddr = kaddr2;
            w->next = futex_table[idx2];
            futex_table[idx2] = w;
            moved++;
        } else {
            w->next = futex_table[idx];
            futex_table[idx] = w;
        }
    }
    spin_unlock_irqrestore(&futex_lock, fl);
    for (int i = 0; i < nwake; i++)
        if (to_wake[i] && to_wake[i]->state == TASK_SLEEPING)
            sched_wake_task(to_wake[i]);
    return woken;
}
