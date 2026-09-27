/* http:// and https:// for NetSurf on Monis, through /bin/nsfetchd helper processes. */
#ifndef MONIS_FETCH_MONIS_H
#define MONIS_FETCH_MONIS_H

#include <stdbool.h>
#include "utils/errors.h"

/* Call first thing in main(), before NetSurf allocates anything: fork() copies the whole process. */
void monis_fetch_spawn_helpers(void);
/* Call after netsurf_init(): registers the fetcher for http and https. */
nserror monis_fetch_register(void);
/* A download is in progress (the main loop should keep its event timeout short). */
bool monis_fetch_busy(void);

#endif
