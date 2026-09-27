#pragma once
#include "types.h"
#include <monis/abi.h>

/* MonisFS: /home saved as snapshots on the Monis data partition. */
void persist_init(void);
int persist_save(void);
void persist_tick(void);                     /* idle-time autosave */
void persist_info(struct storage_info *si);
