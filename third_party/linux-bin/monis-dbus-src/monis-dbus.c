/* monis-dbus: the Monis desktop session bus.
 *
 * A small D-Bus message bus for Linux programs running on Monis (Qt, GTK, Firefox ...), written for
 * Monis from the D-Bus specification (authentication, message format, the org.freedesktop.DBus bus
 * interface, the Desktop Notifications spec). One static program, no libdbus, no configuration files.
 *
 *   - listens on $XDG_RUNTIME_DIR/bus (default /tmp/xdg/bus); programs find it through
 *     DBUS_SESSION_BUS_ADDRESS=unix:path=/tmp/xdg/bus (set by /linux/usr/lib/monis/session-env)
 *   - authentication: EXTERNAL and ANONYMOUS, both accepted (Monis has a single user)
 *   - routes method calls, returns, errors and signals between connections, by unique name (:1.N) or by
 *     a well-known name a connection owns (RequestName)
 *   - built in: org.freedesktop.DBus (the bus itself) and org.freedesktop.Notifications (shown as Monis
 *     toasts through /bin/notify)
 *   - not in v1: unix fd passing (NEGOTIATE_UNIX_FD is refused, so clients never send fds), service
 *     activation, match-rule filtering (signals go to every other connection; clients drop what they did
 *     not ask for), policy, big-endian peers
 *
 * Calling a name nobody owns returns org.freedesktop.DBus.Error.ServiceUnknown at once, so a program that
 * probes for a desktop service (portals, NetworkManager ...) never waits on a timeout. */
#define _GNU_SOURCE
#include <errno.h>
#include <fcntl.h>
#include <poll.h>
#include <signal.h>
#include <stdarg.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/types.h>
#include <sys/un.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>

#define MAXC        64
#define MAXNAMES    8
#define MAX_MSG     (2u * 1024 * 1024)
#define MAX_FIELDS  (64u * 1024)
#define GUID        "6d6f6e6973627573" "0000000000000001"
#define BUILTIN_ID  1                       /* :1.1 is the built-in services; clients start at :1.2 */
#define NOTIFY_NAME "org.freedesktop.Notifications"
#define BUS_NAME    "org.freedesktop.DBus"

enum { T_CALL = 1, T_RETURN = 2, T_ERROR = 3, T_SIGNAL = 4 };
enum { F_PATH = 1, F_IFACE, F_MEMBER, F_ERRNAME, F_REPLYSER, F_DEST, F_SENDER, F_SIG, F_FDS };

struct client {
    int fd, id, pid;
    int ready;                              /* 0 = authenticating, 1 = BEGIN seen, messages flow */
    int hello;                              /* Hello done */
    int got_nul;
    int await_data;                         /* sent "DATA", waiting for the client's EXTERNAL identity */
    uint8_t *buf;
    size_t len, cap;
    char names[MAXNAMES][96];
    int nnames;
};

struct msg {
    uint8_t type, flags;
    uint32_t serial, body_len, reply_serial;
    int has_reply;
    char path[256], iface[128], member[128], errname[128], dest[128], sender[128], sig[64];
    const uint8_t *body;
};

static struct client *cl[MAXC];
static int lfd = -1;
static int next_id = BUILTIN_ID + 1;
static uint32_t bus_serial = 1;
static uint32_t notif_id = 1;
static const char *notify_bin = "/bin/notify";
static FILE *logf;
static int log_budget = 400;

/* ------------------------------------------------------------------ logging */
static void lg(const char *fmt, ...)
{
    if (log_budget <= 0)
        return;
    log_budget--;
    char line[300];
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(line, sizeof line, fmt, ap);
    va_end(ap);
    if (logf) {
        fprintf(logf, "%s\n", line);
        fflush(logf);
    }
    if (log_budget > 360)                            /* the first events also go to the console / serial log */
        fprintf(stderr, "monis-dbus: %s\n", line);
}

/* ------------------------------------------------------------------ write buffer */
struct wb {
    uint8_t *p;
    size_t n, cap;
};

static void wb_need(struct wb *w, size_t add)
{
    if (w->n + add <= w->cap)
        return;
    size_t nc = w->cap ? w->cap * 2 : 256;
    while (nc < w->n + add)
        nc *= 2;
    w->p = realloc(w->p, nc);
    if (!w->p)
        _exit(1);
    w->cap = nc;
}
static void wb_put(struct wb *w, const void *d, size_t n)
{
    wb_need(w, n);
    memcpy(w->p + w->n, d, n);
    w->n += n;
}
static void wb_align(struct wb *w, size_t a)
{
    while (w->n % a) {
        wb_need(w, 1);
        w->p[w->n++] = 0;
    }
}
static void wb_byte(struct wb *w, uint8_t b) { wb_put(w, &b, 1); }
static void wb_u32(struct wb *w, uint32_t v)
{
    wb_align(w, 4);
    wb_put(w, &v, 4);
}
static void wb_str(struct wb *w, const char *s)          /* 's' / 'o' */
{
    uint32_t l = (uint32_t)strlen(s);
    wb_u32(w, l);
    wb_put(w, s, l + 1);
}
static void wb_sig(struct wb *w, const char *s)          /* 'g' */
{
    wb_byte(w, (uint8_t)strlen(s));
    wb_put(w, s, strlen(s) + 1);
}

/* header fields to write */
struct fields {
    const char *path, *iface, *member, *errname, *dest, *sender, *sig;
    int has_reply;
    uint32_t reply_serial;
};

static void field_str(struct wb *w, int code, char vt, const char *s)
{
    wb_align(w, 8);
    wb_byte(w, (uint8_t)code);
    char sg[2] = { vt, 0 };
    wb_sig(w, sg);
    wb_str(w, s);
}

/* a complete message: fixed header, fields, padding, body */
static struct wb build(int type, int flags, uint32_t serial, const struct fields *f, const uint8_t *body,
                       size_t blen)
{
    struct wb w = { 0 };
    wb_byte(&w, 'l');
    wb_byte(&w, (uint8_t)type);
    wb_byte(&w, (uint8_t)flags);
    wb_byte(&w, 1);
    uint32_t bl = (uint32_t)blen;
    wb_put(&w, &bl, 4);
    wb_put(&w, &serial, 4);
    wb_u32(&w, 0);                                   /* fields length, patched below */
    size_t start = w.n;
    if (f->path)
        field_str(&w, F_PATH, 'o', f->path);
    if (f->iface)
        field_str(&w, F_IFACE, 's', f->iface);
    if (f->member)
        field_str(&w, F_MEMBER, 's', f->member);
    if (f->errname)
        field_str(&w, F_ERRNAME, 's', f->errname);
    if (f->has_reply) {
        wb_align(&w, 8);
        wb_byte(&w, F_REPLYSER);
        wb_sig(&w, "u");
        wb_u32(&w, f->reply_serial);
    }
    if (f->dest)
        field_str(&w, F_DEST, 's', f->dest);
    if (f->sender)
        field_str(&w, F_SENDER, 's', f->sender);
    if (f->sig && *f->sig) {
        wb_align(&w, 8);
        wb_byte(&w, F_SIG);
        wb_sig(&w, "g");
        wb_sig(&w, f->sig);
    }
    uint32_t fl = (uint32_t)(w.n - start);
    memcpy(w.p + 12, &fl, 4);
    wb_align(&w, 8);
    if (blen)
        wb_put(&w, body, blen);
    return w;
}

/* ------------------------------------------------------------------ sending */
static int send_all(struct client *c, const uint8_t *p, size_t n)
{
    size_t off = 0;
    int stalls = 0;
    while (off < n) {
        ssize_t r = send(c->fd, p + off, n - off, MSG_NOSIGNAL);
        if (r > 0) {
            off += (size_t)r;
            stalls = 0;
            continue;
        }
        if (r < 0 && (errno == EAGAIN || errno == EWOULDBLOCK) && stalls < 20) {
            struct pollfd pf = { c->fd, POLLOUT, 0 };
            poll(&pf, 1, 100);
            stalls++;
            continue;
        }
        return -1;
    }
    return 0;
}

static void drop_client(struct client *c);

static void deliver(struct client *to, int type, int flags, uint32_t serial, const struct fields *f,
                    const uint8_t *body, size_t blen)
{
    struct wb w = build(type, flags, serial, f, body, blen);
    int bad = send_all(to, w.p, w.n);
    free(w.p);
    if (bad)
        drop_client(to);                             /* reaped by the main loop */
}

static void uname_of(struct client *c, char *buf, size_t cap)
{
    snprintf(buf, cap, ":1.%d", c->id);
}

/* a reply / error / signal from the bus itself or from the built-in services */
static void reply(struct client *to, const struct msg *call, const char *sender, const char *sig,
                  const uint8_t *body, size_t blen)
{
    if (call->flags & 1)                             /* NO_REPLY_EXPECTED */
        return;
    char un[32];
    uname_of(to, un, sizeof un);
    struct fields f = { .dest = un, .sender = sender, .sig = sig, .has_reply = 1, .reply_serial = call->serial };
    deliver(to, T_RETURN, 1, bus_serial++, &f, body, blen);
}

static void reply_error(struct client *to, const struct msg *call, const char *sender, const char *name,
                        const char *text)
{
    if (call->flags & 1)
        return;
    char un[32];
    uname_of(to, un, sizeof un);
    struct wb b = { 0 };
    wb_str(&b, text);
    struct fields f = { .errname = name, .dest = un, .sender = sender, .sig = "s", .has_reply = 1,
                        .reply_serial = call->serial };
    deliver(to, T_ERROR, 1, bus_serial++, &f, b.p, b.n);
    free(b.p);
}

static void signal_to(struct client *to, const char *path, const char *iface, const char *member,
                      const char *sig, const uint8_t *body, size_t blen)
{
    char un[32];
    uname_of(to, un, sizeof un);
    struct fields f = { .path = path, .iface = iface, .member = member, .dest = un, .sender = BUS_NAME, .sig = sig };
    deliver(to, T_SIGNAL, 1, bus_serial++, &f, body, blen);
}

/* ------------------------------------------------------------------ name table */
static struct client *by_id(int id)
{
    for (int i = 0; i < MAXC; i++)
        if (cl[i] && cl[i]->hello && cl[i]->id == id && cl[i]->fd >= 0)
            return cl[i];
    return NULL;
}

static struct client *owner_of(const char *name)
{
    if (name[0] == ':') {
        int a = 0, b = 0;
        if (sscanf(name, ":%d.%d", &a, &b) == 2 && a == 1)
            return by_id(b);
        return NULL;
    }
    for (int i = 0; i < MAXC; i++)
        if (cl[i] && cl[i]->hello)
            for (int k = 0; k < cl[i]->nnames; k++)
                if (!strcmp(cl[i]->names[k], name))
                    return cl[i];
    return NULL;
}

static int is_builtin_name(const char *name)
{
    return !strcmp(name, BUS_NAME) || !strcmp(name, NOTIFY_NAME) || !strcmp(name, ":1.1");
}

/* ------------------------------------------------------------------ body readers */
static int rd_u32(const uint8_t *b, size_t n, size_t *pos, uint32_t *v)
{
    *pos = (*pos + 3) & ~(size_t)3;
    if (*pos + 4 > n)
        return -1;
    memcpy(v, b + *pos, 4);
    *pos += 4;
    return 0;
}
static int rd_str(const uint8_t *b, size_t n, size_t *pos, char *out, size_t cap)
{
    uint32_t l;
    if (rd_u32(b, n, pos, &l) || *pos + (size_t)l + 1 > n)
        return -1;
    size_t c = l < cap - 1 ? l : cap - 1;
    memcpy(out, b + *pos, c);
    out[c] = 0;
    *pos += (size_t)l + 1;
    return 0;
}

/* ------------------------------------------------------------------ org.freedesktop.Notifications */
static void spawn_notify(const char *title, const char *body)
{
    static time_t sec;
    static int n_in_sec;
    time_t now = time(NULL);
    if (now != sec) {
        sec = now;
        n_in_sec = 0;
    }
    if (++n_in_sec > 6)
        return;                                      /* a flood of notifications is dropped, not queued */
    pid_t p = fork();
    if (p == 0) {
        execl(notify_bin, "notify", title, body, (char *)NULL);
        _exit(127);
    }
}

static void notifications_call(struct client *from, const struct msg *m)
{
    const char *S = ":1.1";
    if (!strcmp(m->iface, "org.freedesktop.Notifications")) {
        if (!strcmp(m->member, "GetCapabilities")) {
            struct wb b = { 0 };
            wb_u32(&b, 0);
            size_t st = b.n;
            wb_str(&b, "body");
            uint32_t al = (uint32_t)(b.n - st);
            memcpy(b.p, &al, 4);
            reply(from, m, S, "as", b.p, b.n);
            free(b.p);
            return;
        }
        if (!strcmp(m->member, "GetServerInformation")) {
            struct wb b = { 0 };
            wb_str(&b, "Monis");
            wb_str(&b, "Monis");
            wb_str(&b, "1.0");
            wb_str(&b, "1.2");
            reply(from, m, S, "ssss", b.p, b.n);
            free(b.p);
            return;
        }
        if (!strcmp(m->member, "Notify")) {
            char app[128] = "", icon[64] = "", summary[256] = "", text[512] = "";
            uint32_t repl = 0;
            size_t pos = 0;
            if (rd_str(m->body, m->body_len, &pos, app, sizeof app) ||
                rd_u32(m->body, m->body_len, &pos, &repl) ||
                rd_str(m->body, m->body_len, &pos, icon, sizeof icon) ||
                rd_str(m->body, m->body_len, &pos, summary, sizeof summary) ||
                rd_str(m->body, m->body_len, &pos, text, sizeof text)) {
                reply_error(from, m, S, "org.freedesktop.DBus.Error.InvalidArgs", "bad Notify arguments");
                return;
            }
            uint32_t id = repl ? repl : notif_id++;
            spawn_notify(summary[0] ? summary : (app[0] ? app : "Notification"), text);
            lg("notify from '%s': %s", app, summary);
            struct wb b = { 0 };
            wb_u32(&b, id);
            reply(from, m, S, "u", b.p, b.n);
            free(b.p);
            return;
        }
        if (!strcmp(m->member, "CloseNotification")) {
            reply(from, m, S, "", NULL, 0);
            return;
        }
    }
    if (!strcmp(m->iface, "org.freedesktop.DBus.Introspectable") && !strcmp(m->member, "Introspect")) {
        struct wb b = { 0 };
        wb_str(&b, "<node><interface name=\"org.freedesktop.Notifications\"/></node>");
        reply(from, m, S, "s", b.p, b.n);
        free(b.p);
        return;
    }
    if (!strcmp(m->iface, "org.freedesktop.DBus.Properties") && !strcmp(m->member, "GetAll")) {
        uint8_t z[8] = { 0 };
        reply(from, m, S, "a{sv}", z, 8);
        return;
    }
    if (!strcmp(m->iface, "org.freedesktop.DBus.Peer")) {
        if (!strcmp(m->member, "Ping")) {
            reply(from, m, S, "", NULL, 0);
            return;
        }
        if (!strcmp(m->member, "GetMachineId")) {
            struct wb b = { 0 };
            wb_str(&b, GUID);
            reply(from, m, S, "s", b.p, b.n);
            free(b.p);
            return;
        }
    }
    reply_error(from, m, S, "org.freedesktop.DBus.Error.UnknownMethod", "no such method");
}

/* ------------------------------------------------------------------ org.freedesktop.DBus */
static void list_names(struct wb *b)
{
    wb_u32(b, 0);
    size_t st = b->n;
    wb_str(b, BUS_NAME);
    wb_str(b, NOTIFY_NAME);
    wb_str(b, ":1.1");
    for (int i = 0; i < MAXC; i++) {
        if (!cl[i] || !cl[i]->hello)
            continue;
        char un[32];
        uname_of(cl[i], un, sizeof un);
        wb_str(b, un);
        for (int k = 0; k < cl[i]->nnames; k++)
            wb_str(b, cl[i]->names[k]);
    }
    uint32_t al = (uint32_t)(b->n - st);
    memcpy(b->p, &al, 4);
}

static void bus_call(struct client *from, const struct msg *m)
{
    const char *S = BUS_NAME;
    const char *mb = m->member;
    struct wb b = { 0 };
    char name[128];
    size_t pos = 0;

    if (!strcmp(m->iface, "org.freedesktop.DBus.Peer") || !strcmp(mb, "Ping")) {
        if (!strcmp(mb, "GetMachineId")) {
            wb_str(&b, GUID);
            reply(from, m, S, "s", b.p, b.n);
        } else {
            reply(from, m, S, "", NULL, 0);
        }
    } else if (!strcmp(mb, "Hello")) {
        if (from->hello) {
            reply_error(from, m, S, "org.freedesktop.DBus.Error.Failed", "already called Hello");
        } else {
            from->hello = 1;
            from->id = next_id++;
            char un[32];
            uname_of(from, un, sizeof un);
            wb_str(&b, un);
            reply(from, m, S, "s", b.p, b.n);
            signal_to(from, "/org/freedesktop/DBus", BUS_NAME, "NameAcquired", "s", b.p, b.n);
            lg("client %s connected (pid %d)", un, from->pid);
        }
    } else if (!strcmp(mb, "RequestName")) {
        uint32_t flags = 0;
        if (rd_str(m->body, m->body_len, &pos, name, sizeof name) || rd_u32(m->body, m->body_len, &pos, &flags)) {
            reply_error(from, m, S, "org.freedesktop.DBus.Error.InvalidArgs", "bad arguments");
        } else {
            struct client *o = owner_of(name);
            uint32_t res = 1;                        /* PRIMARY_OWNER */
            if (name[0] == ':' || !strcmp(name, BUS_NAME)) {
                reply_error(from, m, S, "org.freedesktop.DBus.Error.InvalidArgs", "reserved name");
                free(b.p);
                return;
            }
            if (o && o != from)
                res = 3;                             /* EXISTS */
            else if (o == from)
                res = 4;                             /* ALREADY_OWNER */
            else if (from->nnames < MAXNAMES) {
                snprintf(from->names[from->nnames++], sizeof from->names[0], "%.90s", name);
                lg("%d owns %s", from->id, name);
            }
            wb_u32(&b, res);
            reply(from, m, S, "u", b.p, b.n);
        }
    } else if (!strcmp(mb, "ReleaseName")) {
        uint32_t res = 2;                            /* NON_EXISTENT */
        if (!rd_str(m->body, m->body_len, &pos, name, sizeof name)) {
            res = 3;                                 /* NOT_OWNER */
            for (int k = 0; k < from->nnames; k++)
                if (!strcmp(from->names[k], name)) {
                    memmove(from->names[k], from->names[k + 1], (size_t)(from->nnames - k - 1) * sizeof from->names[0]);
                    from->nnames--;
                    res = 1;
                    break;
                }
        }
        wb_u32(&b, res);
        reply(from, m, S, "u", b.p, b.n);
    } else if (!strcmp(mb, "NameHasOwner")) {
        uint32_t has = 0;
        if (!rd_str(m->body, m->body_len, &pos, name, sizeof name))
            has = is_builtin_name(name) || owner_of(name) != NULL;
        wb_u32(&b, has);
        reply(from, m, S, "b", b.p, b.n);
    } else if (!strcmp(mb, "GetNameOwner")) {
        if (rd_str(m->body, m->body_len, &pos, name, sizeof name)) {
            reply_error(from, m, S, "org.freedesktop.DBus.Error.InvalidArgs", "bad arguments");
        } else if (!strcmp(name, BUS_NAME)) {
            wb_str(&b, BUS_NAME);
            reply(from, m, S, "s", b.p, b.n);
        } else if (!strcmp(name, NOTIFY_NAME) && !owner_of(name)) {
            wb_str(&b, ":1.1");
            reply(from, m, S, "s", b.p, b.n);
        } else if (!strcmp(name, ":1.1")) {
            wb_str(&b, ":1.1");
            reply(from, m, S, "s", b.p, b.n);
        } else {
            struct client *o = owner_of(name);
            if (o) {
                char un[32];
                uname_of(o, un, sizeof un);
                wb_str(&b, un);
                reply(from, m, S, "s", b.p, b.n);
            } else {
                reply_error(from, m, S, "org.freedesktop.DBus.Error.NameHasNoOwner", "name has no owner");
            }
        }
    } else if (!strcmp(mb, "ListNames")) {
        list_names(&b);
        reply(from, m, S, "as", b.p, b.n);
    } else if (!strcmp(mb, "ListActivatableNames")) {
        uint8_t z[4] = { 0 };
        reply(from, m, S, "as", z, 4);
    } else if (!strcmp(mb, "StartServiceByName")) {
        reply_error(from, m, S, "org.freedesktop.DBus.Error.ServiceUnknown", "service activation is not available");
    } else if (!strcmp(mb, "AddMatch") || !strcmp(mb, "RemoveMatch") || !strcmp(mb, "ReloadConfig") ||
               !strcmp(mb, "UpdateActivationEnvironment")) {
        reply(from, m, S, "", NULL, 0);
    } else if (!strcmp(mb, "GetId")) {
        wb_str(&b, GUID);
        reply(from, m, S, "s", b.p, b.n);
    } else if (!strcmp(mb, "GetConnectionUnixUser")) {
        wb_u32(&b, 0);
        reply(from, m, S, "u", b.p, b.n);
    } else if (!strcmp(mb, "GetConnectionUnixProcessID")) {
        uint32_t pid = 0;
        if (!rd_str(m->body, m->body_len, &pos, name, sizeof name)) {
            struct client *o = owner_of(name);
            if (o && o->pid > 0)
                pid = (uint32_t)o->pid;
        }
        wb_u32(&b, pid);
        reply(from, m, S, "u", b.p, b.n);
    } else if (!strcmp(m->iface, "org.freedesktop.DBus.Introspectable") && !strcmp(mb, "Introspect")) {
        wb_str(&b, "<node><interface name=\"org.freedesktop.DBus\"/></node>");
        reply(from, m, S, "s", b.p, b.n);
    } else {
        reply_error(from, m, S, "org.freedesktop.DBus.Error.UnknownMethod", "no such method");
    }
    free(b.p);
}

/* ------------------------------------------------------------------ routing */
static void forward(struct client *from, struct client *to, const struct msg *m)
{
    char un[32];
    uname_of(from, un, sizeof un);
    struct fields f = { .path = m->path[0] ? m->path : NULL, .iface = m->iface[0] ? m->iface : NULL,
                        .member = m->member[0] ? m->member : NULL, .errname = m->errname[0] ? m->errname : NULL,
                        .dest = m->dest[0] ? m->dest : NULL, .sender = un, .sig = m->sig,
                        .has_reply = m->has_reply, .reply_serial = m->reply_serial };
    deliver(to, m->type, m->flags, m->serial, &f, m->body, m->body_len);
}

static void route(struct client *from, const struct msg *m)
{
    if (!from->hello) {
        if (m->type == T_CALL && !strcmp(m->dest, BUS_NAME) && !strcmp(m->member, "Hello")) {
            bus_call(from, m);
            return;
        }
        drop_client(from);                           /* anything before Hello: disconnect */
        return;
    }
    if (m->type == T_SIGNAL && !m->dest[0]) {
        for (int i = 0; i < MAXC; i++)
            if (cl[i] && cl[i] != from && cl[i]->hello && cl[i]->fd >= 0)
                forward(from, cl[i], m);
        return;
    }
    if (!m->dest[0] || !strcmp(m->dest, BUS_NAME)) {
        if (m->type == T_CALL)
            bus_call(from, m);
        return;
    }
    struct client *to = owner_of(m->dest);
    if (to) {
        if (to != from || m->type != T_CALL)
            forward(from, to, m);
        else
            reply_error(from, m, BUS_NAME, "org.freedesktop.DBus.Error.Failed", "calling yourself");
        return;
    }
    if (!strcmp(m->dest, NOTIFY_NAME) || !strcmp(m->dest, ":1.1")) {
        if (m->type == T_CALL)
            notifications_call(from, m);
        return;
    }
    if (m->type == T_CALL)
        reply_error(from, m, BUS_NAME,
                    m->dest[0] == ':' ? "org.freedesktop.DBus.Error.NameHasNoOwner"
                                      : "org.freedesktop.DBus.Error.ServiceUnknown",
                    "the name is not owned");
}

/* ------------------------------------------------------------------ parsing */
static int parse(const uint8_t *p, size_t total, size_t hdr, struct msg *m)
{
    memset(m, 0, sizeof *m);
    m->type = p[1];
    m->flags = p[2];
    memcpy(&m->body_len, p + 4, 4);
    memcpy(&m->serial, p + 8, 4);
    uint32_t fl;
    memcpy(&fl, p + 12, 4);
    size_t pos = 16, end = 16 + (size_t)fl;
    while (pos < end) {
        pos = (pos + 7) & ~(size_t)7;
        if (pos >= end)
            break;
        uint8_t code = p[pos++];
        uint8_t sl = p[pos++];
        if (pos + sl + 1 > end)
            return -1;
        char vt = (char)p[pos];
        pos += (size_t)sl + 1;
        if (vt == 's' || vt == 'o') {
            pos = (pos + 3) & ~(size_t)3;
            uint32_t l;
            if (pos + 4 > end)
                return -1;
            memcpy(&l, p + pos, 4);
            pos += 4;
            if (pos + (size_t)l + 1 > end)
                return -1;
            char *dst = NULL;
            size_t cap = 0;
            switch (code) {
            case F_PATH: dst = m->path; cap = sizeof m->path; break;
            case F_IFACE: dst = m->iface; cap = sizeof m->iface; break;
            case F_MEMBER: dst = m->member; cap = sizeof m->member; break;
            case F_ERRNAME: dst = m->errname; cap = sizeof m->errname; break;
            case F_DEST: dst = m->dest; cap = sizeof m->dest; break;
            case F_SENDER: dst = m->sender; cap = sizeof m->sender; break;
            }
            if (dst) {
                size_t c = l < cap - 1 ? l : cap - 1;
                memcpy(dst, p + pos, c);
                dst[c] = 0;
            }
            pos += (size_t)l + 1;
        } else if (vt == 'g') {
            uint8_t l = p[pos++];
            if (pos + l + 1 > end)
                return -1;
            if (code == F_SIG) {
                size_t c = l < sizeof m->sig - 1 ? l : sizeof m->sig - 1;
                memcpy(m->sig, p + pos, c);
                m->sig[c] = 0;
            }
            pos += (size_t)l + 1;
        } else if (vt == 'u') {
            pos = (pos + 3) & ~(size_t)3;
            if (pos + 4 > end)
                return -1;
            uint32_t v;
            memcpy(&v, p + pos, 4);
            pos += 4;
            if (code == F_REPLYSER) {
                m->reply_serial = v;
                m->has_reply = 1;
            }
        } else {
            return -1;
        }
    }
    m->body = p + hdr;
    (void)total;
    return 0;
}

/* ------------------------------------------------------------------ connections */
static void drop_client(struct client *c)
{
    if (c->fd >= 0)
        close(c->fd);
    c->fd = -1;
}

static void reap(void)
{
    for (int i = 0; i < MAXC; i++)
        if (cl[i] && cl[i]->fd < 0) {
            if (cl[i]->hello)
                lg("client :1.%d gone", cl[i]->id);
            free(cl[i]->buf);
            free(cl[i]);
            cl[i] = NULL;
        }
}

static void sendstr(struct client *c, const char *s)
{
    if (send_all(c, (const uint8_t *)s, strlen(s)))
        drop_client(c);
}

static void auth_lines(struct client *c)
{
    for (;;) {
        if (!c->got_nul) {
            if (c->len == 0)
                return;
            memmove(c->buf, c->buf + 1, c->len - 1);
            c->len--;
            c->got_nul = 1;                          /* the credentials NUL byte */
            continue;
        }
        uint8_t *nl = memchr(c->buf, '\n', c->len);
        if (!nl)
            return;
        size_t ln = (size_t)(nl - c->buf) + 1;
        char line[256];
        size_t cp = ln - 1 < sizeof line - 1 ? ln - 1 : sizeof line - 1;
        memcpy(line, c->buf, cp);
        line[cp] = 0;
        if (cp && line[cp - 1] == '\r')
            line[cp - 1] = 0;
        memmove(c->buf, c->buf + ln, c->len - ln);
        c->len -= ln;
        if (!strcmp(line, "AUTH EXTERNAL")) {
            c->await_data = 1;                       /* GDBus style: identity comes in a DATA line */
            sendstr(c, "DATA\r\n");
        } else if (c->await_data && !strncmp(line, "DATA", 4)) {
            c->await_data = 0;
            sendstr(c, "OK " GUID "\r\n");
        } else if (!strncmp(line, "AUTH EXTERNAL", 13) || !strncmp(line, "AUTH ANONYMOUS", 14)) {
            sendstr(c, "OK " GUID "\r\n");
        } else if (!strcmp(line, "AUTH") || !strncmp(line, "AUTH ", 5)) {
            sendstr(c, "REJECTED EXTERNAL ANONYMOUS\r\n");
        } else if (!strcmp(line, "NEGOTIATE_UNIX_FD")) {
            sendstr(c, "ERROR \"fd passing is not supported\"\r\n");
        } else if (!strcmp(line, "BEGIN")) {
            c->ready = 1;
            return;
        } else if (!strcmp(line, "CANCEL")) {
            sendstr(c, "REJECTED EXTERNAL ANONYMOUS\r\n");
        } else {
            sendstr(c, "ERROR\r\n");
        }
        if (c->fd < 0)
            return;
    }
}

static void messages(struct client *c)
{
    while (c->fd >= 0 && c->len >= 16) {
        if (c->buf[0] != 'l' || c->buf[3] != 1) {
            drop_client(c);
            return;
        }
        uint32_t bl, fl;
        memcpy(&bl, c->buf + 4, 4);
        memcpy(&fl, c->buf + 12, 4);
        if (fl > MAX_FIELDS || bl > MAX_MSG) {
            drop_client(c);
            return;
        }
        size_t hdr = (16 + (size_t)fl + 7) & ~(size_t)7;
        size_t total = hdr + bl;
        if (c->len < total)
            return;
        struct msg m;
        if (parse(c->buf, total, hdr, &m) == 0)
            route(c, &m);
        if (c->fd < 0)
            return;
        memmove(c->buf, c->buf + total, c->len - total);
        c->len -= total;
    }
}

static void readable(struct client *c)
{
    if (c->len + 4096 > MAX_MSG + MAX_FIELDS + 64) {
        drop_client(c);
        return;
    }
    if (c->len + 4096 > c->cap) {
        size_t nc = c->cap ? c->cap * 2 : 8192;
        while (nc < c->len + 4096)
            nc *= 2;
        c->buf = realloc(c->buf, nc);
        if (!c->buf)
            _exit(1);
        c->cap = nc;
    }
    ssize_t r = recv(c->fd, c->buf + c->len, c->cap - c->len, 0);
    if (r == 0 || (r < 0 && errno != EAGAIN && errno != EINTR)) {
        drop_client(c);
        return;
    }
    if (r < 0)
        return;
    c->len += (size_t)r;
    if (!c->ready)
        auth_lines(c);
    if (c->ready && c->fd >= 0)
        messages(c);
}

static void accept_one(void)
{
    int fd = accept(lfd, NULL, NULL);
    if (fd < 0)
        return;
    int slot = -1;
    for (int i = 0; i < MAXC; i++)
        if (!cl[i]) {
            slot = i;
            break;
        }
    if (slot < 0) {
        close(fd);
        return;
    }
    fcntl(fd, F_SETFL, fcntl(fd, F_GETFL) | O_NONBLOCK);
    struct client *c = calloc(1, sizeof *c);
    c->fd = fd;
    struct ucred uc;
    socklen_t ul = sizeof uc;
    if (getsockopt(fd, SOL_SOCKET, SO_PEERCRED, &uc, &ul) == 0)
        c->pid = uc.pid;
    cl[slot] = c;
}

int main(int argc, char **argv)
{
    const char *dir = getenv("XDG_RUNTIME_DIR");
    char path[200];
    snprintf(path, sizeof path, "%s/bus", dir && *dir ? dir : "/tmp/xdg");
    if (argc > 1)
        snprintf(path, sizeof path, "%s", argv[1]);
    if (getenv("MONIS_NOTIFY"))
        notify_bin = getenv("MONIS_NOTIFY");
    signal(SIGPIPE, SIG_IGN);

    char d[200];
    snprintf(d, sizeof d, "%s", path);
    char *sl = strrchr(d, '/');
    if (sl && sl != d) {
        *sl = 0;
        mkdir(d, 0700);
    }
    mkdir("/home/logs", 0755);
    logf = fopen(getenv("MONIS_DBUS_LOG") ? getenv("MONIS_DBUS_LOG") : "/home/logs/dbus.log", "a");

    lfd = socket(AF_UNIX, SOCK_STREAM, 0);
    struct sockaddr_un sa = { .sun_family = AF_UNIX };
    snprintf(sa.sun_path, sizeof sa.sun_path, "%.100s", path);
    unlink(path);
    if (lfd < 0 || bind(lfd, (struct sockaddr *)&sa, sizeof sa) < 0 || listen(lfd, 16) < 0) {
        fprintf(stderr, "monis-dbus: cannot listen on %s: %s\n", path, strerror(errno));
        return 1;
    }
    chmod(path, 0666);
    fcntl(lfd, F_SETFL, fcntl(lfd, F_GETFL) | O_NONBLOCK);
    printf("monis-dbus: listening on %s\n", path);
    fflush(stdout);
    lg("=== monis-dbus up, socket %s ===", path);

    for (;;) {
        struct pollfd pf[MAXC + 1];
        int idx[MAXC + 1], n = 0;
        pf[n] = (struct pollfd){ lfd, POLLIN, 0 };
        idx[n++] = -1;
        for (int i = 0; i < MAXC; i++)
            if (cl[i] && cl[i]->fd >= 0) {
                pf[n] = (struct pollfd){ cl[i]->fd, POLLIN, 0 };
                idx[n++] = i;
            }
        int r = poll(pf, (nfds_t)n, 1000);
        while (waitpid(-1, NULL, WNOHANG) > 0)
            ;
        if (r > 0) {
            for (int k = 0; k < n; k++) {
                if (!(pf[k].revents & (POLLIN | POLLHUP | POLLERR)))
                    continue;
                if (idx[k] < 0)
                    accept_one();
                else if (cl[idx[k]] && cl[idx[k]]->fd >= 0)
                    readable(cl[idx[k]]);
            }
        }
        reap();
    }
}
