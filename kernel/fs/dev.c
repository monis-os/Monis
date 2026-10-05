/* Character devices under /dev. */
#include "fs.h"
#include "drivers.h"
#include "lib.h"
#include "arch.h"
#include "tty.h"
#include "audio.h"

static uint64_t rng_state = 0x9E3779B97F4A7C15ULL;

static ssize_t null_read(struct file *f, void *buf, size_t n)         { return 0; }
static ssize_t null_write(struct file *f, const void *buf, size_t n)  { return (ssize_t)n; }

static ssize_t zero_read(struct file *f, void *buf, size_t n)
{
    memset(buf, 0, n);
    return (ssize_t)n;
}

static ssize_t random_read(struct file *f, void *buf, size_t n)
{
    uint8_t *p = buf;
    for (size_t i = 0; i < n; i++) {
        rng_state ^= rdtsc();
        rng_state ^= rng_state << 13;
        rng_state ^= rng_state >> 7;
        rng_state ^= rng_state << 17;
        p[i] = (uint8_t)(rng_state >> 24);
    }
    return (ssize_t)n;
}

static ssize_t kmsg_read(struct file *f, void *buf, size_t n)
{
    size_t r = klog_read(buf, f->off, n);
    f->off += r;
    return (ssize_t)r;
}

static ssize_t kmsg_write(struct file *f, const void *buf, size_t n)
{
    kprintf("%.*s", (int)n, (const char *)buf);
    return (ssize_t)n;
}

static const struct dev_ops tty_ops    = { tty_read, tty_write, tty_ioctl, tty_poll };
static const struct dev_ops null_ops   = { null_read, null_write, NULL, NULL };
static const struct dev_ops zero_ops   = { zero_read, null_write, NULL, NULL };
static const struct dev_ops random_ops = { random_read, null_write, NULL, NULL };
static const struct dev_ops kmsg_ops   = { kmsg_read, kmsg_write, NULL, NULL };

void dev_init(void)
{
    int err = 0;
    vfs_mkdir("/dev");
    vfs_create("/dev/tty", S_IFCHR | 0666, &tty_ops, &err);
    vfs_create("/dev/console", S_IFCHR | 0600, &tty_ops, &err);
    vfs_create("/dev/null", S_IFCHR | 0666, &null_ops, &err);
    vfs_create("/dev/zero", S_IFCHR | 0666, &zero_ops, &err);
    vfs_create("/dev/random", S_IFCHR | 0666, &random_ops, &err);
    vfs_create("/dev/urandom", S_IFCHR | 0666, &random_ops, &err);
    if (vfs_mkdir("/dev/shm") == 0) {
        struct inode *shmdir = vfs_lookup("/dev/shm", &err);
        if (shmdir)
            shmdir->shmdir = true;
    }
    vfs_create("/dev/kmsg", S_IFCHR | 0644, &kmsg_ops, &err);
    snd_dev_init();
    rng_state ^= rdtsc();
}
