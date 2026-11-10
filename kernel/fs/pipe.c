/* Anonymous pipes: a 64 KiB ring buffer with blocking reads and writes. */
#include "fs.h"
#include "mm.h"
#include "sched.h"
#include "lib.h"

#define PIPE_SIZE 65536

struct pipe {
    uint8_t buf[PIPE_SIZE];
    uint32_t rpos, count;
    int readers, writers;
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
    while (p->count == 0) {
        if (p->writers == 0)
            return 0;
        if (nonblock)
            return -EAGAIN;
        if (current->killed)
            return -EINTR;
        if (signal_check_interrupt())
            return -EINTR;
        sleep_on(p);
    }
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
    wakeup(p);
    return (ssize_t)done;
}

ssize_t pipe_write(struct pipe *p, const void *buf, size_t n, bool nonblock)
{
    const uint8_t *in = buf;
    size_t done = 0;
    while (done < n) {
        if (p->readers == 0)
            return done ? (ssize_t)done : -EPIPE;
        if (p->count == PIPE_SIZE) {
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
    }
    wakeup(p);
    return (ssize_t)done;
}

/* bytes a read would return right now without blocking */
size_t pipe_avail(struct pipe *p)
{
    return p->count;
}

uint32_t pipe_poll(struct pipe *p, bool write_end)
{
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
    return m;
}

void pipe_close(struct pipe *p, bool write_end)
{
    if (write_end)
        p->writers--;
    else
        p->readers--;
    wakeup(p);
    if (p->readers == 0 && p->writers == 0)
        kfree(p);
}
