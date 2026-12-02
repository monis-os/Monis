/* zlib compat shim: decode-up-front on top of user/libc/inflate.c's
 * inflate_mem(). See include/zlib.h for why this doesn't match zlib's real
 * streaming ABI - every caller here has its whole input available at once. */
#include <zlib.h>
#include <image.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

int inflateInit2(z_stream *strm, int windowBits)
{
    if (!strm)
        return Z_STREAM_ERROR;
    (void)windowBits; /* we auto-detect zlib vs gzip framing below */

    strm->__out_buf = NULL;
    strm->__out_len = 0;
    strm->__out_pos = 0;
    strm->__done = 0;
    strm->total_in = strm->avail_in;
    strm->total_out = 0;
    strm->msg = NULL;

    int format;
    if (strm->avail_in >= 2 && strm->next_in[0] == 0x1F && strm->next_in[1] == 0x8B)
        format = INFLATE_GZIP;
    else if (strm->avail_in >= 2 && (strm->next_in[0] & 0x0F) == 8)
        format = INFLATE_ZLIB;
    else
        format = INFLATE_RAW;

    uint8_t *out = NULL;
    long n = inflate_mem(strm->next_in, strm->avail_in, &out, (size_t)-1, format);
    if (n < 0) {
        strm->msg = "inflate failed";
        return Z_DATA_ERROR;
    }
    strm->__out_buf = out;
    strm->__out_len = (size_t)n;
    return Z_OK;
}

int inflate(z_stream *strm, int flush)
{
    (void)flush;
    if (!strm)
        return Z_STREAM_ERROR;

    if (!strm->__out_buf) {
        /* inflateInit2 failed to produce output (e.g. zero-length input). */
        return Z_STREAM_END;
    }

    size_t remaining = strm->__out_len - strm->__out_pos;
    size_t n = remaining < strm->avail_out ? remaining : strm->avail_out;
    if (n > 0) {
        memcpy(strm->next_out, strm->__out_buf + strm->__out_pos, n);
        strm->next_out += n;
        strm->avail_out -= (unsigned)n;
        strm->__out_pos += n;
        strm->total_out += n;
    }

    if (strm->__out_pos >= strm->__out_len) {
        strm->__done = 1;
        return Z_STREAM_END;
    }
    return Z_OK;
}

int inflateEnd(z_stream *strm)
{
    if (!strm)
        return Z_STREAM_ERROR;
    free(strm->__out_buf);
    strm->__out_buf = NULL;
    return Z_OK;
}

/* ---- gzFile: gzip-or-plain file reading ---- */

struct gzFile_s {
    unsigned char *data;
    size_t len;
    size_t pos;
};

gzFile gzopen(const char *path, const char *mode)
{
    (void)mode; /* read-only, matching NetSurf's usage */

    FILE *f = fopen(path, "rb");
    if (!f)
        return NULL;

    if (fseek(f, 0, SEEK_END) != 0) { fclose(f); return NULL; }
    long size = ftell(f);
    if (size < 0) { fclose(f); return NULL; }
    rewind(f);

    unsigned char *raw = malloc((size_t)size ? (size_t)size : 1);
    if (!raw) { fclose(f); return NULL; }
    size_t got = fread(raw, 1, (size_t)size, f);
    fclose(f);

    struct gzFile_s *gz = malloc(sizeof *gz);
    if (!gz) { free(raw); return NULL; }

    if (got >= 2 && raw[0] == 0x1F && raw[1] == 0x8B) {
        uint8_t *out = NULL;
        long n = inflate_mem(raw, got, &out, (size_t)-1, INFLATE_GZIP);
        free(raw);
        if (n < 0) { free(gz); return NULL; }
        gz->data = out;
        gz->len = (size_t)n;
    } else {
        /* Plain, uncompressed file. */
        gz->data = raw;
        gz->len = got;
    }
    gz->pos = 0;
    return gz;
}

char *gzgets(gzFile file, char *buf, int len)
{
    if (!file || !buf || len <= 0)
        return NULL;
    if (file->pos >= file->len)
        return NULL;

    int i = 0;
    while (i < len - 1 && file->pos < file->len) {
        char c = (char)file->data[file->pos++];
        buf[i++] = c;
        if (c == '\n')
            break;
    }
    buf[i] = 0;
    return buf;
}

int gzread(gzFile file, void *buf, unsigned len)
{
    if (!file)
        return -1;
    size_t remaining = file->len - file->pos;
    size_t n = remaining < len ? remaining : len;
    memcpy(buf, file->data + file->pos, n);
    file->pos += n;
    return (int)n;
}

int gzclose(gzFile file)
{
    if (!file)
        return Z_STREAM_ERROR;
    free(file->data);
    free(file);
    return Z_OK;
}
