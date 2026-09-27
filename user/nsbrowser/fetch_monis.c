/* The http:// and https:// fetcher of the Monis NetSurf frontend.
 *
 * Monis's fork() copies the whole address space, so the browser never forks per request. Instead
 * it starts NFETCH copies of /bin/nsfetchd at startup (while it is still small) and keeps them for
 * the whole session. Each helper handles one request at a time with the libc HTTP/TLS client and
 * streams the reply back through a pipe:
 *
 *   request  browser -> helper   struct nsf_req, then url, extra header lines, POST body
 *   frames   helper -> browser   struct nsf_frame, then len bytes:
 *            'H' "status\n" + raw header lines "Name: value\r\n"
 *            'D' body bytes (de-chunked, gunzipped)
 *            'F' finished            'E' int32 error code + message
 *
 * The helpers do not follow redirects: NetSurf does (llcache), so cookies and the history see
 * every hop. The browser only reads a helper's pipe when ioctl(FIONREAD) says there is data, so
 * polling never blocks. Certificates are not verified (Monis's TLS client does not yet).
 */
#include <errno.h>
#include <signal.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <sys/wait.h>
#include <monis.h>
#include <unistd.h>

#include <libwapcaplet/libwapcaplet.h>

#include "utils/nsurl.h"
#include "utils/nsoption.h"
#include "utils/messages.h"
#include "utils/useragent.h"
#include "content/fetch.h"
#include "content/fetchers.h"
#include "content/urldb.h"

#include "fetch_monis.h"

#define NFETCH         4
#define NSF_REQ_MAGIC  0x5146534eu                 /* "NSFQ" */
#define FRAME_HDR      12

struct nsf_req {
    uint32_t magic, id, method, url_len, hdr_len, body_len;
};

struct mfetch {
    struct fetch *handle;
    nsurl *url;
    bool only_2xx;
    int method;                    /* 0 GET, 1 POST */
    char *headers;                 /* extra request header lines, built in setup/start */
    char *body;
    size_t body_len;
    int helper;                    /* index into helpers[], -1 before start */
    uint32_t id;
    bool aborted;                  /* NetSurf lost interest: discard the rest, no callbacks */
    bool stopped;                  /* we already sent the final message (redirect, 304, error) */
};

struct helper {
    int pid, wfd, rfd;
    struct mfetch *cur;
    uint8_t *buf;
    size_t len, cap;
};

static struct helper helpers[NFETCH];
static int nhelpers;
static uint32_t next_id = 1;

/* ---- helper processes ---- */

static bool spawn(struct helper *h)
{
    int req[2], rep[2];
    if (pipe(req) < 0)
        return false;
    if (pipe(rep) < 0) {
        close(req[0]);
        close(req[1]);
        return false;
    }
    int pid = fork();
    if (pid < 0) {
        close(req[0]); close(req[1]); close(rep[0]); close(rep[1]);
        return false;
    }
    if (pid == 0) {
        dup2(req[0], 0);
        dup2(rep[1], 1);
        close(req[0]); close(req[1]); close(rep[0]); close(rep[1]);
        char *argv[] = { "nsfetchd", NULL };
        execv("/bin/nsfetchd", argv);
        _exit(127);
    }
    close(req[0]);
    close(rep[1]);
    h->pid = pid;
    h->wfd = req[1];
    h->rfd = rep[0];
    h->cur = NULL;
    h->len = 0;
    return true;
}

void monis_fetch_spawn_helpers(void)
{
    for (nhelpers = 0; nhelpers < NFETCH; nhelpers++)
        if (!spawn(&helpers[nhelpers]))
            break;
}

static void helper_restart(struct helper *h)
{
    close(h->wfd);
    close(h->rfd);
    kill(h->pid, SIGKILL);
    int st;
    waitpid(h->pid, &st, 0);
    if (!spawn(h))
        h->pid = -1;
}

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

/* ---- fetcher operations ---- */

static bool fm_initialise(lwc_string *scheme)
{
    (void)scheme;
    return nhelpers > 0;
}

static void fm_finalise(lwc_string *scheme)
{
    (void)scheme;
}

static bool fm_acceptable(const nsurl *url)
{
    (void)url;
    return true;
}

static int add_line(char **s, size_t *len, const char *line)
{
    size_t n = strlen(line);
    char *p = realloc(*s, *len + n + 3);
    if (!p)
        return -1;
    memcpy(p + *len, line, n);
    memcpy(p + *len + n, "\r\n", 3);
    *s = p;
    *len += n + 2;
    return 0;
}

/* multipart/form-data body for forms with enctype=multipart (files are sent empty) */
static char *multipart_encode(const struct fetch_multipart_data *d, size_t *out_len, char *boundary, size_t bsz)
{
    snprintf(boundary, bsz, "----MonisFormBoundary%08x%08x", (unsigned)rand(), (unsigned)next_id);
    size_t cap = 256, len = 0;
    for (const struct fetch_multipart_data *p = d; p; p = p->next)
        cap += strlen(p->name) + strlen(p->value) + 256;
    char *b = malloc(cap);
    if (!b)
        return NULL;
    for (const struct fetch_multipart_data *p = d; p; p = p->next) {
        if (p->file)
            len += (size_t)snprintf(b + len, cap - len,
                                    "--%s\r\nContent-Disposition: form-data; name=\"%s\"; filename=\"%s\"\r\n"
                                    "Content-Type: application/octet-stream\r\n\r\n\r\n",
                                    boundary, p->name, p->value);
        else
            len += (size_t)snprintf(b + len, cap - len,
                                    "--%s\r\nContent-Disposition: form-data; name=\"%s\"\r\n\r\n%s\r\n",
                                    boundary, p->name, p->value);
    }
    len += (size_t)snprintf(b + len, cap - len, "--%s--\r\n", boundary);
    *out_len = len;
    return b;
}

static void *fm_setup(struct fetch *parent, nsurl *url, bool only_2xx, bool downgrade_tls,
                      const char *post_urlenc, const struct fetch_multipart_data *post_multipart,
                      const char **headers)
{
    (void)downgrade_tls;
    struct mfetch *f = calloc(1, sizeof *f);
    if (!f)
        return NULL;
    f->handle = parent;
    f->url = nsurl_ref(url);
    f->only_2xx = only_2xx;
    f->helper = -1;
    size_t hl = 0;
    char line[512];
    bool ok = true;

    snprintf(line, sizeof line, "User-Agent: %s", user_agent_string());
    ok &= !add_line(&f->headers, &hl, line);
    const char *lang = nsoption_charp(accept_language);
    snprintf(line, sizeof line, "Accept-Language: %s, *;q=0.1", lang && lang[0] ? lang : "en-US,en;q=0.8,tr;q=0.6");
    ok &= !add_line(&f->headers, &hl, line);
    if (nsoption_bool(do_not_track))
        ok &= !add_line(&f->headers, &hl, "DNT: 1");
    for (int i = 0; headers && headers[i]; i++)
        ok &= !add_line(&f->headers, &hl, headers[i]);

    if (post_urlenc) {
        f->method = 1;
        f->body = strdup(post_urlenc);
        f->body_len = f->body ? strlen(f->body) : 0;
        ok &= f->body != NULL;
        ok &= !add_line(&f->headers, &hl, "Content-Type: application/x-www-form-urlencoded");
    } else if (post_multipart) {
        char boundary[64];
        f->method = 1;
        f->body = multipart_encode(post_multipart, &f->body_len, boundary, sizeof boundary);
        ok &= f->body != NULL;
        snprintf(line, sizeof line, "Content-Type: multipart/form-data; boundary=%s", boundary);
        ok &= !add_line(&f->headers, &hl, line);
    }
    if (!ok) {
        nsurl_unref(f->url);
        free(f->headers);
        free(f->body);
        free(f);
        return NULL;
    }
    return f;
}

static bool fm_start(void *vf)
{
    struct mfetch *f = vf;
    int hi = -1;
    for (int i = 0; i < nhelpers; i++)
        if (helpers[i].pid > 0 && !helpers[i].cur) {
            hi = i;
            break;
        }
    if (hi < 0)
        return false;                      /* fetch.c keeps it queued and retries */

    /* headers that need the fetch handle, known only now. (3.11: llcache
     * itself now builds the Referer header and passes it in fm_setup's
     * `headers` array -- already appended to f->headers there -- so there
     * is no separate fetch_get_referer_to_send() to call; that accessor
     * was removed from content/fetch.h in 3.11.) */
    size_t hl = f->headers ? strlen(f->headers) : 0;
    char *cookie = urldb_get_cookie(f->url, true);
    if (cookie) {
        size_t n = strlen(cookie) + 16;
        char *c = malloc(n);
        if (c) {
            snprintf(c, n, "Cookie: %s", cookie);
            add_line(&f->headers, &hl, c);
            free(c);
        }
        free(cookie);
    }

    struct helper *h = &helpers[hi];
    const char *u = nsurl_access(f->url);
    struct nsf_req q = { NSF_REQ_MAGIC, next_id++, (uint32_t)f->method, (uint32_t)strlen(u),
                         (uint32_t)hl, (uint32_t)f->body_len };
    f->id = q.id;
    if (write_all(h->wfd, &q, sizeof q) || write_all(h->wfd, u, q.url_len) ||
        (hl && write_all(h->wfd, f->headers, hl)) ||
        (f->body_len && write_all(h->wfd, f->body, f->body_len))) {
        helper_restart(h);
        return false;
    }
    h->cur = f;
    f->helper = hi;
    return true;
}

static void fm_abort(void *vf)
{
    struct mfetch *f = vf;
    if (f->helper >= 0) {
        f->aborted = true;                 /* the helper's frames are discarded as they come */
        return;
    }
    fetch_remove_from_queues(f->handle);
    fetch_free(f->handle);
}

static void fm_free(void *vf)
{
    struct mfetch *f = vf;
    nsurl_unref(f->url);
    free(f->headers);
    free(f->body);
    free(f);
}

static void send_msg(struct mfetch *f, fetch_msg *msg)
{
    if (!f->aborted && !f->stopped)
        fetch_send_callback(msg, f->handle);
}

/* the 'H' frame: status line + headers, then what curl.c's process_headers does */
static void got_headers(struct mfetch *f, const char *p, size_t n)
{
    long code = strtol(p, NULL, 10);
    fetch_set_http_code(f->handle, code);
    const char *end = p + n, *line = memchr(p, '\n', n);
    line = line ? line + 1 : end;
    char *location = NULL;
    fetch_msg msg;
    while (line < end && !f->aborted) {
        const char *e = memchr(line, '\n', (size_t)(end - line));
        size_t len = e ? (size_t)(e - line) + 1 : (size_t)(end - line);
        msg.type = FETCH_HEADER;
        msg.data.header_or_data.buf = (const uint8_t *)line;
        msg.data.header_or_data.len = len;
        send_msg(f, &msg);

        size_t vl = len;
        while (vl && (line[vl - 1] == '\r' || line[vl - 1] == '\n'))
            vl--;
        if (vl > 9 && !strncasecmp(line, "Location:", 9)) {
            size_t i = 9;
            while (i < vl && (line[i] == ' ' || line[i] == '\t'))
                i++;
            free(location);
            location = strndup(line + i, vl - i);
        } else if (vl > 11 && !strncasecmp(line, "Set-Cookie:", 11) && !f->aborted) {
            size_t i = 11;
            while (i < vl && (line[i] == ' ' || line[i] == '\t'))
                i++;
            char *v = strndup(line + i, vl - i);
            if (v) {
                fetch_set_cookie(f->handle, v);
                free(v);
            }
        }
        line += len;
    }

    if (code == 304 && f->method == 0) {
        msg.type = FETCH_NOTMODIFIED;
        send_msg(f, &msg);
        f->stopped = true;
    } else if (code >= 300 && code < 400 && location) {
        msg.type = FETCH_REDIRECT;
        msg.data.redirect = location;
        send_msg(f, &msg);
        f->stopped = true;
    } else if (f->only_2xx && (code < 200 || code > 299)) {
        msg.type = FETCH_ERROR;
        msg.data.error = messages_get("Not2xx");
        send_msg(f, &msg);
        f->stopped = true;
    }
    free(location);
}

/* 'F' or 'E': the helper is free again; tell NetSurf and release the fetch */
static void finish(struct helper *h, struct mfetch *f, const char *error)
{
    h->cur = NULL;
    fetch_remove_from_queues(f->handle);
    fetch_msg msg;
    if (error) {
        msg.type = FETCH_ERROR;
        msg.data.error = error;
    } else {
        msg.type = FETCH_FINISHED;
    }
    send_msg(f, &msg);
    fetch_free(f->handle);                 /* calls fm_free */
}

static void handle_frame(struct helper *h, uint8_t type, uint32_t id, const uint8_t *p, uint32_t len)
{
    struct mfetch *f = h->cur;
    if (!f || f->id != id)
        return;                            /* stale frame */
    fetch_msg msg;
    char err[260];
    switch (type) {
    case 'H':
        got_headers(f, (const char *)p, len);
        break;
    case 'D':
        msg.type = FETCH_DATA;
        msg.data.header_or_data.buf = p;
        msg.data.header_or_data.len = len;
        send_msg(f, &msg);
        break;
    case 'F':
        finish(h, f, NULL);
        break;
    case 'E':
        if (len >= 4) {
            size_t n = len - 4 < sizeof err - 1 ? len - 4 : sizeof err - 1;
            memcpy(err, p + 4, n);
            err[n] = 0;
        } else {
            strcpy(err, "download failed");
        }
        finish(h, f, err);
        break;
    }
}

static void pump(struct helper *h)
{
    for (int rounds = 0; rounds < 16 && h->pid > 0; rounds++) {
        int avail = 0;
        if (ioctl(h->rfd, FIONREAD, (unsigned long)&avail) < 0 || avail <= 0)
            return;
        if (h->len + (size_t)avail > h->cap) {
            size_t cap = h->cap ? h->cap : 65536;
            while (cap < h->len + (size_t)avail)
                cap *= 2;
            uint8_t *b = realloc(h->buf, cap);
            if (!b)
                return;
            h->buf = b;
            h->cap = cap;
        }
        ssize_t r = read(h->rfd, h->buf + h->len, (size_t)avail);
        if (r <= 0) {                      /* helper died: fail its fetch, start a new one */
            struct mfetch *f = h->cur;
            h->len = 0;
            if (f)
                finish(h, f, "the download helper stopped");
            helper_restart(h);
            return;
        }
        h->len += (size_t)r;
        size_t off = 0;
        while (h->len - off >= FRAME_HDR) {
            uint8_t *fr = h->buf + off;
            uint32_t id, len;
            memcpy(&id, fr + 4, 4);
            memcpy(&len, fr + 8, 4);
            if (h->len - off < FRAME_HDR + (size_t)len)
                break;
            handle_frame(h, fr[0], id, fr + FRAME_HDR, len);
            off += FRAME_HDR + len;
        }
        memmove(h->buf, h->buf + off, h->len - off);
        h->len -= off;
    }
}

static void fm_poll(lwc_string *scheme)
{
    (void)scheme;
    for (int i = 0; i < nhelpers; i++)
        if (helpers[i].cur)
            pump(&helpers[i]);
}

static int fm_fdset(lwc_string *scheme, fd_set *r, fd_set *w, fd_set *e)
{
    (void)scheme; (void)r; (void)w; (void)e;
    return -1;
}

static const struct fetcher_operation_table monis_fetcher_ops = {
    .initialise = fm_initialise,
    .acceptable = fm_acceptable,
    .setup = fm_setup,
    .start = fm_start,
    .abort = fm_abort,
    .free = fm_free,
    .poll = fm_poll,
    .fdset = fm_fdset,
    .finalise = fm_finalise,
};

nserror monis_fetch_register(void)
{
    const char *schemes[] = { "http", "https" };
    for (size_t i = 0; i < 2; i++) {
        lwc_string *s;
        if (lwc_intern_string(schemes[i], strlen(schemes[i]), &s) != lwc_error_ok)
            return NSERROR_NOMEM;
        nserror err = fetcher_add(s, &monis_fetcher_ops);
        if (err != NSERROR_OK)
            return err;
    }
    return NSERROR_OK;
}

/* true while any helper is busy: the main loop then polls more often */
bool monis_fetch_busy(void)
{
    for (int i = 0; i < nhelpers; i++)
        if (helpers[i].cur)
            return true;
    return false;
}
