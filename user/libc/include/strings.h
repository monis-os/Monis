/* POSIX <strings.h>: Monis implements strcasecmp/strncasecmp in string.c
 * but declares them (non-standardly) in <string.h>; this header exists so
 * third-party code that includes <strings.h> (the POSIX-correct home for
 * these functions) still finds them. */
#ifndef _STRINGS_H
#define _STRINGS_H

#include <string.h>

#endif
