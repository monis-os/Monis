/* wget: minimal HTTP/1.1 GET client with redirect and chunked support. */
#include <stdio.h>
#include <monis/i18n.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <errno.h>
#include <monis.h>
#include <sys/socket.h>
#include <netinet/in.h>
#include <arpa/inet.h>
#include <netdb.h>

#define MAX_REDIRECTS 5

struct conn {
    int fd;
    uint8_t buf[8192];
    size_t len, pos;
    int eof;
};

static ssize_t conn_fill(struct conn *c)
{
    if (c->pos < c->len)
        return (ssize_t)(c->len - c->pos);
    if (c->eof)
        return 0;
    ssize_t n = read(c->fd, c->buf, sizeof c->buf);
    if (n <= 0) {
        c->eof = 1;
        return n;
    }
    c->pos = 0;
    c->len = (size_t)n;
    return n;
}

/* Reads a line (without the trailing \r\n) into line[maxlen]. Returns the
 * length, or -1 at EOF with nothing read. */
static int conn_getline(struct conn *c, char *line, size_t maxlen)
{
    size_t i = 0;
    for (;;) {
        if (c->pos >= c->len) {
            ssize_t n = conn_fill(c);
            if (n <= 0) {
                if (i == 0)
                    return -1;
                break;
            }
        }
        char ch = (char)c->buf[c->pos++];
        if (ch == '\n')
            break;
        if (i + 1 < maxlen)
            line[i++] = ch;
    }
    if (i > 0 && line[i - 1] == '\r')
        i--;
    line[i] = '\0';
    return (int)i;
}

static ssize_t conn_read(struct conn *c, void *dst, size_t n)
{
    if (c->pos >= c->len) {
        ssize_t r = conn_fill(c);
        if (r <= 0)
            return r;
    }
    size_t avail = c->len - c->pos;
    size_t take = avail < n ? avail : n;
    memcpy(dst, c->buf + c->pos, take);
    c->pos += take;
    return (ssize_t)take;
}

static int ci_contains(const char *hay, const char *needle)
{
    size_t nlen = strlen(needle);
    for (const char *p = hay; *p; p++)
        if (strncasecmp(p, needle, nlen) == 0)
            return 1;
    return 0;
}

static int full_write(int fd, const void *buf, size_t n)
{
    const uint8_t *p = buf;
    size_t done = 0;
    while (done < n) {
        ssize_t w = write(fd, p + done, n - done);
        if (w <= 0)
            return -1;
        done += (size_t)w;
    }
    return 0;
}

/* Returns 0 (http), -1 (malformed), -2 (https). */
static int parse_url(const char *url, char *host, size_t hostcap, int *port,
                      char *path, size_t pathcap)
{
    const char *p = url;
    if (strncmp(p, "http://", 7) == 0) {
        p += 7;
    } else if (strncmp(p, "https://", 8) == 0) {
        return -2;
    } else {
        return -1;
    }
    const char *slash = strchr(p, '/');
    const char *hp_end = slash ? slash : p + strlen(p);
    const char *colon = memchr(p, ':', (size_t)(hp_end - p));
    size_t hlen;
    if (colon) {
        hlen = (size_t)(colon - p);
        *port = atoi(colon + 1);
        if (*port <= 0 || *port > 65535)
            return -1;
    } else {
        hlen = (size_t)(hp_end - p);
        *port = 80;
    }
    if (hlen == 0 || hlen >= hostcap)
        return -1;
    memcpy(host, p, hlen);
    host[hlen] = '\0';
    if (slash) {
        if (strlen(slash) >= pathcap)
            return -1;
        strcpy(path, slash);
    } else {
        strcpy(path, "/");
    }
    return 0;
}

static void default_filename(const char *path, char *out, size_t cap)
{
    const char *last = strrchr(path, '/');
    const char *base = last ? last + 1 : path;
    char tmp[256];
    strncpy(tmp, base, sizeof tmp - 1);
    tmp[sizeof tmp - 1] = '\0';
    char *q = strchr(tmp, '?');
    if (q)
        *q = '\0';
    if (tmp[0] == '\0')
        strcpy(tmp, "index.html");
    strncpy(out, tmp, cap - 1);
    out[cap - 1] = '\0';
}

/* Resolves a Location header against the current host/port/path.
 * Returns 0 on success, -1 malformed, -2 https. */
static int resolve_location(const char *loc, char *host, size_t hostcap, int *port,
                             char *path, size_t pathcap)
{
    if (strncmp(loc, "http://", 7) == 0 || strncmp(loc, "https://", 8) == 0)
        return parse_url(loc, host, hostcap, port, path, pathcap);
    if (loc[0] == '/') {
        if (strlen(loc) >= pathcap)
            return -1;
        strcpy(path, loc);
        return 0;
    }
    /* relative to the directory of the current path */
    char dir[512];
    strncpy(dir, path, sizeof dir - 1);
    dir[sizeof dir - 1] = '\0';
    char *slash = strrchr(dir, '/');
    if (slash)
        slash[1] = '\0';
    else
        strcpy(dir, "/");
    if (strlen(dir) + strlen(loc) >= pathcap)
        return -1;
    strcpy(path, dir);
    strcat(path, loc);
    return 0;
}

int main(int argc, char **argv)
{
    const char *outarg = NULL;
    const char *url = NULL;

    for (int i = 1; i < argc; i++) {
        if (strcmp(argv[i], "-O") == 0 && i + 1 < argc) {
            outarg = argv[++i];
        } else if (!url) {
            url = argv[i];
        } else {
            fprintf(stderr, T("usage: wget [-O file|-O -] http://host[:port]/path\n"));
            return 1;
        }
    }
    if (!url) {
        fprintf(stderr, T("usage: wget [-O file|-O -] http://host[:port]/path\n"));
        return 1;
    }

    char host[128], path[512];
    int port;
    int pr = parse_url(url, host, sizeof host, &port, path, sizeof path);

    int redirects = 0;
    int status = 0;
    struct conn c;
    memset(&c, 0, sizeof c);
    c.fd = -1;

    for (;;) {
        if (pr == -2) {
            fprintf(stderr, T("https is not supported yet\n"));
            return 1;
        }
        if (pr < 0) {
            fprintf(stderr, T("wget: malformed URL '%s'\n"), url);
            return 1;
        }

        uint32_t addr;
        int rr = resolve_host(host, &addr);
        if (rr < 0) {
            fprintf(stderr, T("wget: %s: %s\n"), host, strerror(-rr));
            return 1;
        }

        int fd = socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
        if (fd < 0) {
            perror("wget: socket");
            return 1;
        }
        struct sockaddr_in sa;
        memset(&sa, 0, sizeof sa);
        sa.sin_family = AF_INET;
        sa.sin_port = htons((uint16_t)port);
        sa.sin_addr = addr;
        sockopt(fd, SO_RCVTIMEO_MS, 10000);
        if (connect(fd, &sa, sizeof sa) < 0) {
            fprintf(stderr, T("wget: connect to %s:%d: %s\n"), host, port, strerror(errno));
            close(fd);
            return 1;
        }

        char req[768];
        int rn = snprintf(req, sizeof req,
                           "GET %s HTTP/1.1\r\n"
                           "Host: %s\r\n"
                           "User-Agent: Monis/0.1\r\n"
                           "Connection: close\r\n"
                           "Accept-Encoding: identity\r\n"
                           "\r\n",
                           path, host);
        if (rn < 0 || (size_t)rn >= sizeof req || full_write(fd, req, (size_t)rn) < 0) {
            fprintf(stderr, T("wget: request send failed\n"));
            close(fd);
            return 1;
        }

        memset(&c, 0, sizeof c);
        c.fd = fd;

        char line[1024];
        if (conn_getline(&c, line, sizeof line) < 0) {
            fprintf(stderr, T("wget: no response from %s\n"), host);
            close(fd);
            return 1;
        }
        /* "HTTP/1.1 200 OK" */
        status = 0;
        char *sp = strchr(line, ' ');
        if (sp)
            status = atoi(sp + 1);
        if (status <= 0) {
            fprintf(stderr, T("wget: bad status line: %s\n"), line);
            close(fd);
            return 1;
        }

        long content_length = -1;
        int chunked = 0;
        char location[512];
        location[0] = '\0';

        for (;;) {
            int ln = conn_getline(&c, line, sizeof line);
            if (ln <= 0)
                break; /* blank line or EOF: end of headers */
            char *colon = strchr(line, ':');
            if (!colon)
                continue;
            *colon = '\0';
            char *val = colon + 1;
            while (*val == ' ' || *val == '\t')
                val++;
            if (strcasecmp(line, "Content-Length") == 0) {
                content_length = atol(val);
            } else if (strcasecmp(line, "Transfer-Encoding") == 0) {
                if (ci_contains(val, "chunked"))
                    chunked = 1;
            } else if (strcasecmp(line, "Location") == 0) {
                strncpy(location, val, sizeof location - 1);
                location[sizeof location - 1] = '\0';
            }
        }

        int is_redirect = (status == 301 || status == 302 || status == 303 ||
                            status == 307 || status == 308);
        if (is_redirect && location[0] && redirects < MAX_REDIRECTS) {
            redirects++;
            close(fd);
            char nhost[128], npath[512];
            int nport;
            strncpy(nhost, host, sizeof nhost - 1); nhost[sizeof nhost - 1] = '\0';
            nport = port;
            strncpy(npath, path, sizeof npath - 1); npath[sizeof npath - 1] = '\0';
            int lr = resolve_location(location, nhost, sizeof nhost, &nport, npath, sizeof npath);
            if (lr < 0) {
                if (lr == -2)
                    fprintf(stderr, T("https is not supported yet\n"));
                else
                    fprintf(stderr, T("wget: malformed redirect Location '%s'\n"), location);
                return 1;
            }
            strcpy(host, nhost);
            port = nport;
            strcpy(path, npath);
            pr = 0;
            continue;
        }

        /* Not a redirect (or out of redirects): fetch the body. */
        char outfile[256];
        int to_stdout = 0;
        if (outarg) {
            if (strcmp(outarg, "-") == 0)
                to_stdout = 1;
            else {
                strncpy(outfile, outarg, sizeof outfile - 1);
                outfile[sizeof outfile - 1] = '\0';
            }
        } else {
            default_filename(path, outfile, sizeof outfile);
        }

        FILE *out = to_stdout ? stdout : fopen(outfile, "wb");
        if (!out) {
            fprintf(stderr, T("wget: cannot open %s: %s\n"), outfile, strerror(errno));
            close(fd);
            return 1;
        }

        uint64_t total = 0;
        uint8_t body[4096];

        if (chunked) {
            for (;;) {
                char clen_line[64];
                int cl = conn_getline(&c, clen_line, sizeof clen_line);
                if (cl < 0)
                    break;
                char *semi = strchr(clen_line, ';');
                if (semi)
                    *semi = '\0';
                long chunk_size = strtol(clen_line, NULL, 16);
                if (chunk_size <= 0)
                    break;
                long remaining = chunk_size;
                while (remaining > 0) {
                    size_t want = (size_t)remaining < sizeof body ? (size_t)remaining : sizeof body;
                    ssize_t n = conn_read(&c, body, want);
                    if (n <= 0)
                        goto done;
                    fwrite(body, 1, (size_t)n, out);
                    total += (uint64_t)n;
                    remaining -= n;
                }
                char crlf[4];
                conn_getline(&c, crlf, sizeof crlf); /* trailing CRLF after chunk data */
            }
            /* drain optional trailing headers */
            char trailer[256];
            while (conn_getline(&c, trailer, sizeof trailer) > 0)
                ;
        } else if (content_length >= 0) {
            long remaining = content_length;
            while (remaining > 0) {
                size_t want = (size_t)remaining < sizeof body ? (size_t)remaining : sizeof body;
                ssize_t n = conn_read(&c, body, want);
                if (n <= 0)
                    break;
                fwrite(body, 1, (size_t)n, out);
                total += (uint64_t)n;
                remaining -= n;
            }
        } else {
            for (;;) {
                ssize_t n = conn_read(&c, body, sizeof body);
                if (n <= 0)
                    break;
                fwrite(body, 1, (size_t)n, out);
                total += (uint64_t)n;
            }
        }
done:
        if (!to_stdout) {
            fclose(out);
            fprintf(stderr, "%d %s\n", status, status == 200 ? "OK" : "response");
            fprintf(stderr, T("%llu bytes received, saved to '%s'\n"),
                    (unsigned long long)total, outfile);
        }
        close(fd);
        return (status >= 200 && status < 300) ? 0 : 1;
    }
}
