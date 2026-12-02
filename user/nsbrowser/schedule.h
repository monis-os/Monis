/* Scheduler for the Monis NetSurf frontend: a sorted list of (deadline, cb, p).
 * NetSurf core calls back through gui_misc_table.schedule(t, cb, p):
 *   t >= 0  schedule cb(p) to run t ms from now, replacing any existing
 *           entry with the same (cb, p) pair (reschedule).
 *   t <  0  remove any existing entry with the same (cb, p) pair.
 */
#ifndef NSBROWSER_SCHEDULE_H
#define NSBROWSER_SCHEDULE_H

#include "utils/errors.h"

nserror ns_schedule(int t, void (*callback)(void *p), void *p);

/* Runs every callback whose deadline has passed, then returns the number of
 * milliseconds until the next deadline, or -1 if no callback is pending. */
int schedule_run(void);

#endif
