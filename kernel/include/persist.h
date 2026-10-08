#pragma once
#include "types.h"
#include <monis/abi.h>

/* MonisFS: /home saved as snapshots on the Monis data partition. */
void persist_init(void);
int persist_save(void);
void persist_tick(void);
bool persist_tick_due(void);          /* WP-247: lock-free hint for the idle loop */                     /* idle-time autosave */
void persist_info(struct storage_info *si);
