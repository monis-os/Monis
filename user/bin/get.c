/* get: fetch a web page over http or https and print the body. */
#include <http.h>
#include <stdio.h>
#include <monis/i18n.h>
#include <string.h>
#include <unistd.h>

int main(int argc, char **argv)
{
    if (argc < 2) {
        fprintf(stderr, T("usage: get URL\n"));
        return 2;
    }
    struct http_response r;
    int err = http_get(argv[1], &r, 8 << 20);
    if (err) {
        fprintf(stderr, T("get: %s\n"), http_strerror(err));
        return 1;
    }
    fprintf(stderr, T("%d %s, %lu bytes%s%s%s\n"), r.status, r.url, (unsigned long)r.len,
            r.secure ? ", " : "", r.security, r.truncated ? T(" (truncated)") : "");
    for (size_t off = 0; off < r.len;) {
        ssize_t n = write(1, r.body + off, r.len - off);
        if (n <= 0)
            break;
        off += (size_t)n;
    }
    http_free(&r);
    return r.status >= 400;
}
