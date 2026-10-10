/* futex(2): FUTEX_WAIT/WAKE (+ _PRIVATE, _BITSET, timeouts) and REQUEUE/
 * CMP_REQUEUE, keyed by (mm, uaddr) (WP-195, Stage 3). The kernel is
 * non-preemptive - nothing here runs concurrently with another task's
 * kernel-mode code, so the hash table needs no extra locking beyond that. */
#include "futex.h"
#include "sched.h"
#include "mm.h"
#include "lib.h"
#include "drivers.h"

struct futex_waiter {
    struct mm *mm;
    uint64_t uaddr;
    uint32_t bitset;
    bool woken;
    struct futex_waiter *next;
};

#define FUTEX_HASH_SIZE 64
static struct futex_waiter *futex_table[FUTEX_HASH_SIZE];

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
    if (*(uint32_t *)uaddr != val)
        return -EAGAIN;

    struct futex_waiter w = { .bitset = bitset, .woken = false, .next = NULL };
    futex_key(priv, uaddr, &w.mm, &w.uaddr);
    unsigned idx = futex_hash(w.mm, w.uaddr);
    w.next = futex_table[idx];
    futex_table[idx] = &w;

    if (has_timeout)
        current->wake_tick = deadline_ms ? deadline_ms : 1;
    sleep_on(&w);
    current->wake_tick = 0;

    /* Unlink ourselves; a no-op if futex_wake/requeue already did (the
     * common case - that's how w.woken got set). */
    for (struct futex_waiter **pp = &futex_table[idx]; *pp; pp = &(*pp)->next) {
        if (*pp == &w) {
            *pp = w.next;
            break;
        }
    }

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
    struct futex_waiter **pp = &futex_table[idx];
    while (*pp && count < n) {
        struct futex_waiter *w = *pp;
        if (w->mm == kmm && w->uaddr == kaddr && (w->bitset & bitset)) {
            *pp = w->next;          /* unlink */
            w->woken = true;
            wakeup(w);
            count++;
        } else {
            pp = &(*pp)->next;
        }
    }
    return count;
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
            wakeup(w);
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
    return woken;
}
