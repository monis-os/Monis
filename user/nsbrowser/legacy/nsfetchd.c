/* nsfetchd: the web browser's download helper. The browser starts a few of these at startup and
 * sends them requests over a pipe; each one fetches over HTTP/HTTPS (libc http.c) and streams the
 * reply back as frames. The protocol is described in user/nsbrowser/fetch_monis.c.
 *
 *   nsfetchd              serve requests on stdin/stdout (started by the browser)
 *   nsfetchd --get URL    fetch one URL and print the frames readably (for testing)
 */
#include <errno.h>
#include <http.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>

#define NSF_REQ_MAGIC 0x5146534eu          /* "NSFQ" */
#define NSF_CHUNK     16384
#define NSF_MAX_BODY  (64u << 20)

struct nsf_req {
    uint32_t magic, id, method, url_len, hdr_len, body_len;
};

struct nsf_frame {
    uint8_t type, pad[3];
    uint32_t id, len;
};

static int debug;                          /* --get: print instead of framing */
static uint32_t cur_id;

static int write_all(int fd, const void *buf, size_t n)
{
    const uint8_t *p = buf;
    while (n) {
        ssize_t w = write(fd, p, n);
        if (w <= 0)
            return -1;
        p += w;
        n -= (size_t)w;
    }
    return 0;
}

static int read_all(int fd, void *buf, size_t n)
{
    uint8_t *p = buf;
    while (n) {
        ssize_t r = read(fd, p, n);
        if (r <= 0)
            return -1;
        p += r;
        n -= (size_t)r;
    }
    return 0;
}

static int send_frame(char type, const void *data, size_t len)
{
    if (debug) {
        if (type == 'D')
            printf("D %lu bytes\n", (unsigned long)len);
        else if (type == 'H')
            printf("H\n%.*s", (int)len, (const char *)data);
        else if (type == 'E')
            printf("E %d %.*s\n", *(const int32_t *)data, (int)(len - 4), (const char *)data + 4);
        else
            printf("%c\n", type);
        return 0;
    }
    struct nsf_frame f = { (uint8_t)type, { 0, 0, 0 }, cur_id, (uint32_t)len };
    if (write_all(1, &f, sizeof f) || (len && write_all(1, data, len)))
        exit(1);                           /* the browser went away */
    return 0;
}

static int on_headers(void *ctx, int status, const char *raw)
{
    (void)ctx;
    size_t n = strlen(raw);
    char *buf = malloc(n + 16);
    if (!buf)
        return -ENOMEM;
    int k = snprintf(buf, 16, "%d\n", status);
    memcpy(buf + k, raw, n);
    send_frame('H', buf, (size_t)k + n);
    free(buf);
    return 0;
}

static int on_data(void *ctx, const void *buf, size_t n)
{
    (void)ctx;
    const char *p = buf;
    while (n) {
        size_t k = n > NSF_CHUNK ? NSF_CHUNK : n;
        send_frame('D', p, k);
        p += k;
        n -= k;
    }
    return 0;
}

static void send_error(int err)
{
    const char *msg = http_strerror(err);
    size_t n = strlen(msg);
    char buf[260];
    int32_t code = err;
    if (n > 250)
        n = 250;
    memcpy(buf, &code, 4);
    memcpy(buf + 4, msg, n);
    send_frame('E', buf, 4 + n);
}

static void do_request(int method, const char *url, const char *headers, const void *body, size_t body_len)
{
    struct http_request rq = {
        .method = method, .url = url, .headers = headers, .body = body, .body_len = body_len,
        .max_redirects = 0, .max_body = NSF_MAX_BODY,
        .on_headers = on_headers, .on_data = on_data,
        .keepalive = 1,          /* Monis: reuse connections across requests (see http.c) */
    };
    struct http_response r;
    int err = http_request(&rq, &r);
    http_free(&r);
    if (err)
        send_error(err);
    else
        send_frame('F', NULL, 0);
}

/* Monis (WP-179): `nsfetchd --bench N URL...` fetches the given URL list N
 * times sequentially with keepalive off, then again with it on, and prints
 * the total ms, the slowest single request's ms, and the error count for
 * each -- so the pooled-connection change in http.c can be measured instead
 * of assumed. No frames are emitted; this is a standalone timing tool. */
static uint64_t bench_ms(void)
{
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (uint64_t)ts.tv_sec * 1000 + (uint64_t)(ts.tv_nsec / 1000000);
}

static void bench_run(bool keepalive, int reps, char **urls, int nurls)
{
    uint64_t total = 0, worst = 0;
    int errors = 0;
    for (int i = 0; i < reps; i++) {
        for (int j = 0; j < nurls; j++) {
            struct http_request rq = {
                .method = HTTP_GET, .url = urls[j], .headers = "",
                .max_redirects = 5, .max_body = NSF_MAX_BODY,
                .keepalive = keepalive,
            };
            struct http_response r;
            uint64_t t0 = bench_ms();
            int err = http_request(&rq, &r);
            uint64_t dt = bench_ms() - t0;
            if (dt > worst)
                worst = dt;
            total += dt;
            if (err)
                errors++;
            http_free(&r);
        }
    }
    printf("keepalive=%d  total=%llu ms  max=%llu ms  errors=%d  (reps=%d urls=%d)\n",
           keepalive ? 1 : 0, (unsigned long long)total, (unsigned long long)worst, errors, reps, nurls);
}

int main(int argc, char **argv)
{
    if (argc == 3 && !strcmp(argv[1], "--get")) {
        debug = 1;
        do_request(HTTP_GET, argv[2], "", NULL, 0);
        return 0;
    }
    if (argc >= 4 && !strcmp(argv[1], "--bench")) {
        int reps = atoi(argv[2]);
        char **urls = argv + 3;
        int nurls = argc - 3;
        if (reps <= 0 || nurls <= 0) {
            fprintf(stderr, "usage: nsfetchd --bench N URL...\n");
            return 1;
        }
        printf("bench: %d reps over %d urls\n", reps, nurls);
        bench_run(false, reps, urls, nurls);
        bench_run(true, reps, urls, nurls);
        return 0;
    }
    for (;;) {
        struct nsf_req q;
        if (read_all(0, &q, sizeof q) || q.magic != NSF_REQ_MAGIC)
            return 0;
        if (q.url_len > 65536 || q.hdr_len > 262144 || q.body_len > (16u << 20))
            return 1;
        char *url = malloc(q.url_len + 1), *hdr = malloc(q.hdr_len + 1);
        char *body = q.body_len ? malloc(q.body_len) : NULL;
        if (!url || !hdr || (q.body_len && !body))
            return 1;
        if (read_all(0, url, q.url_len) || read_all(0, hdr, q.hdr_len) ||
            (q.body_len && read_all(0, body, q.body_len)))
            return 0;
        url[q.url_len] = 0;
        hdr[q.hdr_len] = 0;
        cur_id = q.id;
        do_request((int)q.method, url, hdr, body, q.body_len);
        free(url);
        free(hdr);
        free(body);
    }
}
