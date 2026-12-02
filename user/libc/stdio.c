/*
 * Monis standard I/O streams implementation (freestanding libc).
 */

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <fcntl.h>
#include <errno.h>
#include <stdarg.h>

#define _IONBF 0
#define _IOLBF 1
#define _IOFBF 2

struct _FILE {
    int fd;
    int flags;
    int buf_mode;
    int eof;
    int error;
    int unget;

    size_t r_pos;
    size_t r_len;
    unsigned char r_buf[BUFSIZ];

    size_t w_len;
    unsigned char w_buf[BUFSIZ];

    struct _FILE *next;
};

static struct _FILE _stderr_file = {
    .fd = STDERR_FILENO,
    .flags = O_WRONLY,
    .buf_mode = _IONBF,
    .eof = 0,
    .error = 0,
    .unget = -1,
    .r_pos = 0,
    .r_len = 0,
    .r_buf = {0},
    .w_len = 0,
    .w_buf = {0},
    .next = NULL,
};

static struct _FILE _stdout_file = {
    .fd = STDOUT_FILENO,
    .flags = O_WRONLY,
    .buf_mode = _IOFBF,
    .eof = 0,
    .error = 0,
    .unget = -1,
    .r_pos = 0,
    .r_len = 0,
    .r_buf = {0},
    .w_len = 0,
    .w_buf = {0},
    .next = &_stderr_file,
};

static struct _FILE _stdin_file = {
    .fd = STDIN_FILENO,
    .flags = O_RDONLY,
    .buf_mode = _IOFBF,
    .eof = 0,
    .error = 0,
    .unget = -1,
    .r_pos = 0,
    .r_len = 0,
    .r_buf = {0},
    .w_len = 0,
    .w_buf = {0},
    .next = &_stdout_file,
};

FILE *stdin = &_stdin_file;
FILE *stdout = &_stdout_file;
FILE *stderr = &_stderr_file;

static FILE *open_streams = &_stdin_file;
static int stdout_isatty_checked = 0;

static void ensure_stdout_mode(void) {
    if (!stdout_isatty_checked) {
        stdout_isatty_checked = 1;
        if (isatty(STDOUT_FILENO)) {
            _stdout_file.buf_mode = _IOLBF;
        } else {
            _stdout_file.buf_mode = _IOFBF;
        }
    }
}

static int parse_mode(const char *mode, int *out_flags) {
    if (!mode || mode[0] == '\0') {
        return -1;
    }
    char base = mode[0];
    if (base != 'r' && base != 'w' && base != 'a') {
        return -1;
    }
    int plus = 0;
    for (const char *p = mode + 1; *p; p++) {
        if (*p == '+') {
            plus = 1;
        } else if (*p == 'b') {
            continue;
        } else {
            return -1;
        }
    }

    int flags = 0;
    if (base == 'r') {
        flags = plus ? O_RDWR : O_RDONLY;
    } else if (base == 'w') {
        flags = (plus ? O_RDWR : O_WRONLY) | O_CREAT | O_TRUNC;
    } else { /* 'a' */
        flags = (plus ? O_RDWR : O_WRONLY) | O_CREAT | O_APPEND;
    }
    *out_flags = flags;
    return 0;
}

FILE *fopen(const char *path, const char *mode) {
    if (!path || !mode) {
        errno = EINVAL;
        return NULL;
    }
    int flags = 0;
    if (parse_mode(mode, &flags) < 0) {
        errno = EINVAL;
        return NULL;
    }
    int fd = open(path, flags, 0666);
    if (fd < 0) {
        return NULL; /* errno set by open() */
    }
    FILE *f = fdopen(fd, mode);
    if (!f) {
        close(fd);
        return NULL;
    }
    return f;
}

FILE *fdopen(int fd, const char *mode) {
    if (fd < 0 || !mode) {
        errno = EBADF;
        return NULL;
    }
    int flags = 0;
    if (parse_mode(mode, &flags) < 0) {
        errno = EINVAL;
        return NULL;
    }
    FILE *f = (FILE *)malloc(sizeof(FILE));
    if (!f) {
        errno = ENOMEM;
        return NULL;
    }
    memset(f, 0, sizeof(FILE));
    f->fd = fd;
    f->flags = flags;
    f->unget = -1;
    if (fd == STDERR_FILENO) {
        f->buf_mode = _IONBF;
    } else if (fd == STDOUT_FILENO && isatty(fd)) {
        f->buf_mode = _IOLBF;
    } else {
        f->buf_mode = _IOFBF;
    }

    f->next = open_streams;
    open_streams = f;
    return f;
}

int fflush(FILE *f) {
    if (!f) {
        int ret = 0;
        for (FILE *cur = open_streams; cur; cur = cur->next) {
            if (cur->fd >= 0) {
                if (fflush(cur) != 0) {
                    ret = EOF;
                }
            }
        }
        return ret;
    }

    if (f->fd < 0) {
        errno = EBADF;
        return EOF;
    }

    if (f == stdout) {
        ensure_stdout_mode();
    }

    if (f->w_len == 0) {
        return 0;
    }

    size_t written = 0;
    while (written < f->w_len) {
        ssize_t n = write(f->fd, f->w_buf + written, f->w_len - written);
        if (n <= 0) {
            f->error = 1;
            if (written > 0) {
                memmove(f->w_buf, f->w_buf + written, f->w_len - written);
                f->w_len -= written;
            }
            return EOF;
        }
        written += (size_t)n;
    }
    f->w_len = 0;
    return 0;
}

int fclose(FILE *f) {
    if (!f || f->fd < 0) {
        errno = EBADF;
        return EOF;
    }
    int flush_ret = fflush(f);
    int close_ret = close(f->fd);
    f->fd = -1;

    FILE **curr = &open_streams;
    while (*curr) {
        if (*curr == f) {
            *curr = f->next;
            break;
        }
        curr = &(*curr)->next;
    }

    if (f != stdin && f != stdout && f != stderr) {
        free(f);
    }

    if (flush_ret != 0 || close_ret != 0) {
        return EOF;
    }
    return 0;
}

void __stdio_flush_all(void) {
    (void)fflush(NULL);
}

int feof(FILE *f) {
    return f ? f->eof : 0;
}

int ferror(FILE *f) {
    return f ? f->error : 0;
}

void clearerr(FILE *f) {
    if (f) {
        f->eof = 0;
        f->error = 0;
    }
}

int fileno(FILE *f) {
    if (!f || f->fd < 0) {
        errno = EBADF;
        return -1;
    }
    return f->fd;
}

int fseek(FILE *f, long off, int whence) {
    if (!f || f->fd < 0) {
        errno = EBADF;
        return -1;
    }
    if (whence != SEEK_SET && whence != SEEK_CUR && whence != SEEK_END) {
        errno = EINVAL;
        return -1;
    }
    if (fflush(f) != 0) {
        return -1;
    }
    if (whence == SEEK_CUR) {
        off_t cur = lseek(f->fd, 0, SEEK_CUR);
        if (cur == (off_t)-1) {
            f->error = 1;
            return -1;
        }
        cur -= (off_t)(f->r_len - f->r_pos);
        if (f->unget != -1) {
            cur -= 1;
        }
        off_t target = cur + (off_t)off;
        if (target < 0) {
            errno = EINVAL;
            f->error = 1;
            return -1;
        }
        off_t res = lseek(f->fd, target, SEEK_SET);
        if (res == (off_t)-1) {
            f->error = 1;
            return -1;
        }
    } else {
        off_t res = lseek(f->fd, (off_t)off, whence);
        if (res == (off_t)-1) {
            f->error = 1;
            return -1;
        }
    }
    f->r_pos = 0;
    f->r_len = 0;
    f->unget = -1;
    f->eof = 0;
    return 0;
}

long ftell(FILE *f) {
    if (!f || f->fd < 0) {
        errno = EBADF;
        return -1;
    }
    if (fflush(f) != 0) {
        return -1;
    }
    off_t pos = lseek(f->fd, 0, SEEK_CUR);
    if (pos == (off_t)-1) {
        f->error = 1;
        return -1;
    }
    pos -= (off_t)(f->r_len - f->r_pos);
    if (f->unget != -1) {
        pos -= 1;
    }
    return (long)pos;
}

void rewind(FILE *f) {
    if (f) {
        (void)fseek(f, 0L, SEEK_SET);
        clearerr(f);
    }
}

int ungetc(int c, FILE *f) {
    if (c == EOF || !f || f->fd < 0) {
        return EOF;
    }
    if (f->unget != -1) {
        return EOF;
    }
    f->unget = (unsigned char)c;
    f->eof = 0;
    return (unsigned char)c;
}

int fgetc(FILE *f) {
    if (!f || f->fd < 0) {
        errno = EBADF;
        return EOF;
    }
    if (f == stdin) {
        fflush(stdout);
    }
    if (f->unget != -1) {
        int c = f->unget;
        f->unget = -1;
        return c;
    }
    if (f->w_len > 0) {
        if (fflush(f) != 0) {
            return EOF;
        }
    }
    if (f->r_pos < f->r_len) {
        return (unsigned char)f->r_buf[f->r_pos++];
    }
    if (f->eof || f->error) {
        return EOF;
    }
    ssize_t nread = read(f->fd, f->r_buf, BUFSIZ);
    if (nread == 0) {
        f->eof = 1;
        return EOF;
    }
    if (nread < 0) {
        f->error = 1;
        return EOF;
    }
    f->r_pos = 0;
    f->r_len = (size_t)nread;
    return (unsigned char)f->r_buf[f->r_pos++];
}

int getc(FILE *f) {
    return fgetc(f);
}

int getchar(void) {
    return fgetc(stdin);
}

char *fgets(char *s, int n, FILE *f) {
    if (!s || !f || n <= 0) {
        return NULL;
    }
    if (n == 1) {
        s[0] = '\0';
        return s;
    }
    int i = 0;
    while (i < n - 1) {
        int c = fgetc(f);
        if (c == EOF) {
            if (i == 0) {
                return NULL;
            }
            break;
        }
        s[i++] = (char)c;
        if (c == '\n') {
            break;
        }
    }
    s[i] = '\0';
    return s;
}

size_t fread(void *ptr, size_t size, size_t n, FILE *f) {
    if (!ptr || !f || f->fd < 0 || size == 0 || n == 0) {
        return 0;
    }
    if (f == stdin) {
        fflush(stdout);
    }
    if (f->w_len > 0) {
        if (fflush(f) != 0) {
            return 0;
        }
    }

    size_t total_bytes = size * n;
    unsigned char *out = (unsigned char *)ptr;
    size_t total_read = 0;

    while (total_read < total_bytes) {
        if (f->unget != -1) {
            out[total_read++] = (unsigned char)f->unget;
            f->unget = -1;
            continue;
        }
        if (f->r_pos < f->r_len) {
            size_t avail = f->r_len - f->r_pos;
            size_t need = total_bytes - total_read;
            size_t take = (need < avail) ? need : avail;
            memcpy(out + total_read, f->r_buf + f->r_pos, take);
            f->r_pos += take;
            total_read += take;
            continue;
        }
        if (f->eof || f->error) {
            break;
        }
        ssize_t nread = read(f->fd, f->r_buf, BUFSIZ);
        if (nread == 0) {
            f->eof = 1;
            break;
        }
        if (nread < 0) {
            f->error = 1;
            break;
        }
        f->r_pos = 0;
        f->r_len = (size_t)nread;
    }

    return total_read / size;
}

int fputc(int c, FILE *f) {
    if (!f || f->fd < 0) {
        errno = EBADF;
        return EOF;
    }
    if (f == stdout) {
        ensure_stdout_mode();
    }
    if (f->unget != -1 || f->r_pos < f->r_len) {
        off_t unread = (off_t)(f->r_len - f->r_pos);
        if (f->unget != -1) {
            unread++;
        }
        (void)lseek(f->fd, -unread, SEEK_CUR);
        f->r_pos = 0;
        f->r_len = 0;
        f->unget = -1;
    }

    unsigned char ch = (unsigned char)c;
    if (f->buf_mode == _IONBF) {
        ssize_t w = write(f->fd, &ch, 1);
        if (w != 1) {
            f->error = 1;
            return EOF;
        }
        return ch;
    }

    /* A failed flush can leave the buffer full: never store past its end. */
    if (f->w_len >= BUFSIZ && fflush(f) != 0)
        return EOF;
    f->w_buf[f->w_len++] = ch;
    if (f->buf_mode == _IOLBF) {
        if (ch == '\n' || f->w_len >= BUFSIZ) {
            if (fflush(f) != 0) {
                return EOF;
            }
        }
    } else {
        if (f->w_len >= BUFSIZ) {
            if (fflush(f) != 0) {
                return EOF;
            }
        }
    }
    return ch;
}

int putc(int c, FILE *f) {
    return fputc(c, f);
}

int putchar(int c) {
    return fputc(c, stdout);
}

size_t fwrite(const void *ptr, size_t size, size_t n, FILE *f) {
    if (!ptr || !f || f->fd < 0 || size == 0 || n == 0) {
        return 0;
    }
    if (f == stdout) {
        ensure_stdout_mode();
    }
    if (f->unget != -1 || f->r_pos < f->r_len) {
        off_t unread = (off_t)(f->r_len - f->r_pos);
        if (f->unget != -1) {
            unread++;
        }
        (void)lseek(f->fd, -unread, SEEK_CUR);
        f->r_pos = 0;
        f->r_len = 0;
        f->unget = -1;
    }

    size_t total_bytes = size * n;
    const unsigned char *p = (const unsigned char *)ptr;

    if (f->buf_mode == _IONBF) {
        size_t written = 0;
        while (written < total_bytes) {
            ssize_t res = write(f->fd, p + written, total_bytes - written);
            if (res <= 0) {
                f->error = 1;
                break;
            }
            written += (size_t)res;
        }
        return written / size;
    }

    if (f->buf_mode == _IOLBF) {
        size_t i = 0;
        for (i = 0; i < total_bytes; i++) {
            if (f->w_len >= BUFSIZ && fflush(f) != 0)
                break;
            f->w_buf[f->w_len++] = p[i];
            if (p[i] == '\n' || f->w_len >= BUFSIZ) {
                if (fflush(f) != 0) {
                    break;
                }
            }
        }
        return i / size;
    }

    /* _IOFBF */
    size_t written = 0;
    while (written < total_bytes) {
        size_t avail = BUFSIZ - f->w_len;
        size_t chunk = total_bytes - written;
        if (chunk > avail) {
            chunk = avail;
        }
        memcpy(f->w_buf + f->w_len, p + written, chunk);
        f->w_len += chunk;
        written += chunk;
        if (f->w_len >= BUFSIZ) {
            if (fflush(f) != 0) {
                break;
            }
        }
    }
    return written / size;
}

int puts(const char *s) {
    if (!s) {
        return EOF;
    }
    size_t len = strlen(s);
    if (fwrite(s, 1, len, stdout) != len) {
        return EOF;
    }
    if (fputc('\n', stdout) == EOF) {
        return EOF;
    }
    return 0;
}

int fputs(const char *s, FILE *f) {
    if (!s || !f) {
        return EOF;
    }
    size_t len = strlen(s);
    if (fwrite(s, 1, len, f) != len) {
        return EOF;
    }
    return 0;
}

int vfprintf(FILE *f, const char *fmt, va_list ap) {
    if (!f || !fmt) {
        return -1;
    }
    char stack_buf[512];
    va_list ap_copy;
    va_copy(ap_copy, ap);
    int len = vsnprintf(stack_buf, sizeof(stack_buf), fmt, ap_copy);
    va_end(ap_copy);

    if (len < 0) {
        return len;
    }

    if ((size_t)len < sizeof(stack_buf)) {
        size_t written = fwrite(stack_buf, 1, (size_t)len, f);
        return (written == (size_t)len) ? len : -1;
    }

    char *heap_buf = (char *)malloc((size_t)len + 1);
    if (!heap_buf) {
        return -1;
    }
    va_copy(ap_copy, ap);
    vsnprintf(heap_buf, (size_t)len + 1, fmt, ap_copy);
    va_end(ap_copy);

    size_t written = fwrite(heap_buf, 1, (size_t)len, f);
    free(heap_buf);
    return (written == (size_t)len) ? len : -1;
}

int vprintf(const char *fmt, va_list ap) {
    return vfprintf(stdout, fmt, ap);
}

int printf(const char *fmt, ...) {
    va_list ap;
    va_start(ap, fmt);
    int ret = vfprintf(stdout, fmt, ap);
    va_end(ap);
    return ret;
}

int fprintf(FILE *f, const char *fmt, ...) {
    va_list ap;
    va_start(ap, fmt);
    int ret = vfprintf(f, fmt, ap);
    va_end(ap);
    return ret;
}

void perror(const char *s) {
    char *err_str = strerror(errno);
    if (!err_str) {
        err_str = "Unknown error";
    }
    if (s && s[0] != '\0') {
        fprintf(stderr, "%s: %s\n", s, err_str);
    } else {
        fprintf(stderr, "%s\n", err_str);
    }
}
