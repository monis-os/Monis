/* TLS 1.3 client. One connection = one struct tls: a record buffer each way,
 * the decrypted application data, and a buffer that reassembles handshake
 * messages spread over several records. */
#include <tls.h>
#include <crypto.h>
#include <errno.h>
#include <fcntl.h>
#include <stdbool.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <sys/socket.h>
#include <netinet/in.h>
#include <arpa/inet.h>
#include <netdb.h>

#define REC_MAX  (16384 + 256)            /* largest ciphertext a peer may send */
#define HS_MAX   (256 * 1024)             /* largest handshake message we accept */

#define AES128_GCM  0x1301
#define CHACHA20    0x1303

struct keys {
    uint8_t key[32], iv[12];
    uint64_t seq;
    aes128_gcm_ctx aes;
};

struct tls {
    int fd;
    uint16_t suite;
    struct keys rk, wk;                    /* read = server, write = client */
    uint8_t rsecret[32], wsecret[32];      /* current traffic secrets (KeyUpdate) */
    uint8_t rec[5 + REC_MAX];
    uint8_t wrec[5 + 16384 + 1 + 16];
    uint8_t app[REC_MAX];
    size_t app_pos, app_len;
    uint8_t *hs;
    size_t hs_len, hs_cap;
    bool eof;
    int err;
};

/* SHA-256("HelloRetryRequest"): the ServerHello random of a retry request */
static const uint8_t HRR_RANDOM[32] = {
    0xCF, 0x21, 0xAD, 0x74, 0xE5, 0x9A, 0x61, 0x11, 0xBE, 0x1D, 0x8C, 0x02, 0x1E, 0x65, 0xB8, 0x91,
    0xC2, 0xA2, 0x11, 0x16, 0x7A, 0xBB, 0x8C, 0x5E, 0x07, 0x9E, 0x09, 0xE2, 0xC8, 0xA8, 0x33, 0x9C,
};

static void put16(uint8_t *p, size_t v)
{
    p[0] = (uint8_t)(v >> 8);
    p[1] = (uint8_t)v;
}

static void put24(uint8_t *p, size_t v)
{
    p[0] = (uint8_t)(v >> 16);
    p[1] = (uint8_t)(v >> 8);
    p[2] = (uint8_t)v;
}

/* bounds-checked reader for parsing peer messages */
struct rd {
    const uint8_t *p, *end;
    bool bad;
};

static uint32_t get(struct rd *r, int bytes)
{
    if (r->end - r->p < bytes) {
        r->bad = true;
        return 0;
    }
    uint32_t v = 0;
    while (bytes--)
        v = v << 8 | *r->p++;
    return v;
}

static const uint8_t *skip(struct rd *r, size_t n)
{
    if ((size_t)(r->end - r->p) < n) {
        r->bad = true;
        return NULL;
    }
    const uint8_t *q = r->p;
    r->p += n;
    return q;
}

static int random_bytes(void *buf, size_t n)
{
    int fd = open("/dev/random", O_RDONLY);
    if (fd < 0)
        return -EIO;
    ssize_t r = read(fd, buf, n);
    close(fd);
    return r == (ssize_t)n ? 0 : -EIO;
}

/* ---- key schedule (RFC 8446 section 7.1) ---- */

static void expand_label(const uint8_t secret[32], const char *label, const uint8_t *ctx, size_t clen,
                         uint8_t *out, size_t olen)
{
    uint8_t info[2 + 1 + 6 + 32 + 1 + 32];
    size_t ll = strlen(label), n = 0;
    put16(info, olen);
    n = 2;
    info[n++] = (uint8_t)(6 + ll);
    memcpy(info + n, "tls13 ", 6);
    n += 6;
    memcpy(info + n, label, ll);
    n += ll;
    info[n++] = (uint8_t)clen;
    if (clen)
        memcpy(info + n, ctx, clen);
    n += clen;
    hkdf_expand(secret, info, n, out, olen);
}

static void derive(const uint8_t secret[32], const char *label, const uint8_t hash[32], uint8_t out[32])
{
    expand_label(secret, label, hash, 32, out, 32);
}

static void transcript(const sha256_ctx *tr, uint8_t out[32])
{
    sha256_ctx copy = *tr;
    sha256_final(&copy, out);
}

static void set_keys(struct tls *t, struct keys *k, const uint8_t secret[32])
{
    size_t klen = t->suite == AES128_GCM ? 16 : 32;
    expand_label(secret, "key", NULL, 0, k->key, klen);
    expand_label(secret, "iv", NULL, 0, k->iv, 12);
    k->seq = 0;
    if (t->suite == AES128_GCM)
        aes128_gcm_init(&k->aes, k->key);
}

static void nonce(const struct keys *k, uint8_t out[12])
{
    memcpy(out, k->iv, 12);
    for (int i = 0; i < 8; i++)
        out[11 - i] ^= (uint8_t)(k->seq >> (8 * i));
}

/* ---- records ---- */

static int send_all(int fd, const uint8_t *p, size_t n)
{
    while (n) {
        ssize_t r = send(fd, p, n, 0);
        if (r <= 0)
            return r < 0 ? -errno : TLS_E_CLOSED;
        p += r;
        n -= (size_t)r;
    }
    return 0;
}

static int recv_exact(int fd, uint8_t *p, size_t n)
{
    while (n) {
        ssize_t r = recv(fd, p, n, 0);
        if (r == 0)
            return TLS_E_CLOSED;
        if (r < 0)
            return -errno;
        p += r;
        n -= (size_t)r;
    }
    return 0;
}

/* Reads the next record and decrypts it once keys are in use. Returns the
 * content type (body at t->rec + 5, *len bytes) or a negative error. */
static int read_record(struct tls *t, bool encrypted, size_t *len)
{
    for (;;) {
        int r = recv_exact(t->fd, t->rec, 5);
        if (r)
            return r;
        size_t n = (size_t)t->rec[3] << 8 | t->rec[4];
        if (n > REC_MAX)
            return TLS_E_PROTOCOL;
        if ((r = recv_exact(t->fd, t->rec + 5, n)))
            return r;
        uint8_t type = t->rec[0];
        if (type == 20)
            continue;                          /* change_cipher_spec: compatibility only */
        if (!encrypted || type != 23) {
            if (encrypted && type != 21)
                return TLS_E_PROTOCOL;
            *len = n;
            return type;
        }
        if (n < 17)
            return TLS_E_PROTOCOL;
        uint8_t nc[12], *body = t->rec + 5;
        size_t clen = n - 16;
        nonce(&t->rk, nc);
        int bad = t->suite == AES128_GCM
            ? aes128_gcm_open(&t->rk.aes, nc, t->rec, 5, body, clen, body + clen, body)
            : chacha20_poly1305_open(t->rk.key, nc, t->rec, 5, body, clen, body + clen, body);
        if (bad)
            return TLS_E_DECRYPT;
        t->rk.seq++;
        while (clen && !body[clen - 1])        /* strip padding; the last byte is the real type */
            clen--;
        if (!clen)
            return TLS_E_PROTOCOL;
        *len = clen - 1;
        return body[clen - 1];
    }
}

static int write_record(struct tls *t, uint8_t type, const void *data, size_t n)
{
    uint8_t *r = t->wrec, nc[12];
    size_t clen = n + 1;
    r[0] = 23;
    r[1] = 3;
    r[2] = 3;
    put16(r + 3, clen + 16);
    memcpy(r + 5, data, n);
    r[5 + n] = type;
    nonce(&t->wk, nc);
    if (t->suite == AES128_GCM)
        aes128_gcm_seal(&t->wk.aes, nc, r, 5, r + 5, clen, r + 5, r + 5 + clen);
    else
        chacha20_poly1305_seal(t->wk.key, nc, r, 5, r + 5, clen, r + 5, r + 5 + clen);
    t->wk.seq++;
    return send_all(t->fd, r, 5 + clen + 16);
}

static int alert_error(const uint8_t *body, size_t len)
{
    if (len < 2)
        return TLS_E_PROTOCOL;
    return body[1] == 0 ? TLS_E_CLOSED : TLS_E_ALERT - body[1];
}

/* The next complete handshake message (header included); hs_consume() drops it. */
static int next_hs(struct tls *t, bool encrypted, uint8_t **msg, size_t *mlen)
{
    for (;;) {
        if (t->hs_len >= 4) {
            size_t n = 4 + ((size_t)t->hs[1] << 16 | (size_t)t->hs[2] << 8 | t->hs[3]);
            if (n > HS_MAX)
                return TLS_E_PROTOCOL;
            if (t->hs_len >= n) {
                *msg = t->hs;
                *mlen = n;
                return 0;
            }
        }
        size_t len;
        int ct = read_record(t, encrypted, &len);
        if (ct < 0)
            return ct;
        if (ct == 21)
            return alert_error(t->rec + 5, len);
        if (ct != 22)
            return TLS_E_PROTOCOL;
        if (t->hs_len + len > t->hs_cap) {
            size_t cap = t->hs_cap ? t->hs_cap : 16384;
            while (cap < t->hs_len + len)
                cap *= 2;
            uint8_t *p = realloc(t->hs, cap);
            if (!p)
                return -ENOMEM;
            t->hs = p;
            t->hs_cap = cap;
        }
        memcpy(t->hs + t->hs_len, t->rec + 5, len);
        t->hs_len += len;
    }
}

static void hs_consume(struct tls *t, size_t n)
{
    memmove(t->hs, t->hs + n, t->hs_len - n);
    t->hs_len -= n;
}

/* ---- handshake ---- */

static size_t client_hello(uint8_t *ch, const char *host, const uint8_t random[32],
                           const uint8_t sid[32], const uint8_t pub[32])
{
    static const uint8_t versions[] = { 0, 43, 0, 3, 2, 3, 4 };
    static const uint8_t groups[] = { 0, 10, 0, 4, 0, 2, 0, 0x1D };
    static const uint8_t sigalgs[] = {
        0, 13, 0, 18, 0, 16, 4, 3, 8, 4, 4, 1, 5, 3, 8, 5, 5, 1, 8, 6, 6, 1,
    };
    static const uint8_t alpn[] = { 0, 16, 0, 11, 0, 9, 8, 'h', 't', 't', 'p', '/', '1', '.', '1' };
    size_t n = 4, hl = strlen(host);
    ch[0] = 1;                                 /* client_hello */
    ch[n++] = 3;
    ch[n++] = 3;
    memcpy(ch + n, random, 32);
    n += 32;
    ch[n++] = 32;                              /* legacy session id (middlebox compatibility) */
    memcpy(ch + n, sid, 32);
    n += 32;
    put16(ch + n, 4);
    put16(ch + n + 2, AES128_GCM);
    put16(ch + n + 4, CHACHA20);
    n += 6;
    ch[n++] = 1;
    ch[n++] = 0;
    size_t ext = n;
    n += 2;
    if (inet_addr(host) == INADDR_NONE) {      /* server_name: host names only */
        put16(ch + n, 0);
        put16(ch + n + 2, hl + 5);
        put16(ch + n + 4, hl + 3);
        ch[n + 6] = 0;
        put16(ch + n + 7, hl);
        memcpy(ch + n + 9, host, hl);
        n += 9 + hl;
    }
    memcpy(ch + n, versions, sizeof versions);
    n += sizeof versions;
    memcpy(ch + n, groups, sizeof groups);
    n += sizeof groups;
    memcpy(ch + n, sigalgs, sizeof sigalgs);
    n += sizeof sigalgs;
    memcpy(ch + n, alpn, sizeof alpn);
    n += sizeof alpn;
    put16(ch + n, 51);                         /* key_share: one x25519 share */
    put16(ch + n + 2, 38);
    put16(ch + n + 4, 36);
    put16(ch + n + 6, 0x1D);
    put16(ch + n + 8, 32);
    memcpy(ch + n + 10, pub, 32);
    n += 42;
    put16(ch + ext, n - ext - 2);
    put24(ch + 1, n - 4);
    return n;
}

/* Parses the ServerHello: picks the suite and returns the server's x25519 share. */
static int server_hello(struct tls *t, const uint8_t *msg, size_t len, uint8_t spub[32])
{
    struct rd r = { msg + 4, msg + len, false };
    if (msg[0] != 2)
        return TLS_E_PROTOCOL;
    get(&r, 2);
    const uint8_t *random = skip(&r, 32);
    if (r.bad)
        return TLS_E_PROTOCOL;
    if (!memcmp(random, HRR_RANDOM, 32))
        return TLS_E_UNSUPPORTED;              /* wants a key exchange we don't offer */
    skip(&r, get(&r, 1));
    t->suite = (uint16_t)get(&r, 2);
    get(&r, 1);
    size_t elen = get(&r, 2);
    const uint8_t *e = skip(&r, elen);
    if (r.bad)
        return TLS_E_PROTOCOL;
    if (t->suite != AES128_GCM && t->suite != CHACHA20)
        return TLS_E_UNSUPPORTED;
    struct rd x = { e, e + elen, false };
    bool tls13 = false, share = false;
    while (x.p < x.end && !x.bad) {
        uint32_t type = get(&x, 2), n = get(&x, 2);
        struct rd v = { x.p, x.p + n, false };
        if (!skip(&x, n))
            break;
        if (type == 43) {
            tls13 = get(&v, 2) == 0x0304 && !v.bad;
        } else if (type == 51) {
            uint32_t group = get(&v, 2), klen = get(&v, 2);
            const uint8_t *k = skip(&v, 32);
            if (v.bad || group != 0x1D || klen != 32)
                return TLS_E_UNSUPPORTED;
            memcpy(spub, k, 32);
            share = true;
        }
    }
    if (x.bad)
        return TLS_E_PROTOCOL;
    if (!tls13)
        return TLS_E_VERSION;
    return share ? 0 : TLS_E_PROTOCOL;
}

static int handshake(struct tls *t, const char *host)
{
    uint8_t priv[32], pub[32], random[32], sid[32], spub[32], shared[32];
    uint8_t zero[32] = { 0 }, h[32], secret[32], derived[32], hs[32], master[32];
    uint8_t chs[32], shs[32], cap[32], sap[32], fkey[32], mac[32];
    uint8_t buf[600];
    sha256_ctx tr;
    int err;

    if (strlen(host) > 255)
        return -EINVAL;
    if ((err = random_bytes(priv, 32)) || (err = random_bytes(random, 32)) || (err = random_bytes(sid, 32)))
        return err;
    x25519_base(pub, priv);

    size_t n = client_hello(buf + 5, host, random, sid, pub);
    buf[0] = 22;
    buf[1] = 3;
    buf[2] = 1;
    put16(buf + 3, n);
    if ((err = send_all(t->fd, buf, n + 5)))
        return err;
    sha256_init(&tr);
    sha256_update(&tr, buf + 5, n);

    uint8_t *msg;
    size_t mlen;
    if ((err = next_hs(t, false, &msg, &mlen)))
        return err;
    if ((err = server_hello(t, msg, mlen, spub)))
        return err;
    sha256_update(&tr, msg, mlen);
    hs_consume(t, mlen);
    x25519(shared, priv, spub);
    if (!crypto_memcmp(shared, zero, 32))
        return TLS_E_PROTOCOL;

    /* handshake secrets */
    uint8_t empty_hash[32];
    sha256(NULL, 0, empty_hash);
    hkdf_extract(NULL, 0, zero, 32, secret);                  /* early secret, no PSK */
    derive(secret, "derived", empty_hash, derived);
    hkdf_extract(derived, 32, shared, 32, hs);
    transcript(&tr, h);
    derive(hs, "c hs traffic", h, chs);
    derive(hs, "s hs traffic", h, shs);
    set_keys(t, &t->rk, shs);
    set_keys(t, &t->wk, chs);

    /* EncryptedExtensions, [CertificateRequest], Certificate, CertificateVerify, Finished */
    bool cert_requested = false;
    for (;;) {
        if ((err = next_hs(t, true, &msg, &mlen)))
            return err;
        uint8_t type = msg[0];
        if (type == 20) {
            expand_label(shs, "finished", NULL, 0, fkey, 32);
            transcript(&tr, h);
            hmac_sha256(fkey, 32, h, 32, mac);
            if (mlen != 4 + 32 || crypto_memcmp(mac, msg + 4, 32))
                return TLS_E_FINISHED;
            sha256_update(&tr, msg, mlen);
            hs_consume(t, mlen);
            break;
        }
        if (type == 13)
            cert_requested = true;
        else if (type != 8 && type != 11 && type != 15)
            return TLS_E_PROTOCOL;
        sha256_update(&tr, msg, mlen);
        hs_consume(t, mlen);
    }

    /* application secrets come from the transcript up to the server Finished */
    transcript(&tr, h);
    derive(hs, "derived", empty_hash, derived);
    hkdf_extract(derived, 32, zero, 32, master);
    derive(master, "c ap traffic", h, cap);
    derive(master, "s ap traffic", h, sap);

    static const uint8_t ccs[6] = { 20, 3, 3, 0, 1, 1 };
    if ((err = send_all(t->fd, ccs, sizeof ccs)))
        return err;
    if (cert_requested) {                      /* we have no certificate: send an empty one */
        static const uint8_t empty[8] = { 11, 0, 0, 4, 0, 0, 0, 0 };
        if ((err = write_record(t, 22, empty, sizeof empty)))
            return err;
        sha256_update(&tr, empty, sizeof empty);
    }
    expand_label(chs, "finished", NULL, 0, fkey, 32);
    transcript(&tr, h);
    buf[0] = 20;
    put24(buf + 1, 32);
    hmac_sha256(fkey, 32, h, 32, buf + 4);
    if ((err = write_record(t, 22, buf, 36)))
        return err;

    set_keys(t, &t->rk, sap);
    set_keys(t, &t->wk, cap);
    memcpy(t->rsecret, sap, 32);
    memcpy(t->wsecret, cap, 32);
    t->hs_len = 0;
    memset(priv, 0, sizeof priv);
    memset(shared, 0, sizeof shared);
    return 0;
}

/* NewSessionTicket and KeyUpdate after the handshake */
static int post_handshake(struct tls *t, const uint8_t *p, size_t len)
{
    while (len >= 4) {
        size_t n = 4 + ((size_t)p[1] << 16 | (size_t)p[2] << 8 | p[3]);
        if (n > len)
            return 0;                          /* split over records: only tickets do that; ignore */
        if (p[0] == 24 && n == 5) {            /* key_update */
            expand_label(t->rsecret, "traffic upd", NULL, 0, t->rsecret, 32);
            set_keys(t, &t->rk, t->rsecret);
            if (p[4] == 1) {                   /* peer asks us to update too */
                static const uint8_t ku[5] = { 24, 0, 0, 1, 0 };
                int err = write_record(t, 22, ku, sizeof ku);
                if (err)
                    return err;
                expand_label(t->wsecret, "traffic upd", NULL, 0, t->wsecret, 32);
                set_keys(t, &t->wk, t->wsecret);
            }
        }
        p += n;
        len -= n;
    }
    return 0;
}

/* ---- public API ---- */

struct tls *tls_client(int fd, const char *host, int *err)
{
    struct tls *t = malloc(sizeof *t);
    if (!t) {
        close(fd);
        if (err)
            *err = -ENOMEM;
        return NULL;
    }
    memset(t, 0, sizeof *t);
    t->fd = fd;
    int e = handshake(t, host);
    if (e) {
        tls_close(t);
        if (err)
            *err = e;
        return NULL;
    }
    return t;
}

struct tls *tls_connect(const char *host, uint16_t port, int *err)
{
    uint32_t addr;
    int e = resolve_host(host, &addr);
    if (e < 0) {
        if (err)
            *err = e;
        return NULL;
    }
    int fd = socket(AF_INET, SOCK_STREAM, 0);
    if (fd < 0) {
        if (err)
            *err = -errno;
        return NULL;
    }
    sockopt(fd, SO_RCVTIMEO_MS, 15000);
    struct sockaddr_in sa;
    memset(&sa, 0, sizeof sa);
    sa.sin_family = AF_INET;
    sa.sin_port = htons(port);
    sa.sin_addr = addr;
    if (connect(fd, &sa, sizeof sa) < 0) {
        if (err)
            *err = -errno;
        close(fd);
        return NULL;
    }
    return tls_client(fd, host, err);
}

ssize_t tls_read(struct tls *t, void *buf, size_t n)
{
    while (t->app_pos == t->app_len) {
        if (t->eof)
            return 0;
        if (t->err)
            return t->err;
        size_t len;
        int ct = read_record(t, true, &len);
        uint8_t *body = t->rec + 5;
        if (ct == TLS_E_CLOSED) {
            t->eof = true;                     /* many servers just close the socket */
        } else if (ct < 0) {
            t->err = ct;
        } else if (ct == 23) {
            memcpy(t->app, body, len);
            t->app_pos = 0;
            t->app_len = len;
        } else if (ct == 21) {
            int e = alert_error(body, len);
            if (e == TLS_E_CLOSED)
                t->eof = true;
            else
                t->err = e;
        } else if (ct == 22) {
            int e = post_handshake(t, body, len);
            if (e)
                t->err = e;
        } else {
            t->err = TLS_E_PROTOCOL;
        }
    }
    size_t c = t->app_len - t->app_pos;
    if (c > n)
        c = n;
    memcpy(buf, t->app + t->app_pos, c);
    t->app_pos += c;
    return (ssize_t)c;
}

ssize_t tls_write(struct tls *t, const void *buf, size_t n)
{
    size_t done = 0;
    while (done < n) {
        size_t c = n - done > 16384 ? 16384 : n - done;
        int e = write_record(t, 23, (const uint8_t *)buf + done, c);
        if (e)
            return done ? (ssize_t)done : e;
        done += c;
    }
    return (ssize_t)done;
}

void tls_close(struct tls *t)
{
    if (!t)
        return;
    if (t->suite && !t->err && t->wk.seq) {
        static const uint8_t close_notify[2] = { 1, 0 };
        write_record(t, 21, close_notify, 2);
    }
    close(t->fd);
    free(t->hs);
    memset(t, 0, sizeof *t);                   /* wipe the keys */
    free(t);
}

const char *tls_cipher(const struct tls *t)
{
    return t->suite == AES128_GCM ? "TLS 1.3, AES-128-GCM" : "TLS 1.3, ChaCha20-Poly1305";
}

const char *tls_strerror(int err)
{
    switch (err) {
    case TLS_E_CLOSED: return "connection closed during the TLS handshake";
    case TLS_E_PROTOCOL: return "TLS protocol error";
    case TLS_E_DECRYPT: return "TLS record failed to decrypt";
    case TLS_E_VERSION: return "server does not support TLS 1.3";
    case TLS_E_UNSUPPORTED: return "no common TLS cipher or key exchange";
    case TLS_E_FINISHED: return "TLS handshake verification failed";
    }
    if (err <= TLS_E_ALERT && err > TLS_E_ALERT - 256) {
        switch (TLS_E_ALERT - err) {
        case 40: return "server refused the TLS handshake";
        case 70: return "server refused the TLS version";
        case 71: return "server wants stronger security";
        case 112: return "server does not know this host name";
        }
        return "server sent a TLS alert";
    }
    return strerror(-err);
}
