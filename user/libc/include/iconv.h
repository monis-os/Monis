#ifndef _ICONV_H
#define _ICONV_H

#include <stddef.h>

/* Opaque conversion descriptor (POSIX). */
typedef void *iconv_t;

#define ICONV_ERR ((iconv_t)-1)

iconv_t iconv_open(const char *tocode, const char *fromcode);
size_t iconv(iconv_t cd, char **inbuf, size_t *inbytesleft,
             char **outbuf, size_t *outbytesleft);
int iconv_close(iconv_t cd);

#endif
