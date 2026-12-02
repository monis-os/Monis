/* Readiness core (WP-203, M4 prerequisites): file_poll() reports a file's
 * readiness; poll/select/epoll waiters sleep on poll_chan and are woken by
 * wakeup() of any channel (kernel/proc/sched.c), so every state change that
 * already wakes a blocked reader also re-checks the pollers. Also implements
 * the poll-able special files: eventfd, timerfd and epoll. */
#include "fs.h"
#include "mm.h"
#include "lib.h"
#include "sched.h"
#include "arch.h"
#include "net.h"

uint32_t file_poll(struct file *f)
{
    if (f->fops)
        return f->fops->poll ? f->fops->poll(f) : (K_POLLIN | K_POLLOUT);
    if (f->pipe)
        return pipe_poll(f->pipe, f->pipe_write);
    if (f->sock)
        return sock_poll(f->sock);             /* real readiness (WP-208) */
    if (f->ino && f->ino->dev && f->ino->dev->poll)
        return f->ino->dev->poll(f);
    return K_POLLIN | K_POLLOUT;
}

volatile uint32_t poll_sleepers;

/* Sleep until something changed (or the deadline passes). 0 = woke up,
 * 1 = deadline already passed, <0 = -EINTR (signal or kill). */
int poll_block(uint64_t deadline)
{
    if (deadline && timer_ticks() >= deadline)
        return 1;
    if (current->killed)
        return -EINTR;
    if (signal_check_interrupt_ret2(-EINTR, false))
        return -EINTR;
    current->wake_tick = deadline;
    __atomic_fetch_add(&poll_sleepers, 1, __ATOMIC_ACQ_REL);
    sleep_on(&poll_chan);
    __atomic_fetch_sub(&poll_sleepers, 1, __ATOMIC_ACQ_REL);
    current->wake_tick = 0;
    return 0;
}

/* ---------------- eventfd ---------------- */
#define EFD_SEMAPHORE 1
#define EFD_NONBLOCK  0x800

struct evfd {
    uint64_t cnt;
    bool sem;
};

static ssize_t ev_read(struct file *f, void *buf, size_t n)
{
    struct evfd *e = f->priv;
    if (n < 8)
        return -EINVAL;
    while (e->cnt == 0) {
        if (f->flags & EFD_NONBLOCK)
            return -EAGAIN;
        if (current->killed)
            return -EINTR;
        if (signal_check_interrupt())
            return -EINTR;
        sleep_on(e);
    }
    uint64_t v;
    if (e->sem) {
        v = 1;
        e->cnt--;
    } else {
        v = e->cnt;
        e->cnt = 0;
    }
    memcpy(buf, &v, 8);
    wakeup(e);
    return 8;
}

static ssize_t ev_write(struct file *f, const void *buf, size_t n)
{
    struct evfd *e = f->priv;
    if (n < 8)
        return -EINVAL;
    uint64_t v;
    memcpy(&v, buf, 8);
    if (v == ~0ULL)
        return -EINVAL;
    while (e->cnt > 0xfffffffffffffffeULL - v) {
        if (f->flags & EFD_NONBLOCK)
            return -EAGAIN;
        if (current->killed)
            return -EINTR;
        if (signal_check_interrupt())
            return -EINTR;
        sleep_on(e);
    }
    e->cnt += v;
    wakeup(e);
    return 8;
}

static uint32_t ev_poll(struct file *f)
{
    struct evfd *e = f->priv;
    uint32_t m = 0;
    if (e->cnt)
        m |= K_POLLIN;
    if (e->cnt < 0xfffffffffffffffeULL)
        m |= K_POLLOUT;
    return m;
}

static void ev_release(struct file *f)
{
    kfree(f->priv);
}

const struct fops eventfd_fops = { ev_read, ev_write, ev_poll, ev_release, S_IFREG, NULL, NULL };

static struct file *special_file(const struct fops *ops, void *priv, int flags)
{
    struct file *f = kzalloc(sizeof *f);
    if (!f)
        return NULL;
    f->fops = ops;
    f->priv = priv;
    f->refs = 1;
    f->flags = O_RDWR | (flags & O_NONBLOCK);
    return f;
}

int eventfd_make(unsigned initval, int flags, struct file **out)
{
    struct evfd *e = kzalloc(sizeof *e);
    if (!e)
        return -ENOMEM;
    e->cnt = initval;
    e->sem = flags & EFD_SEMAPHORE;
    *out = special_file(&eventfd_fops, e, flags);
    if (!*out) {
        kfree(e);
        return -ENOMEM;
    }
    return 0;
}

/* ---------------- timerfd ----------------
 * All clocks share the uptime-in-ms base this kernel's clock_gettime uses. */
struct tfd {
    struct tfd *next;
    uint64_t exp;           /* expirations not yet read */
    uint64_t next_ms;       /* absolute deadline, 0 = disarmed */
    uint64_t interval_ms;
};

static struct tfd *tfd_list;

static bool tfd_update(struct tfd *t, uint64_t now)
{
    if (!t->next_ms || now < t->next_ms)
        return false;
    if (t->interval_ms) {
        uint64_t k = 1 + (now - t->next_ms) / t->interval_ms;
        t->exp += k;
        t->next_ms += k * t->interval_ms;
    } else {
        t->exp++;
        t->next_ms = 0;
    }
    return true;
}

void timerfd_tick(uint64_t now)
{
    for (struct tfd *t = tfd_list; t; t = t->next)
        if (tfd_update(t, now))
            wakeup(t);
}

static ssize_t tfd_read(struct file *f, void *buf, size_t n)
{
    struct tfd *t = f->priv;
    if (n < 8)
        return -EINVAL;
    for (;;) {
        tfd_update(t, timer_ticks());
        if (t->exp)
            break;
        if (f->flags & O_NONBLOCK)
            return -EAGAIN;
        if (current->killed)
            return -EINTR;
        if (signal_check_interrupt())
            return -EINTR;
        current->wake_tick = t->next_ms;
        sleep_on(t);
        current->wake_tick = 0;
    }
    memcpy(buf, &t->exp, 8);
    t->exp = 0;
    return 8;
}

static uint32_t tfd_poll(struct file *f)
{
    struct tfd *t = f->priv;
    tfd_update(t, timer_ticks());
    return t->exp ? K_POLLIN : 0;
}

static void tfd_release(struct file *f)
{
    struct tfd *t = f->priv;
    for (struct tfd **pp = &tfd_list; *pp; pp = &(*pp)->next)
        if (*pp == t) {
            *pp = t->next;
            break;
        }
    kfree(t);
}

const struct fops timerfd_fops = { tfd_read, NULL, tfd_poll, tfd_release, S_IFREG, NULL, NULL };

int timerfd_make(int clock, int flags, struct file **out)
{
    struct tfd *t = kzalloc(sizeof *t);
    if (!t)
        return -ENOMEM;
    struct file *f = special_file(&timerfd_fops, t, flags);
    if (!f) {
        kfree(t);
        return -ENOMEM;
    }
    f->flags = O_RDONLY | (flags & O_NONBLOCK);
    t->next = tfd_list;
    tfd_list = t;
    *out = f;
    return 0;
}

int timerfd_get(struct file *f, uint64_t *value_ms, uint64_t *interval_ms)
{
    if (f->fops != &timerfd_fops)
        return -EINVAL;
    struct tfd *t = f->priv;
    uint64_t now = timer_ticks();
    tfd_update(t, now);
    *value_ms = t->next_ms ? (t->next_ms > now ? t->next_ms - now : 1) : 0;
    *interval_ms = t->interval_ms;
    return 0;
}

/* value 0 disarms. `flags` bit 0 = TFD_TIMER_ABSTIME (value is an absolute uptime ms). */
int timerfd_settime(struct file *f, int flags, uint64_t value_ms, uint64_t interval_ms, uint64_t *old_value_ms, uint64_t *old_interval_ms)
{
    if (f->fops != &timerfd_fops)
        return -EINVAL;
    struct tfd *t = f->priv;
    uint64_t now = timer_ticks();
    tfd_update(t, now);
    if (old_value_ms)
        *old_value_ms = t->next_ms ? (t->next_ms > now ? t->next_ms - now : 1) : 0;
    if (old_interval_ms)
        *old_interval_ms = t->interval_ms;
    t->exp = 0;
    t->interval_ms = interval_ms;
    if (!value_ms)
        t->next_ms = 0;
    else
        t->next_ms = (flags & 1) ? (value_ms ? value_ms : 1) : now + value_ms;
    if (t->next_ms && interval_ms == 0 && t->next_ms <= now && (flags & 1))
        t->next_ms = now;       /* absolute time already in the past: fire at once */
    wakeup(t);
    return 0;
}

/* ---------------- epoll ---------------- */
#define EPOLLET      (1u << 31)
#define EPOLLONESHOT (1u << 30)

struct epitem {
    struct epitem *next;
    int fd;
    struct file *f;           /* NOT referenced: validated against the fd table at wait time */
    uint32_t events;
    uint64_t data;
    uint32_t last;            /* EPOLLET: bits reported/seen at the previous scan */
    bool disabled;            /* EPOLLONESHOT fired */
};

struct epoll {
    struct epitem *items;
};

struct __attribute__((packed)) epoll_event_k {
    uint32_t events;
    uint64_t data;
};

static uint32_t ep_scan_item(struct epitem *it)
{
    uint32_t st = file_poll(it->f);
    uint32_t rev = st & (it->events | K_POLLERR | K_POLLHUP);
    if (it->disabled)
        return 0;
    if (it->events & EPOLLET) {
        uint32_t fresh = rev & ~it->last;
        it->last = rev;
        return fresh;
    }
    return rev;
}

static int ep_collect(struct epoll *ep, struct epoll_event_k *out, int max)
{
    int n = 0;
    struct epitem **pp = &ep->items;
    while (*pp) {
        struct epitem *it = *pp;
        uint64_t fl = spin_lock_irqsave(&current->files->lock);
        bool dead = it->fd < 0 || it->fd >= MAX_FDS || current->files->fds[it->fd] != it->f;
        spin_unlock_irqrestore(&current->files->lock, fl);
        if (dead) {
            *pp = it->next;            /* the fd was closed: Linux drops the registration */
            file_close(it->f);
            kfree(it);
            continue;
        }
        if (n < max) {
            uint32_t rev = ep_scan_item(it);
            if (rev) {
                out[n].events = rev;
                out[n].data = it->data;
                n++;
                if (it->events & EPOLLONESHOT)
                    it->disabled = true;
            }
        }
        pp = &(*pp)->next;
    }
    return n;
}

static uint32_t ep_poll(struct file *f)
{
    struct epoll *ep = f->priv;
    for (struct epitem *it = ep->items; it; it = it->next)
        if (!it->disabled && (file_poll(it->f) & (it->events | K_POLLERR | K_POLLHUP)))
            return K_POLLIN;
    return 0;
}

static void ep_release(struct file *f)
{
    struct epoll *ep = f->priv;
    while (ep->items) {
        struct epitem *it = ep->items;
        ep->items = it->next;
        file_close(it->f);
        kfree(it);
    }
    kfree(ep);
}

const struct fops epoll_fops = { NULL, NULL, ep_poll, ep_release, S_IFREG, NULL, NULL };

int epoll_make(int flags, struct file **out)
{
    struct epoll *ep = kzalloc(sizeof *ep);
    if (!ep)
        return -ENOMEM;
    *out = special_file(&epoll_fops, ep, 0);
    if (!*out) {
        kfree(ep);
        return -ENOMEM;
    }
    return 0;
}

int epoll_ctl_op(struct file *epf, int op, int fd, struct file *target, uint32_t events, uint64_t data)
{
    if (epf->fops != &epoll_fops || target == epf)
        return -EINVAL;
    struct epoll *ep = epf->priv;
    struct epitem **pp = &ep->items;
    while (*pp && !((*pp)->fd == fd && (*pp)->f == target))
        pp = &(*pp)->next;
    struct epitem *it = *pp;
    if (op == 1) {                          /* EPOLL_CTL_ADD */
        if (it)
            return -EEXIST;
        it = kzalloc(sizeof *it);
        if (!it)
            return -ENOMEM;
        it->fd = fd;
        it->f = file_dup(target);
        it->events = events;
        it->data = data;
        it->next = ep->items;
        ep->items = it;
        wakeup(&poll_chan);
        return 0;
    }
    if (!it)
        return -ENOENT;
    if (op == 2) {                          /* EPOLL_CTL_DEL */
        *pp = it->next;
        file_close(it->f);
        kfree(it);
        return 0;
    }
    if (op == 3) {                          /* EPOLL_CTL_MOD */
        it->events = events;
        it->data = data;
        it->last = 0;
        it->disabled = false;
        wakeup(&poll_chan);
        return 0;
    }
    return -EINVAL;
}

/* timeout_ms < 0: forever; 0: don't block. */
int epoll_wait_op(struct file *epf, void *out, int max, int64_t timeout_ms)
{
    if (epf->fops != &epoll_fops || max <= 0)
        return -EINVAL;
    struct epoll *ep = epf->priv;
    uint64_t deadline = timeout_ms > 0 ? timer_ticks() + (uint64_t)timeout_ms : 0;
    for (;;) {
        int n = ep_collect(ep, out, max);
        if (n || timeout_ms == 0)
            return n;
        int r = poll_block(deadline);
        if (r < 0)
            return r;
        if (r == 1)
            return 0;
    }
}
