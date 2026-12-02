/* Pseudo-terminals for the Linux personality (WP-204): /dev/ptmx + /dev/pts/N with a small
 * line discipline (ICRNL, ISIG, ICANON line editing, ECHO, OPOST/ONLCR). Needed by terminal
 * emulators such as foot, which run the shell on a pty. Master and slave are special files
 * (struct fops) created by pty_open(); ioctls come through pty_ioctl(). */
#include "arch.h"
#include "lib.h"
#include "sched.h"
#include "fs.h"
#include "mm.h"
#include "linux.h"
#include "linux_abi.h"
#include "linux_ext.h"
#include "monis/abi.h"

#define PTY_MAX 8
#define PBUF    16384

struct ring {
    uint8_t b[PBUF];
    uint32_t r, w;                 /* free-running counters */
};
static inline uint32_t ring_n(const struct ring *q) { return q->w - q->r; }
static inline bool ring_full(const struct ring *q) { return ring_n(q) >= PBUF; }
static inline void ring_put(struct ring *q, uint8_t c) { q->b[q->w++ % PBUF] = c; }
static inline uint8_t ring_get(struct ring *q) { return q->b[q->r++ % PBUF]; }

struct pty {
    bool used;
    int idx;
    bool locked;
    bool master_open;
    int slaves;                    /* open slave files */
    bool slave_seen;
    struct ring in;                /* committed input, read by the slave */
    struct ring out;               /* output, read by the master */
    uint8_t line[1024];
    int linelen;
    bool eof_pending;
    struct linux_termios t;
    struct linux_winsize ws;
    int pgrp;
};

static struct pty ptys[PTY_MAX];

/* termios bits */
#define T_ICRNL 0x100
#define T_INLCR 0x40
#define T_IGNCR 0x80
#define T_OPOST 0x1
#define T_ONLCR 0x4
#define T_ISIG  0x1
#define T_ICANON 0x2
#define T_ECHO  0x8
#define T_ECHOE 0x10
#define T_ECHONL 0x40
#define VINTR 0
#define VQUIT 1
#define VERASE 2
#define VKILL 3
#define VEOF 4
#define VMIN 6
#define VSUSP 10
#define VEOL 11
#define VWERASE 14

static const struct dev_ops pts_ops;   /* the /dev/pts/N inodes (open is intercepted by pty_open) */
static ssize_t pts_nop_read(struct file *f, void *buf, size_t n) { (void)f; (void)buf; (void)n; return -EIO; }
static const struct dev_ops pts_ops = { pts_nop_read, NULL, NULL, NULL };

static void pty_defaults(struct pty *p)
{
    memset(&p->t, 0, sizeof p->t);
    p->t.c_iflag = 0x500;                         /* ICRNL | IXON */
    p->t.c_oflag = T_OPOST | T_ONLCR;
    p->t.c_cflag = 0xBF | 0x30 | 0x80;            /* B38400 | CS8 | CREAD */
    p->t.c_lflag = T_ISIG | T_ICANON | T_ECHO | T_ECHOE | 0x20 | 0x8000;
    p->t.c_cc[VINTR] = 3; p->t.c_cc[VQUIT] = 0x1c; p->t.c_cc[VERASE] = 0x7f; p->t.c_cc[VKILL] = 0x15;
    p->t.c_cc[VEOF] = 4; p->t.c_cc[VMIN] = 1; p->t.c_cc[8] = 0x11; p->t.c_cc[9] = 0x13;
    p->t.c_cc[VSUSP] = 0x1a; p->t.c_cc[VWERASE] = 0x17; p->t.c_cc[15] = 0x16;
    p->ws.ws_row = 24; p->ws.ws_col = 80;
}

static void kill_group(struct pty *p, int sig)
{
    if (p->pgrp > 1) {
        struct minimal_siginfo si;
        memset(&si, 0, sizeof si);
        signal_send_group(p->pgrp, sig, &si);
    }
}

/* ---- output path (slave -> master), with OPOST/ONLCR ---- */
static void out_byte(struct pty *p, uint8_t c)
{
    if (c == '\n' && (p->t.c_oflag & T_OPOST) && (p->t.c_oflag & T_ONLCR) && !ring_full(&p->out))
        ring_put(&p->out, '\r');
    if (!ring_full(&p->out))
        ring_put(&p->out, c);
}

static void echo_str(struct pty *p, const char *s)
{
    for (; *s; s++)
        out_byte(p, (uint8_t)*s);
}

static void commit_line(struct pty *p)
{
    for (int i = 0; i < p->linelen && !ring_full(&p->in); i++)
        ring_put(&p->in, p->line[i]);
    p->linelen = 0;
}

/* One byte from the master through the input line discipline. */
static void ldisc_in(struct pty *p, uint8_t c)
{
    uint32_t i = p->t.c_iflag, l = p->t.c_lflag;
    if (c == '\r') {
        if (i & T_IGNCR) return;
        if (i & T_ICRNL) c = '\n';
    } else if (c == '\n' && (i & T_INLCR)) c = '\r';
    if (l & T_ISIG) {
        if (c == p->t.c_cc[VINTR]) { if (l & T_ECHO) echo_str(p, "^C\n"); p->linelen = 0; kill_group(p, LINUX_SIGINT); return; }
        if (c == p->t.c_cc[VQUIT]) { kill_group(p, LINUX_SIGQUIT); return; }
        if (c == p->t.c_cc[VSUSP]) { kill_group(p, LINUX_SIGTSTP); return; }
    }
    if (l & T_ICANON) {
        if (c == p->t.c_cc[VERASE] || c == 8) {
            if (p->linelen > 0) { p->linelen--; if (l & T_ECHO) echo_str(p, "\b \b"); }
            return;
        }
        if (c == p->t.c_cc[VKILL]) {
            while (p->linelen > 0) { p->linelen--; if (l & T_ECHO) echo_str(p, "\b \b"); }
            return;
        }
        if (c == p->t.c_cc[VWERASE]) {
            while (p->linelen > 0 && p->line[p->linelen - 1] == ' ') { p->linelen--; if (l & T_ECHO) echo_str(p, "\b \b"); }
            while (p->linelen > 0 && p->line[p->linelen - 1] != ' ') { p->linelen--; if (l & T_ECHO) echo_str(p, "\b \b"); }
            return;
        }
        if (c == p->t.c_cc[VEOF]) {
            if (p->linelen == 0) p->eof_pending = true;
            else commit_line(p);
            return;
        }
        if (c == '\n' || (p->t.c_cc[VEOL] && c == p->t.c_cc[VEOL])) {
            if (p->linelen < (int)sizeof p->line) p->line[p->linelen++] = c;
            if (l & (T_ECHO | T_ECHONL)) out_byte(p, '\n');
            commit_line(p);
            return;
        }
        if (p->linelen < (int)sizeof p->line - 1) {
            p->line[p->linelen++] = c;
            if (l & T_ECHO) {
                if (c < 0x20 && c != '\t') { out_byte(p, '^'); out_byte(p, (uint8_t)(c + 64)); }
                else out_byte(p, c);
            }
        }
        return;
    }
    if (!ring_full(&p->in)) ring_put(&p->in, c);
    if (l & T_ECHO) out_byte(p, c);
}

/* ---- file operations ---- */
static bool interrupted(void)
{
    return current->killed || signal_check_interrupt();
}

static ssize_t m_write(struct file *f, const void *buf, size_t n)
{
    struct pty *p = f->priv;
    const uint8_t *b = buf;
    size_t done = 0;
    while (done < n) {
        if (ring_n(&p->in) + 1100 >= PBUF || ring_n(&p->out) + 8 >= PBUF) {
            if (done) break;
            if (p->slave_seen && p->slaves == 0) return -EIO;
            if (f->flags & O_NONBLOCK) return -EAGAIN;
            if (interrupted()) return -EINTR;
            sleep_on(p);
            continue;
        }
        ldisc_in(p, b[done++]);
    }
    wakeup(p);
    return (ssize_t)done;
}

static ssize_t m_read(struct file *f, void *buf, size_t n)
{
    struct pty *p = f->priv;
    while (ring_n(&p->out) == 0) {
        if (p->slave_seen && p->slaves == 0) return -EIO;
        if (f->flags & O_NONBLOCK) return -EAGAIN;
        if (interrupted()) return -EINTR;
        sleep_on(p);
    }
    uint8_t *d = buf;
    size_t k = 0;
    while (k < n && ring_n(&p->out))
        d[k++] = ring_get(&p->out);
    wakeup(p);
    return (ssize_t)k;
}

static ssize_t s_write(struct file *f, const void *buf, size_t n)
{
    struct pty *p = f->priv;
    const uint8_t *b = buf;
    size_t done = 0;
    while (done < n) {
        if (ring_n(&p->out) + 2 >= PBUF) {
            wakeup(p);
            if (!p->master_open) return done ? (ssize_t)done : -EIO;
            if (f->flags & O_NONBLOCK) return done ? (ssize_t)done : -EAGAIN;
            if (interrupted()) return done ? (ssize_t)done : -EINTR;
            sleep_on(p);
            continue;
        }
        out_byte(p, b[done++]);
    }
    wakeup(p);
    return (ssize_t)done;
}

static ssize_t s_read(struct file *f, void *buf, size_t n)
{
    struct pty *p = f->priv;
    bool canon = p->t.c_lflag & T_ICANON;
    while (ring_n(&p->in) == 0) {
        if (p->eof_pending) { p->eof_pending = false; return 0; }
        if (!p->master_open) return 0;
        if (!canon && p->t.c_cc[VMIN] == 0) return 0;
        if (f->flags & O_NONBLOCK) return -EAGAIN;
        if (interrupted()) return -EINTR;
        sleep_on(p);
        canon = p->t.c_lflag & T_ICANON;
    }
    uint8_t *d = buf;
    size_t k = 0;
    while (k < n && ring_n(&p->in)) {
        uint8_t c = ring_get(&p->in);
        d[k++] = c;
        if (canon && c == '\n') break;
    }
    wakeup(p);
    return (ssize_t)k;
}

static uint32_t m_poll(struct file *f)
{
    struct pty *p = f->priv;
    uint32_t m = 0;
    if (ring_n(&p->out)) m |= K_POLLIN;
    if (ring_n(&p->in) + 1100 < PBUF) m |= K_POLLOUT;
    if (p->slave_seen && p->slaves == 0) m |= K_POLLHUP;
    return m;
}

static uint32_t s_poll(struct file *f)
{
    struct pty *p = f->priv;
    uint32_t m = 0;
    if (ring_n(&p->in) || p->eof_pending) m |= K_POLLIN;
    if (ring_n(&p->out) + 2 < PBUF) m |= K_POLLOUT;
    if (!p->master_open) m |= K_POLLHUP | K_POLLIN;
    return m;
}

static void pty_free_if_idle(struct pty *p)
{
    if (!p->master_open && p->slaves == 0) {
        char path[32];
        ksnprintf(path, sizeof path, "/dev/pts/%d", p->idx);
        vfs_unlink(path);
        p->used = false;
    }
}

static void m_release(struct file *f)
{
    struct pty *p = f->priv;
    p->master_open = false;
    kill_group(p, LINUX_SIGHUP);
    wakeup(p);
    pty_free_if_idle(p);
}

static void s_release(struct file *f)
{
    struct pty *p = f->priv;
    if (p->slaves > 0) p->slaves--;
    wakeup(p);
    pty_free_if_idle(p);
}

static const struct fops pty_master_fops = { m_read, m_write, m_poll, m_release, S_IFCHR, NULL, NULL };
static const struct fops pty_slave_fops  = { s_read, s_write, s_poll, s_release, S_IFCHR, NULL, NULL };

static struct file *pty_file(const struct fops *ops, struct pty *p, int flags)
{
    struct file *f = kzalloc(sizeof *f);
    if (!f) return NULL;
    f->fops = ops;
    f->priv = p;
    f->refs = 1;
    f->flags = O_RDWR | (flags & O_NONBLOCK);
    return f;
}

/* Intercepts opens of /dev/ptmx and /dev/pts/N. Returns NULL when `path` is neither. */
struct file *pty_open(const char *path, int flags, int *err)
{
    if (!strcmp(path, "/dev/ptmx") || !strcmp(path, "/dev/pts/ptmx")) {
        struct pty *p = NULL;
        for (int i = 0; i < PTY_MAX; i++)
            if (!ptys[i].used) { p = &ptys[i]; break; }
        if (!p) { *err = -ENOSPC; return NULL; }
        int idx = (int)(p - ptys);
        memset(p, 0, sizeof *p);
        p->used = true;
        p->idx = idx;
        p->locked = true;
        p->master_open = true;
        pty_defaults(p);
        vfs_mkdir("/dev/pts");
        char pp[32];
        int e2 = 0;
        ksnprintf(pp, sizeof pp, "/dev/pts/%d", idx);
        vfs_unlink(pp);
        vfs_create(pp, S_IFCHR | 0620, &pts_ops, &e2);
        struct file *f = pty_file(&pty_master_fops, p, flags);
        if (!f) { p->used = false; *err = -ENOMEM; return NULL; }
        return f;
    }
    if (!strncmp(path, "/dev/pts/", 9) && path[9] >= '0' && path[9] <= '9' && !path[10]) {
        struct pty *p = &ptys[path[9] - '0'];
        if (path[9] - '0' >= PTY_MAX || !p->used || !p->master_open) { *err = -ENOENT; return NULL; }
        if (p->locked) { *err = -EIO; return NULL; }
        struct file *f = pty_file(&pty_slave_fops, p, flags);
        if (!f) { *err = -ENOMEM; return NULL; }
        p->slaves++;
        p->slave_seen = true;
        return f;
    }
    return NULL;
}

bool pty_is(const struct file *f)
{
    return f->fops == &pty_master_fops || f->fops == &pty_slave_fops;
}

#define TIOCSCTTY_ 0x540E
#define TIOCGPGRP_ 0x540F
#define TIOCSPGRP_ 0x5410
#define TIOCOUTQ_  0x5411
#define TIOCGWINSZ_ 0x5413
#define TIOCSWINSZ_ 0x5414
#define TCFLSH_    0x540B
#define FIONREAD_  0x541B
#define FIONBIO_   0x5421
#define TIOCNOTTY_ 0x5422
#define TIOCGSID_  0x5429
#define TIOCGPTN_  0x80045430
#define TIOCSPTLCK_ 0x40045431
#define TIOCGPTLCK_ 0x80045439
#define TIOCPKT_   0x5420

int64_t pty_ioctl(struct file *f, uint64_t req, uint64_t arg)
{
    struct pty *p = f->priv;
    bool master = f->fops == &pty_master_fops;
    switch (req) {
    case LINUX_TCGETS:
        if (!lx_ok(arg, sizeof p->t, true)) return -EFAULT;
        memcpy((void *)arg, &p->t, sizeof p->t);
        return 0;
    case LINUX_TCSETS: case LINUX_TCSETSW: case LINUX_TCSETSF:
        if (!lx_ok(arg, sizeof p->t, false)) return -EFAULT;
        memcpy(&p->t, (const void *)arg, sizeof p->t);
        if (req == LINUX_TCSETSF) { p->in.r = p->in.w; p->linelen = 0; }
        wakeup(p);
        return 0;
    case TIOCGWINSZ_:
        if (!lx_ok(arg, sizeof p->ws, true)) return -EFAULT;
        memcpy((void *)arg, &p->ws, sizeof p->ws);
        return 0;
    case TIOCSWINSZ_:
        if (!lx_ok(arg, sizeof p->ws, false)) return -EFAULT;
        if (memcmp(&p->ws, (const void *)arg, sizeof p->ws)) {
            memcpy(&p->ws, (const void *)arg, sizeof p->ws);
            kill_group(p, 28);   /* SIGWINCH */
        }
        return 0;
    case TIOCGPTN_:
        if (!master || !lx_ok(arg, 4, true)) return master ? -EFAULT : -ENOTTY;
        *(int *)arg = p->idx;
        return 0;
    case TIOCSPTLCK_:
        if (!master || !lx_ok(arg, 4, false)) return master ? -EFAULT : -ENOTTY;
        p->locked = *(int *)arg != 0;
        return 0;
    case TIOCGPTLCK_:
        if (!master || !lx_ok(arg, 4, true)) return master ? -EFAULT : -ENOTTY;
        *(int *)arg = p->locked;
        return 0;
    case TIOCSCTTY_:
        if (!master && p->pgrp == 0) p->pgrp = current->pgid;
        return 0;
    case TIOCNOTTY_:
    case TIOCPKT_:
        return 0;
    case TIOCGPGRP_:
        if (!lx_ok(arg, 4, true)) return -EFAULT;
        *(int *)arg = p->pgrp ? p->pgrp : current->pgid;
        return 0;
    case TIOCSPGRP_:
        if (!lx_ok(arg, 4, false)) return -EFAULT;
        p->pgrp = *(int *)arg;
        return 0;
    case TIOCGSID_:
        if (!lx_ok(arg, 4, true)) return -EFAULT;
        *(int *)arg = p->pgrp ? p->pgrp : current->pgid;
        return 0;
    case FIONREAD_:
        if (!lx_ok(arg, 4, true)) return -EFAULT;
        *(int *)arg = (int)(master ? ring_n(&p->out) : ring_n(&p->in));
        return 0;
    case TIOCOUTQ_:
        if (!lx_ok(arg, 4, true)) return -EFAULT;
        *(int *)arg = (int)(master ? ring_n(&p->in) : ring_n(&p->out));
        return 0;
    case FIONBIO_:
        if (!lx_ok(arg, 4, false)) return -EFAULT;
        if (*(int *)arg) f->flags |= O_NONBLOCK; else f->flags &= ~O_NONBLOCK;
        return 0;
    case TCFLSH_:
        p->in.r = p->in.w; p->linelen = 0; p->out.r = p->out.w;
        wakeup(p);
        return 0;
    }
    return -ENOTTY;
}
