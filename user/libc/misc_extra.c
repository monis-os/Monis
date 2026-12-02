/* Small POSIX odds and ends with no existing home: isascii, strtof,
 * realpath, access, ftruncate, signal, inet_pton. */
#include <ctype.h>
#include <stdlib.h>
#include <string.h>
#include <stdio.h>
#include <errno.h>
#include <unistd.h>
#include <signal.h>
#include <sys/stat.h>
#include <arpa/inet.h>

int isascii(int c)
{
    return c >= 0 && c <= 0x7F;
}

double strtod(const char *s, char **end)
{
    while (*s == ' ' || *s == '\t')
        s++;
    double v = 0.0, sign = 1.0, frac = 0.0, fracdiv = 1.0;
    const char *p = s;
    if (*p == '+' || *p == '-') {
        if (*p == '-')
            sign = -1.0;
        p++;
    }
    const char *digits_start = p;
    while (*p >= '0' && *p <= '9') {
        v = v * 10.0 + (*p - '0');
        p++;
    }
    if (*p == '.') {
        p++;
        while (*p >= '0' && *p <= '9') {
            frac = frac * 10.0 + (*p - '0');
            fracdiv *= 10.0;
            p++;
        }
        v += frac / fracdiv;
    }
    if (p == digits_start && *p != '.') {
        if (end)
            *end = (char *)s;
        return 0.0;
    }
    if (*p == 'e' || *p == 'E') {
        const char *savep = p;
        p++;
        double esign = 1.0;
        if (*p == '+' || *p == '-') {
            if (*p == '-')
                esign = -1.0;
            p++;
        }
        if (*p >= '0' && *p <= '9') {
            int exp = 0;
            while (*p >= '0' && *p <= '9') {
                exp = exp * 10 + (*p - '0');
                p++;
            }
            double scale = 1.0;
            for (int i = 0; i < exp; i++)
                scale *= 10.0;
            v = esign > 0 ? v * scale : v / scale;
        } else {
            p = savep;
        }
    }
    if (end)
        *end = (char *)p;
    return sign * v;
}

float strtof(const char *s, char **end)
{
    return (float)strtod(s, end);
}

int access(const char *path, int mode)
{
    (void)mode; /* Monis has no permission bits; existence is all we check. */
    struct stat st;
    if (stat(path, &st) < 0)
        return -1;
    return 0;
}

int ftruncate(int fd, off_t length)
{
    struct stat st;
    if (fstat(fd, &st) < 0)
        return -1;
    if (st.st_size == length)
        return 0;
    errno = ENOSYS;
    return -1;
}

sighandler_t signal(int signum, sighandler_t handler)
{
    (void)signum;
    (void)handler;
    return SIG_DFL;
}

int inet_pton(int af, const char *src, void *dst)
{
    if (af != AF_INET) {
        errno = EAFNOSUPPORT;
        return -1;
    }
    uint32_t addr;
    if (!inet_aton(src, &addr))
        return 0;
    memcpy(dst, &addr, sizeof(addr));
    return 1;
}

/* realpath: Monis has no symlinks, so this is pure lexical normalization of
 * "." and ".." against the current working directory (for a relative path)
 * or the given absolute path. */
char *realpath(const char *path, char *resolved)
{
    static char buf[PATH_MAX];
    char *out = resolved ? resolved : buf;

    if (!path) {
        errno = EINVAL;
        return NULL;
    }

    char tmp[PATH_MAX];
    if (path[0] == '/') {
        strncpy(tmp, path, sizeof(tmp) - 1);
        tmp[sizeof(tmp) - 1] = 0;
    } else {
        char cwd[PATH_MAX];
        if (!getcwd(cwd, sizeof cwd))
            return NULL;
        snprintf(tmp, sizeof tmp, "%s/%s", cwd, path);
    }

    /* Split into components, resolving "." and ".." lexically. */
    char *stack[256];
    int sp = 0;
    char work[PATH_MAX];
    strncpy(work, tmp, sizeof(work) - 1);
    work[sizeof(work) - 1] = 0;

    char *save;
    char *tok = strtok_r(work, "/", &save);
    while (tok) {
        if (strcmp(tok, ".") == 0) {
            /* skip */
        } else if (strcmp(tok, "..") == 0) {
            if (sp > 0)
                sp--;
        } else if (tok[0] != 0) {
            if (sp < 256)
                stack[sp++] = tok;
        }
        tok = strtok_r(NULL, "/", &save);
    }

    out[0] = '/';
    out[1] = 0;
    size_t len = 1;
    for (int i = 0; i < sp; i++) {
        size_t slen = strlen(stack[i]);
        if (len + slen + 2 > PATH_MAX) {
            errno = ENAMETOOLONG;
            return NULL;
        }
        if (len > 1)
            out[len++] = '/';
        memcpy(out + len, stack[i], slen);
        len += slen;
        out[len] = 0;
    }

    struct stat st;
    if (stat(out, &st) < 0)
        return NULL;

    return out;
}
