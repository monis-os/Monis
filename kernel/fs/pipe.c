/* Anonymous pipes: a 64 KiB ring buffer with blocking reads and writes. */
#include "fs.h"
#include "mm.h"
#include "sched.h"
#include "lib.h"
#include "smp.h"

#define PIPE_SIZE 65536

struct pipe {
    uint8_t buf[PIPE_SIZE];
    uint32_t rpos, count;
    int readers, writers;
    spinlock_t lock;
};

int pipe_create(struct file **rd, struct file **wr)
{
    struct pipe *p = kzalloc(sizeof *p);
    struct file *r = kzalloc(sizeof *r);
    struct file *w = kzalloc(sizeof *w);
    if (!p || !r || !w) {
        kfree(p);
        kfree(r);
        kfree(w);
        return -ENOMEM;
    }
    p->readers = p->writers = 1;
    r->pipe = w->pipe = p;
    r->refs = w->refs = 1;
    r->flags = O_RDONLY;
    w->flags = O_WRONLY;
    w->pipe_write = true;
    *rd = r;
    *wr = w;
    return 0;
}

ssize_t pipe_read(struct pipe *p, void *buf, size_t n, bool nonblock)
{
    for (;;) {
        uint64_t fl = spin_lock_irqsave(&p->lock);
        if (p->count > 0) {
            uint8_t *out = buf;
            size_t done = 0;
            while (done < n && p->count) {
                size_t chunk = n - done;
                if (chunk > p->count)
                    chunk = p->count;
                if (chunk > PIPE_SIZE - p->rpos)
                    chunk = PIPE_SIZE - p->rpos;
                memcpy(out + done, p->buf + p->rpos, chunk);
                p->rpos = (p->rpos + (uint32_t)chunk) % PIPE_SIZE;
                p->count -= (uint32_t)chunk;
                done += chunk;
            }
            spin_unlock_irqrestore(&p->lock, fl);
            wakeup(p);
            return (ssize_t)done;
        }
        int writers = p->writers;
        spin_unlock_irqrestore(&p->lock, fl);
        if (writers == 0)
            return 0;
        if (nonblock)
            return -EAGAIN;
        if (current->killed)
            return -EINTR;
        if (signal_check_interrupt())
            return -EINTR;
        sleep_on(p);
    }
}

ssize_t pipe_write(struct pipe *p, const void *buf, size_t n, bool nonblock)
{
    const uint8_t *in = buf;
    size_t done = 0;
    while (done < n) {
        uint64_t fl = spin_lock_irqsave(&p->lock);
        if (p->readers == 0) {
            spin_unlock_irqrestore(&p->lock, fl);
            return done ? (ssize_t)done : -EPIPE;
        }
        if (p->count == PIPE_SIZE) {
            spin_unlock_irqrestore(&p->lock, fl);
            if (nonblock) {
                wakeup(p);
                return done ? (ssize_t)done : -EAGAIN;
            }
            wakeup(p);
            if (current->killed)
                return done ? (ssize_t)done : -EINTR;
            if (signal_check_interrupt_ret(done ? (ssize_t)done : -EINTR))
                return done ? (ssize_t)done : -EINTR;
            sleep_on(p);
            continue;
        }
        while (done < n && p->count < PIPE_SIZE) {
            uint32_t wpos = (p->rpos + p->count) % PIPE_SIZE;
            size_t chunk = n - done;
            if (chunk > PIPE_SIZE - p->count)
                chunk = PIPE_SIZE - p->count;
            if (chunk > PIPE_SIZE - wpos)
                chunk = PIPE_SIZE - wpos;
            memcpy(p->buf + wpos, in + done, chunk);
            p->count += (uint32_t)chunk;
            done += chunk;
        }
        spin_unlock_irqrestore(&p->lock, fl);
    }
    wakeup(p);
    return (ssize_t)done;
}

/* bytes a read would return right now without blocking */
size_t pipe_avail(struct pipe *p)
{
    uint64_t fl = spin_lock_irqsave(&p->lock);
    size_t c = p->count;
    spin_unlock_irqrestore(&p->lock, fl);
    return c;
}

uint32_t pipe_poll(struct pipe *p, bool write_end)
{
    uint64_t fl = spin_lock_irqsave(&p->lock);
    uint32_t m = 0;
    if (!write_end) {
        if (p->count)
            m |= K_POLLIN;
        if (p->writers == 0)
            m |= K_POLLHUP;
    } else {
        if (p->count < PIPE_SIZE)
            m |= K_POLLOUT;
        if (p->readers == 0)
            m |= K_POLLERR;
    }
    spin_unlock_irqrestore(&p->lock, fl);
    return m;
}

void pipe_close(struct pipe *p, bool write_end)
{
    uint64_t fl = spin_lock_irqsave(&p->lock);
    if (write_end)
        p->writers--;
    else
        p->readers--;
    bool empty = (p->readers == 0 && p->writers == 0);
    spin_unlock_irqrestore(&p->lock, fl);
    wakeup(p);
    if (empty)
        kfree(p);
}
