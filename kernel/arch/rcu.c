/* WP-312: Read-Copy-Update (RCU) subsystem.
 * Allows lock-free, zero-overhead read traversal of dynamic kernel structures
 * (such as task_list and process hierarchy) with deferred reclamation once all
 * online CPUs have passed through a quiescent state. */
#include "rcu.h"
#include "smp.h"
#include "sched.h"
#include "lib.h"
#include "fs.h"

static spinlock_t rcu_lock = SPINLOCK_INIT;
static volatile uint64_t rcu_gp_seq = 1;
static volatile uint64_t rcu_completed_seq = 0;

static struct rcu_head *rcu_next_head;     /* callbacks waiting for next GP */
static struct rcu_head *rcu_cur_head;      /* callbacks waiting for current GP */

static uint64_t st_rcu_callbacks_total;
static uint64_t st_rcu_callbacks_invoked;
static uint64_t st_rcu_grace_periods;

void rcu_init(void)
{
    rcu_lock.v = 0;
    rcu_gp_seq = 1;
    rcu_completed_seq = 0;
    rcu_next_head = NULL;
    rcu_cur_head = NULL;
    st_rcu_callbacks_total = 0;
    st_rcu_callbacks_invoked = 0;
    st_rcu_grace_periods = 0;
    for (int i = 0; i < MAX_CPUS; i++)
        cpus[i].rcu_qs_seq = 0;
}

static struct rcu_head *rcu_check_gp_locked(void)
{
    if (ncpus_online < 1 || !rcu_cur_head)
        return NULL;

    /* Check if every online CPU has acknowledged at least the current rcu_gp_seq */
    uint64_t cur_gp = rcu_gp_seq;
    for (int i = 0; i < ncpu_slots; i++) {
        if (!cpus[i].online)
            continue;
        if (cpus[i].rcu_qs_seq < cur_gp)
            return NULL; /* CPU i has not yet passed a quiescent state for cur_gp */
    }

    /* All online CPUs completed a quiescent state! Complete this grace period */
    rcu_completed_seq = cur_gp;
    st_rcu_grace_periods++;

    /* Collect current batch to invoke outside lock */
    struct rcu_head *to_run = rcu_cur_head;
    rcu_cur_head = rcu_next_head;
    rcu_next_head = NULL;
    rcu_gp_seq++;
    return to_run;
}

static void rcu_invoke_batch(struct rcu_head *to_run)
{
    while (to_run) {
        struct rcu_head *next = to_run->next;
        rcu_callback_t fn = to_run->func;
        to_run->next = NULL;
        __atomic_fetch_add(&st_rcu_callbacks_invoked, 1, __ATOMIC_RELAXED);
        if (fn)
            fn(to_run);
        to_run = next;
    }
}

void rcu_quiescent_state(int cpu_id)
{
    if (cpu_id < 0 || cpu_id >= MAX_CPUS)
        return;
    __atomic_store_n(&cpus[cpu_id].rcu_qs_seq, __atomic_load_n(&rcu_gp_seq, __ATOMIC_ACQUIRE), __ATOMIC_RELEASE);

    uint64_t fl;
    struct rcu_head *to_run = NULL;
    if (spin_trylock_irqsave(&rcu_lock, &fl)) {
        to_run = rcu_check_gp_locked();
        spin_unlock_irqrestore(&rcu_lock, fl);
    }
    if (to_run)
        rcu_invoke_batch(to_run);
}

void call_rcu(struct rcu_head *head, rcu_callback_t func)
{
    if (!head || !func)
        return;
    head->func = func;

    uint64_t fl = spin_lock_irqsave(&rcu_lock);
    head->next = rcu_next_head;
    rcu_next_head = head;
    st_rcu_callbacks_total++;

    /* If no current batch is running, start a new grace period (increment
     * rcu_gp_seq so every online CPU must pass a fresh quiescent state). */
    if (!rcu_cur_head) {
        rcu_cur_head = rcu_next_head;
        rcu_next_head = NULL;
        rcu_gp_seq++;
    }
    spin_unlock_irqrestore(&rcu_lock, fl);
}

void synchronize_rcu(void)
{
    uint64_t target_gp = rcu_gp_seq + 1;
    while (rcu_completed_seq < target_gp) {
        rcu_quiescent_state(this_cpu()->id);
        schedule();
    }
}

int rcu_proc_text(char *buf, size_t n)
{
    uint64_t fl = spin_lock_irqsave(&rcu_lock);
    uint32_t pending = 0;
    for (struct rcu_head *h = rcu_cur_head; h; h = h->next) pending++;
    for (struct rcu_head *h = rcu_next_head; h; h = h->next) pending++;

    int w = ksnprintf(buf, n,
        "rcu: grace_periods %lu, gp_seq %lu, completed %lu\n"
        "callbacks: total %lu, invoked %lu, pending %u\n"
        "cpus_online: %d\n"
        "cpu_qs_seq:",
        (unsigned long)st_rcu_grace_periods,
        (unsigned long)rcu_gp_seq,
        (unsigned long)rcu_completed_seq,
        (unsigned long)st_rcu_callbacks_total,
        (unsigned long)st_rcu_callbacks_invoked,
        pending,
        ncpus_online);

    for (int i = 0; i < ncpu_slots && w < (int)n - 32; i++) {
        if (cpus[i].online)
            w += ksnprintf(buf + w, n - w, " [cpu%d: %lu]", i, (unsigned long)cpus[i].rcu_qs_seq);
    }
    if (w < (int)n - 2)
        buf[w++] = '\n';
    buf[w] = '\0';
    spin_unlock_irqrestore(&rcu_lock, fl);
    return w;
}

void rcu_publish(void)
{
    static char buf[2048];
    int w = rcu_proc_text(buf, sizeof buf);
    vfs_write_file("/proc/rcu", buf, (size_t)w);
}
