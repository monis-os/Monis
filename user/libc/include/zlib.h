#ifndef _ZLIB_H
#define _ZLIB_H

/* Minimal zlib compatibility subset: only what NetSurf's utils/hashtable.c
 * actually calls (inflateInit2/inflate/inflateEnd for an inline gzip blob,
 * gzopen/gzgets/gzread/gzclose for a compressed or plain hash file). This is
 * not zlib's real ABI or streaming model - it decodes the whole input up
 * front on top of Monis's existing user/libc/inflate.c, since every caller
 * here has the complete compressed buffer (or file) available at once. */

#include <stddef.h>

#define Z_OK            0
#define Z_STREAM_END    1
#define Z_NEED_DICT     2
#define Z_ERRNO        (-1)
#define Z_STREAM_ERROR (-2)
#define Z_DATA_ERROR   (-3)
#define Z_MEM_ERROR    (-4)
#define Z_BUF_ERROR    (-5)

#define Z_NO_FLUSH      0
#define Z_FINISH        4

#define MAX_WBITS       15

#define Z_NULL          0

typedef struct z_stream_s {
    unsigned char *next_in;
    unsigned      avail_in;
    unsigned long total_in;

    unsigned char *next_out;
    unsigned      avail_out;
    unsigned long total_out;

    char *msg;
    void *zalloc;
    void *zfree;
    void *opaque;

    /* Internal to this shim: the fully decoded output and read position.
     * Not part of real zlib's z_stream, but nothing here needs the real
     * ABI - it's only ever used with this header's own inflate*(). */
    unsigned char *__out_buf;
    size_t         __out_len;
    size_t         __out_pos;
    int            __done;
} z_stream;

int inflateInit2(z_stream *strm, int windowBits);
int inflate(z_stream *strm, int flush);
int inflateEnd(z_stream *strm);

typedef struct gzFile_s *gzFile;

gzFile gzopen(const char *path, const char *mode);
char *gzgets(gzFile file, char *buf, int len);
int gzread(gzFile file, void *buf, unsigned len);
int gzclose(gzFile file);

#endif
