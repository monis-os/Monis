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
    int sleepers;              /* WP-310: tasks blocked in pipe_read/pipe_write (fast path bails if > 0) */
    bool polled;               /* WP-310: sticky, set by pipe_poll(): poll/epoll watchers need slow-path wakeups */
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
        /* WP-310: register as a sleeper under the lock and re-check, so a BKL-free fast writer either sees us
         * (and takes the slow path, which needs the BKL we hold until we sleep) or wrote before our re-check. */
        fl = spin_lock_irqsave(&p->lock);
        if (p->count > 0 || p->writers == 0) {
            spin_unlock_irqrestore(&p->lock, fl);
            continue;
        }
        p->sleepers++;
        spin_unlock_irqrestore(&p->lock, fl);
        sleep_on(p);
        fl = spin_lock_irqsave(&p->lock);
        p->sleepers--;
        spin_unlock_irqrestore(&p->lock, fl);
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
            fl = spin_lock_irqsave(&p->lock);
            if (p->count < PIPE_SIZE || p->readers == 0) {
                spin_unlock_irqrestore(&p->lock, fl);
                continue;
            }
            p->sleepers++;
            spin_unlock_irqrestore(&p->lock, fl);
            sleep_on(p);
            fl = spin_lock_irqsave(&p->lock);
            p->sleepers--;
            spin_unlock_irqrestore(&p->lock, fl);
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

/* WP-310 (SMP Stage 3d): Lock-free (no-BKL) fast path for buffered pipe reads and writes.
 * Lock order: mm->lock -> files->lock -> pipe->lock. */
bool pipe_rw_fast(struct task *t, int fd, uint64_t ubuf, size_t n, bool is_write, ssize_t *ret_out)
{
    if (!t || !t->mm || !t->files || fd < 0 || fd >= MAX_FDS || n > 16384)
        return false;
    if (ubuf >= USER_TOP || n > USER_TOP - ubuf)
        return false;

    uint64_t mfl = mm_lock(t->mm);
    if (n > 0) {
        uint64_t need = PTE_P | PTE_U | (is_write ? 0 : PTE_W);
        for (uint64_t p = ALIGN_DOWN(ubuf, PAGE_SIZE); p < ubuf + n; p += PAGE_SIZE) {
            uint64_t e = vmm_query(t->mm->pml4, p);
            if ((e & need) != need) {
                mm_unlock(t->mm, mfl);
                return false;
            }
        }
    }

    uint64_t ffl = spin_lock_irqsave(&t->files->lock);
    struct file *f = t->files->fds[fd];
    if (!f || !f->pipe || f->pipe_write != is_write || f->ino || f->sock || f->fops) {
        spin_unlock_irqrestore(&t->files->lock, ffl);
        mm_unlock(t->mm, mfl);
        return false;
    }
    if ((f->flags & O_ACCMODE) == (is_write ? O_RDONLY : O_WRONLY)) {
        spin_unlock_irqrestore(&t->files->lock, ffl);
        mm_unlock(t->mm, mfl);
        return false;
    }

    struct pipe *p = f->pipe;
    bool nonblock = (f->flags & O_NONBLOCK) != 0;
    uint64_t pfl = spin_lock_irqsave(&p->lock);
    if (p->sleepers > 0 || p->polled || __atomic_load_n(&poll_sleepers, __ATOMIC_ACQUIRE) > 0) {
        spin_unlock_irqrestore(&p->lock, pfl);
        spin_unlock_irqrestore(&t->files->lock, ffl);
        mm_unlock(t->mm, mfl);
        return false;
    }

    if (!is_write) {
        if (n == 0) {
            spin_unlock_irqrestore(&p->lock, pfl);
            spin_unlock_irqrestore(&t->files->lock, ffl);
            mm_unlock(t->mm, mfl);
            *ret_out = 0;
            __atomic_fetch_add(&st_fast_pipes, 1, __ATOMIC_RELAXED);
            return true;
        }
        if (p->count > 0) {
            uint8_t *out = (uint8_t *)ubuf;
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
            spin_unlock_irqrestore(&p->lock, pfl);
            spin_unlock_irqrestore(&t->files->lock, ffl);
            mm_unlock(t->mm, mfl);
            *ret_out = (ssize_t)done;
            __atomic_fetch_add(&st_fast_pipes, 1, __ATOMIC_RELAXED);
            return true;
        }
        if (p->writers == 0) {
            spin_unlock_irqrestore(&p->lock, pfl);
            spin_unlock_irqrestore(&t->files->lock, ffl);
            mm_unlock(t->mm, mfl);
            *ret_out = 0;
            __atomic_fetch_add(&st_fast_pipes, 1, __ATOMIC_RELAXED);
            return true;
        }
        if (nonblock) {
            spin_unlock_irqrestore(&p->lock, pfl);
            spin_unlock_irqrestore(&t->files->lock, ffl);
            mm_unlock(t->mm, mfl);
            *ret_out = -EAGAIN;
            __atomic_fetch_add(&st_fast_pipes, 1, __ATOMIC_RELAXED);
            return true;
        }
    } else {
        if (p->readers == 0) {
            spin_unlock_irqrestore(&p->lock, pfl);
            spin_unlock_irqrestore(&t->files->lock, ffl);
            mm_unlock(t->mm, mfl);
            return false;                              /* let slow path deliver SIGPIPE */
        }
        if (n == 0) {
            spin_unlock_irqrestore(&p->lock, pfl);
            spin_unlock_irqrestore(&t->files->lock, ffl);
            mm_unlock(t->mm, mfl);
            *ret_out = 0;
            __atomic_fetch_add(&st_fast_pipes, 1, __ATOMIC_RELAXED);
            return true;
        }
        if (p->count + n <= PIPE_SIZE) {
            const uint8_t *in = (const uint8_t *)ubuf;
            size_t done = 0;
            while (done < n) {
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
            spin_unlock_irqrestore(&p->lock, pfl);
            spin_unlock_irqrestore(&t->files->lock, ffl);
            mm_unlock(t->mm, mfl);
            *ret_out = (ssize_t)done;
            __atomic_fetch_add(&st_fast_pipes, 1, __ATOMIC_RELAXED);
            return true;
        }
        if (p->count == PIPE_SIZE && nonblock) {
            spin_unlock_irqrestore(&p->lock, pfl);
            spin_unlock_irqrestore(&t->files->lock, ffl);
            mm_unlock(t->mm, mfl);
            *ret_out = -EAGAIN;
            __atomic_fetch_add(&st_fast_pipes, 1, __ATOMIC_RELAXED);
            return true;
        }
    }

    spin_unlock_irqrestore(&p->lock, pfl);
    spin_unlock_irqrestore(&t->files->lock, ffl);
    mm_unlock(t->mm, mfl);
    return false;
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
    p->polled = true;          /* WP-310: from now on every read/write takes the slow path and wakes pollers */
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
