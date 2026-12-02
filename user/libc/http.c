/* HTTP/1.1 client: one request per connection (Connection: close). */
#include <http.h>
#include <tls.h>
#include <image.h>
#include <errno.h>
#include <stdlib.h>
#include <string.h>
#include <stdio.h>
#include <unistd.h>
#include <sys/socket.h>
#include <netinet/in.h>
#include <netdb.h>
#include <time.h>

/* "Mobile" gets the lighter mobile pages, which read better without CSS */
#define USER_AGENT "Mozilla/5.0 (Monis x86_64; Mobile) MonisBrowser/0.1"

static void copy(char *dst, const char *src, size_t n)
{
    size_t i = 0;
    for (; i + 1 < n && src[i]; i++)
        dst[i] = src[i];
    if (n)
        dst[i] = 0;
}

static int lower(int c)
{
    return c >= 'A' && c <= 'Z' ? c + 32 : c;
}

static bool prefix_ci(const char *s, const char *p)
{
    for (; *p; s++, p++)
        if (lower((unsigned char)*s) != *p)
            return false;
    return true;
}

/* ---- URLs ---- */

int url_parse(const char *s, struct url *u)
{
    memset(u, 0, sizeof *u);
    while (*s == ' ' || *s == '\t')
        s++;
    if (prefix_ci(s, "about:")) {
        strcpy(u->scheme, "about");
        copy(u->path, s + 6, sizeof u->path);
        return 0;
    }
    const char *p = strstr(s, "://");
    if (p) {
        size_t n = (size_t)(p - s);
        if (n >= sizeof u->scheme)
            return HTTP_E_URL;
        for (size_t i = 0; i < n; i++)
            u->scheme[i] = (char)lower((unsigned char)s[i]);
        s = p + 3;
    } else {
        strcpy(u->scheme, "https");            /* bare host names: assume https */
    }
    if (strcmp(u->scheme, "http") && strcmp(u->scheme, "https"))
        return HTTP_E_URL;
    u->port = u->scheme[4] == 's' ? 443 : 80;
    size_t h = 0;
    while (*s && *s != '/' && *s != '?' && *s != '#' && *s != ':' && *s != ' ') {
        if (h + 1 >= sizeof u->host)
            return HTTP_E_URL;
        u->host[h++] = (char)lower((unsigned char)*s++);
    }
    if (!h)
        return HTTP_E_URL;
    if (*s == ':') {
        unsigned port = 0;
        for (s++; *s >= '0' && *s <= '9'; s++)
            port = port * 10 + (unsigned)(*s - '0');
        if (!port || port > 65535)
            return HTTP_E_URL;
        u->port = (uint16_t)port;
    }
    size_t n = 0;
    if (*s != '/')
        u->path[n++] = '/';
    for (; *s && *s != '#' && n + 4 < sizeof u->path; s++) {
        if (*s == ' ') {                       /* keep requests well-formed */
            memcpy(u->path + n, "%20", 3);
            n += 3;
        } else {
            u->path[n++] = *s;
        }
    }
    u->path[n] = 0;
    return 0;
}

void url_format(const struct url *u, char *out, size_t n)
{
    if (!strcmp(u->scheme, "about")) {
        snprintf(out, n, "about:%s", u->path);
        return;
    }
    bool def = u->port == (u->scheme[4] == 's' ? 443 : 80);
    if (def)
        snprintf(out, n, "%s://%s%s", u->scheme, u->host, u->path);
    else
        snprintf(out, n, "%s://%s:%u%s", u->scheme, u->host, (unsigned)u->port, u->path);
}

/* removes "." and ".." segments from an absolute path, in place */
static void normalize(char *path)
{
    char *q = strchr(path, '?');
    char query[URL_MAX] = "";
    if (q) {
        copy(query, q, sizeof query);
        *q = 0;
    }
    char out[URL_MAX];
    size_t n = 0;
    const char *s = path;
    while (*s) {
        const char *e = strchr(s + 1, '/');
        size_t len = e ? (size_t)(e - s) : strlen(s);  /* segment including its leading '/' */
        if (len == 2 && s[1] == '.') {
            if (!e && n + 1 < sizeof out)
                out[n++] = '/';
        } else if (len == 3 && s[1] == '.' && s[2] == '.') {
            while (n && out[n - 1] != '/')     /* drop the previous segment */
                n--;
            if (n)
                n--;
            if (!e)
                out[n++] = '/';
        } else if (n + len < sizeof out) {
            memcpy(out + n, s, len);
            n += len;
        }
        s += len;
    }
    if (!n)
        out[n++] = '/';
    out[n] = 0;
    snprintf(path, URL_MAX, "%s%s", out, query);
}

void url_resolve(const char *base, const char *ref, char *out, size_t n)
{
    while (*ref == ' ' || *ref == '\t' || *ref == '\n' || *ref == '\r')
        ref++;
    struct url b;
    if (url_parse(base, &b) || !strcmp(b.scheme, "about")) {
        copy(out, ref, n);
        return;
    }
    const char *colon = strchr(ref, ':'), *slash = strchr(ref, '/');
    if (colon && (!slash || colon < slash) && colon > ref) {       /* absolute: scheme:... */
        copy(out, ref, n);
        return;
    }
    if (!*ref || *ref == '#') {
        url_format(&b, out, n);
        return;
    }
    if (ref[0] == '/' && ref[1] == '/') {
        snprintf(out, n, "%s:%s", b.scheme, ref);
        return;
    }
    char path[URL_MAX];
    if (ref[0] == '/') {
        copy(path, ref, sizeof path);
    } else if (ref[0] == '?') {
        char *q = strchr(b.path, '?');
        if (q)
            *q = 0;
        snprintf(path, sizeof path, "%s%s", b.path, ref);
    } else {
        char *q = strchr(b.path, '?');
        if (q)
            *q = 0;
        char *last = strrchr(b.path, '/');
        if (last)
            last[1] = 0;
        snprintf(path, sizeof path, "%s%s", b.path, ref);
    }
    char *hash = strchr(path, '#');
    if (hash)
        *hash = 0;
    normalize(path);
    copy(b.path, path, sizeof b.path);
    url_format(&b, out, n);
}

/* ---- connections ---- */

struct conn {
    int fd;
    struct tls *tls;
    char buf[4096];
    size_t pos, len;
};

static int conn_open(struct conn *c, const struct url *u, struct http_response *r)
{
    memset(c, 0, sizeof *c);
    int err;
    if (u->scheme[4] == 's') {
        c->tls = tls_connect(u->host, u->port, &err);
        if (!c->tls)
            return err;
        r->secure = true;
        copy(r->security, tls_cipher(c->tls), sizeof r->security);
        return 0;
    }
    uint32_t addr;
    if ((err = resolve_host(u->host, &addr)) < 0)
        return err;
    c->fd = socket(AF_INET, SOCK_STREAM, 0);
    if (c->fd < 0)
        return -errno;
    sockopt(c->fd, SO_RCVTIMEO_MS, 15000);
    struct sockaddr_in sa;
    memset(&sa, 0, sizeof sa);
    sa.sin_family = AF_INET;
    sa.sin_port = htons(u->port);
    sa.sin_addr = addr;
    if (connect(c->fd, &sa, sizeof sa) < 0) {
        err = -errno;
        close(c->fd);
        return err;
    }
    r->secure = false;
    r->security[0] = 0;
    return 0;
}

static void conn_close(struct conn *c)
{
    if (c->tls)
        tls_close(c->tls);
    else
        close(c->fd);
}

/* Monis: opt-in (http_request.keepalive) per-process connection reuse pool.
 * Idle connections are kept only when the previous response was read to a
 * known, complete end (Content-Length or the chunked terminator) and the
 * server didn't ask for "Connection: close" -- see the reusable/determinate
 * check in fetch(). */
#define POOL_SIZE    2
#define POOL_IDLE_MS 10000

struct pooled_conn {
    bool used;
    char scheme[8];
    char host[256];
    uint16_t port;
    struct conn c;
    uint64_t idle_at_ms;
};

static struct pooled_conn pool[POOL_SIZE];

static uint64_t mono_ms(void)
{
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (uint64_t)ts.tv_sec * 1000 + (uint64_t)(ts.tv_nsec / 1000000);
}

/* drops idle pooled connections older than POOL_IDLE_MS */
static void pool_reap(void)
{
    uint64_t now = mono_ms();
    for (int i = 0; i < POOL_SIZE; i++)
        if (pool[i].used && now - pool[i].idle_at_ms > POOL_IDLE_MS) {
            conn_close(&pool[i].c);
            pool[i].used = false;
        }
}

/* Monis: an idle HTTP connection should have no pending bytes at all -- any
 * data (the server sent something unsolicited, e.g. a close_notify-style
 * message) or EOF (recv() returns 0) means the peer went away while the
 * connection sat in the pool. The kernel's recv() has no MSG_PEEK (see
 * kernel/net/socket.c: sock_recvfrom() takes no flags at all), so this
 * can't peek without consuming the byte -- but that's fine: whenever this
 * returns true the connection is discarded, never reused, so losing that
 * byte doesn't matter. Only usable on the raw fd of a plain (non-TLS)
 * connection: struct tls (user/libc/tls.c) keeps its fd private and
 * exposes no accessor, and tls.c/tls.h are outside this fix's allowed
 * files, so TLS-pooled connections skip this active check and rely on the
 * ETIMEDOUT/EAGAIN-on-first-read stale detection in fetch() instead. */
static bool raw_conn_dead(int fd)
{
    if (sockopt(fd, SO_NONBLOCK, 1) < 0)
        return false;
    char b;
    ssize_t r = recv(fd, &b, 1, 0);
    int rerr = errno;
    sockopt(fd, SO_NONBLOCK, 0);
    if (r > 0)
        return true;                    /* unexpected data pending: dead */
    if (r == 0)
        return true;                    /* EOF: peer closed it */
    return rerr != EAGAIN;              /* a real error (not "no data yet"): dead */
}

/* takes a pooled idle connection matching u's origin, if any */
static bool pool_take(const struct url *u, struct conn *out)
{
    pool_reap();
    for (int i = 0; i < POOL_SIZE; i++) {
        if (pool[i].used && pool[i].port == u->port &&
                !strcmp(pool[i].scheme, u->scheme) && !strcmp(pool[i].host, u->host)) {
            if (!pool[i].c.tls && raw_conn_dead(pool[i].c.fd)) {
                conn_close(&pool[i].c);
                pool[i].used = false;
                continue;
            }
            *out = pool[i].c;
            pool[i].used = false;
            return true;
        }
    }
    return false;
}

/* stores an idle, reusable connection, evicting the oldest slot if full */
static void pool_put(const struct url *u, struct conn *c)
{
    pool_reap();
    int slot = -1;
    for (int i = 0; i < POOL_SIZE; i++)
        if (!pool[i].used) { slot = i; break; }
    if (slot < 0) {
        slot = 0;
        for (int i = 1; i < POOL_SIZE; i++)
            if (pool[i].idle_at_ms < pool[slot].idle_at_ms)
                slot = i;
        conn_close(&pool[slot].c);
    }
    pool[slot].used = true;
    copy(pool[slot].scheme, u->scheme, sizeof pool[slot].scheme);
    copy(pool[slot].host, u->host, sizeof pool[slot].host);
    pool[slot].port = u->port;
    pool[slot].c = *c;
    pool[slot].idle_at_ms = mono_ms();
}

static int conn_write(struct conn *c, const char *s, size_t n)
{
    if (c->tls)
        return tls_write(c->tls, s, n) == (ssize_t)n ? 0 : HTTP_E_RESPONSE;
    while (n) {
        ssize_t w = send(c->fd, s, n, 0);
        if (w <= 0)
            return w < 0 ? -errno : HTTP_E_RESPONSE;
        s += w;
        n -= (size_t)w;
    }
    return 0;
}

/* refills the buffer: >0 bytes, 0 at end of stream, <0 error */
static ssize_t conn_fill(struct conn *c)
{
    ssize_t r = c->tls ? tls_read(c->tls, c->buf, sizeof c->buf) : recv(c->fd, c->buf, sizeof c->buf, 0);
    if (r < 0 && !c->tls)
        r = -errno;
    c->pos = 0;
    c->len = r > 0 ? (size_t)r : 0;
    return r;
}

/* one line without the CR LF; -1 at end of stream */
static int read_line(struct conn *c, char *line, size_t cap)
{
    size_t n = 0;
    for (;;) {
        if (c->pos == c->len) {
            ssize_t r = conn_fill(c);
            if (r <= 0) {
                line[n] = 0;
                return n ? 0 : (r < 0 ? (int)r : -1);
            }
        }
        char ch = c->buf[c->pos++];
        if (ch == '\n')
            break;
        if (ch != '\r' && n + 1 < cap)
            line[n++] = ch;
    }
    line[n] = 0;
    return 0;
}

struct body {
    char *p;
    size_t len, cap, max;
    bool truncated;
};

static int body_add(struct body *b, const char *s, size_t n)
{
    if (b->len + n > b->max) {
        n = b->max - b->len;
        b->truncated = true;
    }
    if (b->len + n + 1 > b->cap) {
        size_t cap = b->cap ? b->cap : 16384;
        while (cap < b->len + n + 1)
            cap *= 2;
        char *p = realloc(b->p, cap);
        if (!p)
            return -ENOMEM;
        b->p = p;
        b->cap = cap;
    }
    memcpy(b->p + b->len, s, n);
    b->len += n;
    b->p[b->len] = 0;
    return 0;
}

/* a growing string for the raw response headers */
static int str_add(char **s, size_t *len, size_t *cap, const char *a, size_t n)
{
    if (*len + n + 1 > *cap) {
        size_t c = *cap ? *cap * 2 : 1024;
        while (c < *len + n + 1)
            c *= 2;
        char *p = realloc(*s, c);
        if (!p)
            return -ENOMEM;
        *s = p;
        *cap = c;
    }
    memcpy(*s + *len, a, n);
    *len += n;
    (*s)[*len] = 0;
    return 0;
}

/* true when the caller's extra headers already contain "name" */
static bool has_header(const char *h, const char *name)
{
    for (const char *p = h; p && *p;) {
        if (prefix_ci(p, name))
            return true;
        p = strchr(p, '\n');
        if (p)
            p++;
    }
    return false;
}

/* hands body bytes to the caller's stream callback, or keeps them in b */
static int deliver(const struct http_request *rq, struct body *b, const char *s, size_t n, bool stream)
{
    if (!stream)
        return body_add(b, s, n);
    if (b->len + n > b->max) {
        n = b->max - b->len;
        b->truncated = true;
    }
    b->len += n;
    return n ? rq->on_data(rq->ctx, s, n) : 0;
}

/* copies up to n body bytes (or everything until the end when n == SIZE_MAX) through deliver() */
static int read_body_rq(struct conn *c, const struct http_request *rq, struct body *b, size_t n, bool stream)
{
    while (n && !b->truncated) {
        if (c->pos == c->len) {
            ssize_t r = conn_fill(c);
            if (r < 0)
                return (int)r;
            if (r == 0)
                return n == (size_t)-1 ? 0 : HTTP_E_RESPONSE;
        }
        size_t k = c->len - c->pos;
        if (k > n)
            k = n;
        int e = deliver(rq, b, c->buf + c->pos, k, stream);
        if (e)
            return e;
        c->pos += k;
        if (n != (size_t)-1)
            n -= k;
    }
    return 0;
}

static const char *const method_names[] = { "GET", "POST", "HEAD" };

/* Monis: reuse != NULL reuses that (already open) connection instead of
 * dialing a fresh one; *stale is set true when that reused connection
 * turned out to be dead (write failed, or EOF arrived before a status
 * line) so the caller can transparently retry once with a fresh one. */
static int fetch(const struct url *u, const struct http_request *rq, int method,
                 struct http_response *r, char *location, struct conn *reuse, bool *stale)
{
    struct conn c;
    int err;
    *stale = false;
    if (reuse) {
        c = *reuse;
        r->secure = u->scheme[4] == 's';
        if (r->secure)
            copy(r->security, tls_cipher(c.tls), sizeof r->security);
        else
            r->security[0] = 0;
    } else {
        err = conn_open(&c, u, r);
        if (err)
            return err;
    }
    bool def = u->port == (u->scheme[4] == 's' ? 443 : 80);
    char host[300];
    if (def)
        snprintf(host, sizeof host, "%s", u->host);
    else
        snprintf(host, sizeof host, "%s:%u", u->host, (unsigned)u->port);
    const char *extra = rq->headers ? rq->headers : "";
    size_t cap = strlen(u->path) + strlen(extra) + 600;
    char *req = malloc(cap);
    if (!req) {
        conn_close(&c);
        return -ENOMEM;
    }
    int n = snprintf(req, cap, "%s %s HTTP/1.1\r\nHost: %s\r\n", method_names[method], u->path, host);
    if (!has_header(extra, "user-agent:"))
        n += snprintf(req + n, cap - (size_t)n, "User-Agent: " USER_AGENT "\r\n");
    if (!has_header(extra, "accept:"))
        n += snprintf(req + n, cap - (size_t)n, "Accept: text/html,text/plain;q=0.9,*/*;q=0.5\r\n");
    if (!has_header(extra, "accept-language:"))
        n += snprintf(req + n, cap - (size_t)n, "Accept-Language: en-US,en;q=0.8,tr;q=0.6\r\n");
    if (method == HTTP_POST)
        n += snprintf(req + n, cap - (size_t)n, "Content-Length: %lu\r\n", (unsigned long)rq->body_len);
    n += snprintf(req + n, cap - (size_t)n, "%sAccept-Encoding: gzip\r\nConnection: %s\r\n\r\n",
                  extra, rq->keepalive ? "keep-alive" : "close");
    err = conn_write(&c, req, (size_t)n);
    free(req);
    if (!err && method == HTTP_POST && rq->body_len)
        err = conn_write(&c, rq->body, rq->body_len);
    if (err) {
        conn_close(&c);
        if (reuse)              /* a reused connection may have gone stale between requests */
            *stale = true;
        return err;
    }

    char line[4096];
    if ((err = read_line(&c, line, sizeof line)) || strncmp(line, "HTTP/1.", 7) || strlen(line) < 12) {
        bool eof = err == -1;
        /* Monis: a reused connection that the server had already closed can
         * surface here either as EOF (noticed right away) or, if the FIN/RST
         * arrived after our liveness check but the socket still had to wait
         * out a stuck read, as the 15s receive timeout (-ETIMEDOUT) or a
         * spurious -EAGAIN. Treat all three as staleness on the FIRST read of
         * a reused connection so the caller retries once on a fresh one
         * instead of failing (or blocking 15s) on a dead connection. */
        bool dead_reuse = reuse && (eof || err == -ETIMEDOUT || err == -EAGAIN);
        conn_close(&c);
        if (dead_reuse) {
            *stale = true;
            return HTTP_E_RESPONSE;
        }
        return err && err != -1 ? err : HTTP_E_RESPONSE;
    }
    r->status = atoi(line + 9);
    size_t length = (size_t)-1;
    bool chunked = false, gzip = false, conn_close_hdr = false;
    location[0] = 0;
    r->content_type[0] = 0;
    free(r->headers);
    r->headers = NULL;
    size_t hlen = 0, hcap = 0;
    for (;;) {
        if ((err = read_line(&c, line, sizeof line))) {
            conn_close(&c);
            return err == -1 ? HTTP_E_RESPONSE : err;
        }
        if (!line[0])
            break;
        char *v = strchr(line, ':');
        if (!v)
            continue;
        if (str_add(&r->headers, &hlen, &hcap, line, strlen(line)) ||
            str_add(&r->headers, &hlen, &hcap, "\r\n", 2)) {
            conn_close(&c);
            return -ENOMEM;
        }
        for (v++; *v == ' ' || *v == '\t'; v++)
            ;
        if (prefix_ci(line, "content-length:"))
            length = (size_t)strtoul(v, NULL, 10);
        else if (prefix_ci(line, "transfer-encoding:") && prefix_ci(v, "chunked"))
            chunked = true;
        else if (prefix_ci(line, "location:"))
            copy(location, v, URL_MAX);
        else if (prefix_ci(line, "content-encoding:") && prefix_ci(v, "gzip"))
            gzip = true;
        else if (prefix_ci(line, "content-type:"))
            copy(r->content_type, v, sizeof r->content_type);
        else if (prefix_ci(line, "connection:") && prefix_ci(v, "close"))
            conn_close_hdr = true;
    }
    bool redirect = (r->status == 301 || r->status == 302 || r->status == 303 ||
                     r->status == 307 || r->status == 308) && location[0];
    bool following = redirect && rq->max_redirects > 0;
    if (rq->on_headers && !following &&
        (err = rq->on_headers(rq->ctx, r->status, r->headers ? r->headers : ""))) {
        conn_close(&c);
        return err;
    }
    /* stream plain bodies straight to the caller; gzip ones are unpacked at the end */
    bool stream = rq->on_data && !gzip && !following;

    struct body b = { NULL, 0, 0, rq->max_body, false };
    if (method == HTTP_HEAD || following ||
        r->status == 204 || r->status == 304 || (r->status >= 100 && r->status < 200)) {
        err = 0;
    } else if (chunked) {
        for (err = 0; !err && !b.truncated;) {
            if ((err = read_line(&c, line, sizeof line)))
                break;
            size_t size = (size_t)strtoul(line, NULL, 16);
            if (!size) {
                while (!read_line(&c, line, sizeof line) && line[0])
                    ;                          /* trailers */
                break;
            }
            if ((err = read_body_rq(&c, rq, &b, size, stream)))
                break;
            err = read_line(&c, line, sizeof line);
        }
        if (err == -1)
            err = HTTP_E_RESPONSE;
    } else {
        err = read_body_rq(&c, rq, &b, length, stream);
    }
    /* Monis: only pool the connection back for reuse when the response was
     * read to a definite, complete end (a known Content-Length, the chunked
     * terminator, or a status/method that carries no body at all) and the
     * server didn't ask to close it. Anything else (unbounded body read to
     * EOF, a truncated read, an error) means the socket is unusable or its
     * framing is unknown, so it's closed as before.
     *
     * BUG FIX (WP-179a): `following` must NEVER make a connection reusable.
     * A followed redirect's body is deliberately left unread (see the
     * "method == HTTP_HEAD || following || ..." skip above), so the socket
     * still has those body bytes sitting in it. Pooling it back would hand
     * the next request on this origin a connection with a stranger's
     * leftover bytes at the front -- read as garbage framing. So `following`
     * only ever means "close this connection", never "it's determinate". */
    bool determinate = method == HTTP_HEAD ||
                        r->status == 204 || r->status == 304 ||
                        (r->status >= 100 && r->status < 200) ||
                        chunked || length != (size_t)-1;
    bool reusable = rq->keepalive && determinate && !conn_close_hdr &&
                     err == 0 && !b.truncated && !following;
    if (reusable)
        pool_put(u, &c);
    else
        conn_close(&c);
    if (stream) {
        r->len = b.len;
        r->truncated = b.truncated;
        return b.len ? 0 : err;                /* a cut-off stream still delivered something */
    }
    if (gzip && b.len && !b.truncated) {        /* compressed transfer: unpack it */
        uint8_t *plain;
        long n = inflate_mem((const uint8_t *)b.p, b.len, &plain, rq->max_body, INFLATE_GZIP);
        free(b.p);
        b.p = NULL;
        b.len = 0;
        if (n < 0)
            return n == IMG_E_TOOBIG ? HTTP_E_TOOBIG : HTTP_E_RESPONSE;
        b.p = (char *)plain;
        b.len = (size_t)n;
        err = 0;
    }
    if (err && !b.len) {
        free(b.p);
        return err;
    }
    if (rq->on_data && !following) {            /* gzip body for a streaming caller: hand it over whole */
        int e = b.len ? rq->on_data(rq->ctx, b.p, b.len) : 0;
        r->len = b.len;
        r->truncated = b.truncated || err;
        free(b.p);
        return e;
    }
    r->body = b.p;
    r->len = b.len;
    r->truncated = b.truncated || err;
    return 0;
}

int http_request(const struct http_request *rq, struct http_response *r)
{
    char cur[URL_MAX], location[URL_MAX];
    memset(r, 0, sizeof *r);
    copy(cur, rq->url, sizeof cur);
    int method = rq->method >= HTTP_GET && rq->method <= HTTP_HEAD ? rq->method : HTTP_GET;
    for (int hop = 0; hop <= rq->max_redirects; hop++) {
        struct url u;
        if (url_parse(cur, &u) || !strcmp(u.scheme, "about"))
            return HTTP_E_URL;
        url_format(&u, cur, sizeof cur);
        struct conn taken;
        bool have_conn = rq->keepalive && pool_take(&u, &taken);
        bool stale = false;
        int err = fetch(&u, rq, method, r, location, have_conn ? &taken : NULL, &stale);
        if (stale)      /* the pooled connection was dead; retry once, fresh */
            err = fetch(&u, rq, method, r, location, NULL, &stale);
        if (err) {
            http_free(r);
            return err;
        }
        bool redirect = (r->status == 301 || r->status == 302 || r->status == 303 ||
                         r->status == 307 || r->status == 308) && location[0];
        if (!redirect || hop == rq->max_redirects) {
            copy(r->url, cur, sizeof r->url);
            return 0;
        }
        if (r->status != 307 && r->status != 308)
            method = method == HTTP_HEAD ? HTTP_HEAD : HTTP_GET;   /* what browsers do */
        char next[URL_MAX];
        url_resolve(cur, location, next, sizeof next);
        copy(cur, next, sizeof cur);
        http_free(r);
    }
    return HTTP_E_REDIRECTS;
}

int http_get_ex(const char *url, struct http_response *r, size_t max_body, const char *accept)
{
    char hdr[300] = "";
    if (accept)
        snprintf(hdr, sizeof hdr, "Accept: %s\r\n", accept);
    struct http_request rq = { .method = HTTP_GET, .url = url, .headers = hdr,
                               .max_redirects = 5, .max_body = max_body };
    int err = http_request(&rq, r);
    if (!err && r->status >= 300 && r->status < 400 && r->status != 304 && r->status != 300) {
        /* still a redirect after five hops */
        bool loc = r->headers && (strstr(r->headers, "ocation:") != NULL);
        if (loc) {
            http_free(r);
            return HTTP_E_REDIRECTS;
        }
    }
    return err;
}

int http_get(const char *url, struct http_response *r, size_t max_body)
{
    return http_get_ex(url, r, max_body, NULL);
}

void http_free(struct http_response *r)
{
    free(r->body);
    r->body = NULL;
    r->len = 0;
    free(r->headers);
    r->headers = NULL;
}

const char *http_strerror(int err)
{
    switch (err) {
    case HTTP_E_URL: return "not a web address Monis can open";
    case HTTP_E_RESPONSE: return "the server sent an invalid response";
    case HTTP_E_REDIRECTS: return "too many redirects";
    case HTTP_E_TOOBIG: return "the page is too large";
    case -ENOENT: return "server not found";
    case -ECONNREFUSED: return "connection refused";
    case -ETIMEDOUT: return "connection timed out";
    case -EAGAIN: return "the server stopped responding";
    case -ENETUNREACH: return "no network connection";
    }
    return err <= -2000 ? tls_strerror(err) : strerror(-err);
}
