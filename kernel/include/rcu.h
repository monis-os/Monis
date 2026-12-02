#pragma once
/* WP-312: Kernel Read-Copy-Update (RCU) Subsystem.
 * Provides lock-free read access to shared kernel structures (task table, process hierarchy,
 * mount tables) with zero reader overhead and deferred callback reclamation across quiescent states. */
#include "types.h"
#include "arch.h"

struct rcu_head {
    struct rcu_head *next;
    void (*func)(struct rcu_head *head);
};

typedef void (*rcu_callback_t)(struct rcu_head *head);

static inline void rcu_read_lock(void)
{
    /* In non-preemptive kernel mode, rcu_read_lock is a compiler barrier */
    __asm__ volatile("" ::: "memory");
}

static inline void rcu_read_unlock(void)
{
    __asm__ volatile("" ::: "memory");
}

#define rcu_dereference(p) (*(volatile typeof(p) *)&(p))
#define rcu_assign_pointer(p, v) do { \
    __atomic_store_n(&(p), (v), __ATOMIC_RELEASE); \
} while (0)

#ifndef container_of
#define container_of(ptr, type, member) \
    ((type *)((char *)(ptr) - __builtin_offsetof(type, member)))
#endif

void rcu_init(void);
void rcu_quiescent_state(int cpu_id);
void call_rcu(struct rcu_head *head, rcu_callback_t func);
void synchronize_rcu(void);
int  rcu_proc_text(char *buf, size_t n);
void rcu_publish(void);
