#pragma once
#include "types.h"

/* futex(2): kernel/proc/futex.c. Keyed by (mm, uaddr) - a small hash table of
 * wait queues (WP-195, Stage 3). bitset uses LINUX_FUTEX_BITSET_MATCH_ANY for
 * the plain (non-_BITSET) ops. */
int futex_wait(uint64_t uaddr, uint32_t val, uint32_t bitset, bool has_timeout, uint64_t deadline_ms, bool priv);
int futex_wake(uint64_t uaddr, int n, uint32_t bitset, bool priv);
int futex_requeue(uint64_t uaddr, int nr_wake, uint64_t uaddr2, int nr_requeue, bool cmp, uint32_t val3, bool priv);
bool futex_fast_try(uint64_t uaddr, int raw_op, uint32_t val, int64_t *ret_out);
