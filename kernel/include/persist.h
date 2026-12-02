#pragma once
#include "types.h"
#include <monis/abi.h>

/* MonisFS: /home saved as snapshots on the Monis data partition. */
void persist_init(void);
int persist_save(void);
int persist_flush(void);              /* WP-292: save now if anything is unsaved */
void persist_tick(void);
bool persist_tick_due(void);          /* WP-247: lock-free hint for the idle loop */
void persist_mark_logs_dirty(void);   /* schedule saving /home/logs/ to the USB snapshot */
void persist_info(struct storage_info *si);
