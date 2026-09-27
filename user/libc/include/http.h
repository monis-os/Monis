/* HTTP/1.1 client over TCP or TLS: GET with redirects, chunked bodies. */
#ifndef _HTTP_H
#define _HTTP_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#define URL_MAX 2048

#define HTTP_E_URL        -3000   /* not an http(s) URL we understand */
#define HTTP_E_RESPONSE   -3001   /* malformed response */
#define HTTP_E_REDIRECTS  -3002   /* too many redirects */
#define HTTP_E_TOOBIG     -3003   /* the page is larger than the limit */

struct url {
    char scheme[8];                /* "http", "https", "about" */
    char host[256];
    uint16_t port;
    char path[URL_MAX];            /* path + query, always starts with '/' (except about:) */
};

int url_parse(const char *s, struct url *u);                        /* 0 or HTTP_E_URL */
void url_format(const struct url *u, char *out, size_t n);
/* Resolves a link relative to the page it appears on (RFC 3986, simplified). */
void url_resolve(const char *base, const char *ref, char *out, size_t n);

struct http_response {
    int status;                    /* 200, 404, ... */
    char url[URL_MAX];             /* final URL after redirects */
    char content_type[96];
    char *body;                    /* malloc'd and NUL-terminated (may be NULL when empty) */
    size_t len;
    bool truncated;                /* body was longer than max_body */
    bool secure;                   /* fetched over TLS */
    char security[48];             /* e.g. "TLS 1.3, AES-128-GCM" */
    char *headers;                 /* malloc'd raw response header lines, "Name: value\r\n" each */
};

#define HTTP_GET  0
#define HTTP_POST 1
#define HTTP_HEAD 2

struct http_request {
    int method;                    /* HTTP_GET / HTTP_POST / HTTP_HEAD */
    const char *url;
    const char *headers;           /* extra request lines "Name: value\r\n" (Cookie, Referer, Accept, Content-Type) */
    const void *body;              /* POST data */
    size_t body_len;
    int max_redirects;             /* 0: hand 3xx responses back as they are */
    size_t max_body;
    /* Monis: opt in to persistent connections. Sends "Connection: keep-alive"
     * instead of "close" and, when the response is fully read with a known
     * length (Content-Length or a chunked terminator) and the server didn't
     * send "Connection: close", keeps the socket open in a small per-process
     * pool (up to 2 idle connections, keyed by scheme+host+port) for the
     * next request to the same origin instead of reconnecting + re-handshaking
     * TLS every time. http_get/http_get_ex leave this false (unchanged
     * behaviour); nsfetchd sets it for the requests it serves. */
    bool keepalive;
    /* optional streaming: on_headers once, then on_data as the body arrives (gzip bodies arrive in one
     * piece at the end); r->body stays NULL. A nonzero return aborts the request with that value. */
    int (*on_headers)(void *ctx, int status, const char *raw_headers);
    int (*on_data)(void *ctx, const void *buf, size_t n);
    void *ctx;
};

/* One request, following up to max_redirects redirects. 0 or a negative error. */
int http_request(const struct http_request *rq, struct http_response *r);

/* GET url, following up to 5 redirects. 0 or a negative error (errno, TLS_E_*, HTTP_E_*). */
int http_get(const char *url, struct http_response *r, size_t max_body);
/* The same with a custom Accept header (NULL = the default for web pages). */
int http_get_ex(const char *url, struct http_response *r, size_t max_body, const char *accept);
void http_free(struct http_response *r);
const char *http_strerror(int err);

#endif
