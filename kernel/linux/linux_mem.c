/* memfd, ftruncate, mremap and file seals for the Linux personality (WP-203 step 4). */
#include "arch.h"
#include "lib.h"
#include "sched.h"
#include "fs.h"
#include "mm.h"
#include "linux.h"
#include "linux_abi.h"
#include "linux_ext.h"
#include "monis/abi.h"

#define lok lx_ok

#define F_SEAL_SEAL   0x1
#define F_SEAL_SHRINK 0x2
#define F_SEAL_GROW   0x4
#define F_SEAL_WRITE  0x8
#define F_SEAL_FUTURE_WRITE 0x10

struct memfd {
    struct shm *shm;
};

static ssize_t mf_read(struct file *f, void *buf, size_t n)
{
    struct memfd *m = f->priv;
    ssize_t r = shm_read(m->shm, f->off, buf, n);
    if (r > 0)
        f->off += (uint64_t)r;
    return r;
}

static ssize_t mf_write(struct file *f, const void *buf, size_t n)
{
    struct memfd *m = f->priv;
    if (m->shm->seals & (F_SEAL_WRITE | F_SEAL_FUTURE_WRITE))
        return -EPERM;
    if (f->off + n > m->shm->size && (m->shm->seals & F_SEAL_GROW))
        return -EPERM;
    ssize_t r = shm_write(m->shm, f->off, buf, n);
    if (r > 0)
        f->off += (uint64_t)r;
    return r;
}

static uint64_t mf_size(struct file *f)
{
    return ((struct memfd *)f->priv)->shm->size;
}

static struct shm *mf_get_shm(struct file *f)
{
    return ((struct memfd *)f->priv)->shm;
}

static void mf_release(struct file *f)
{
    struct memfd *m = f->priv;
    shm_unref(m->shm);
    kfree(m);
}

static const struct fops memfd_fops = { mf_read, mf_write, NULL, mf_release, S_IFREG, mf_size, mf_get_shm };

static int64_t do_ftruncate(struct file *f, uint64_t len)
{
    if ((int64_t)len < 0)
        return -EINVAL;
    if (f->fops == &memfd_fops) {
        struct shm *s = ((struct memfd *)f->priv)->shm;
        if (len < s->size && (s->seals & F_SEAL_SHRINK))
            return -EPERM;
        if (len > s->size && (s->seals & F_SEAL_GROW))
            return -EPERM;
        if (s->seals & F_SEAL_WRITE)
            return -EPERM;
        return shm_resize(s, len);
    }
    if (f->ino && S_ISREG(f->ino->mode)) {
        if ((f->flags & O_ACCMODE) == O_RDONLY)
            return -EINVAL;
        return vfs_truncate(f->ino, len);
    }
    return -EINVAL;
}

int lx_fcntl_ext(struct file *f, uint64_t cmd, uint64_t arg)
{
    if (cmd == 1033 || cmd == 1034) {       /* F_ADD_SEALS / F_GET_SEALS */
        if (f->fops != &memfd_fops)
            return -EINVAL;
        struct shm *s = ((struct memfd *)f->priv)->shm;
        if (cmd == 1034)
            return (int)s->seals;
        if (s->seals & F_SEAL_SEAL)
            return -EPERM;
        s->seals |= (uint32_t)arg & 0x1f;
        return 0;
    }
    return -EINVAL;
}

int64_t lx_mremap(uint64_t old, uint64_t oldlen, uint64_t newlen, uint64_t flags, uint64_t newaddr)
{
    (void)newaddr;
    if ((old & (PAGE_SIZE - 1)) || !oldlen || !newlen || (flags & ~1ULL))
        return -EINVAL;
    oldlen = ALIGN_UP(oldlen, PAGE_SIZE);
    newlen = ALIGN_UP(newlen, PAGE_SIZE);
    uint64_t fl = mm_lock(current->mm);
    struct vma *v = vma_find(current, old);
    if (!v || old + oldlen > v->end) {
        mm_unlock(current->mm, fl);
        return -EFAULT;
    }
    if (newlen == oldlen) {
        mm_unlock(current->mm, fl);
        return (int64_t)old;
    }
    if (newlen < oldlen) {
        vma_remove_range(current, old + newlen, old + oldlen);
        mm_unlock(current->mm, fl);
        return (int64_t)old;
    }
    uint64_t grow_end = old + newlen;
    if (old + oldlen == v->end && grow_end < USER_TOP && !vma_overlaps(current, v->end, grow_end)) {
        v->end = grow_end;
        mm_unlock(current->mm, fl);
        return (int64_t)old;
    }
    if (!(flags & 1)) {
        mm_unlock(current->mm, fl);
        return -ENOMEM;
    }
    uint64_t na = vma_find_gap_topdown(current, LINUX_MMAP_TOP, newlen);
    if (!na) {
        mm_unlock(current->mm, fl);
        return -ENOMEM;
    }
    uint32_t prot = v->prot, vflags = v->flags;
    struct inode *ino = v->ino;
    struct shm *shm = v->shm;
    uint64_t voff = (ino || shm) ? v->off + (old - v->start) : 0;
    struct vma *nv = vma_insert(current, na, na + newlen, prot, vflags, ino, voff);
    if (!nv) {
        mm_unlock(current->mm, fl);
        return -ENOMEM;
    }
    nv->shm = shm;
    if (shm)
        shm_ref(shm);
    uint64_t pml4 = current->mm->pml4;
    for (uint64_t va = old; va < old + oldlen; va += PAGE_SIZE) {
        uint64_t e = vmm_query(pml4, va);
        if (!(e & PTE_P))
            continue;
        vmm_unmap(pml4, va);
        vmm_map(pml4, na + (va - old), e & PTE_ADDR, e & ~(PTE_ADDR | PTE_P));
    }
    vma_remove_range(current, old, old + oldlen);
    mm_unlock(current->mm, fl);
    return (int64_t)na;
}

bool lx_mem_syscall(struct regs *r, int64_t *ret)
{
    uint64_t n = r->rax, a1 = r->rdi, a2 = r->rsi, a3 = r->rdx;
    switch (n) {
    case 319: {     /* memfd_create(name, flags) */
        char nm[PATH_MAX];
        int e = lx_copy_path(nm, a1);
        if (e) { *ret = e; return true; }
        if (a2 & ~3ULL) { *ret = -EINVAL; return true; }
        struct memfd *m = kzalloc(sizeof *m);
        struct file *f = kzalloc(sizeof *f);
        if (m)
            m->shm = shm_new(0);
        if (!m || !f || !m->shm) {
            if (m && m->shm)
                shm_unref(m->shm);
            kfree(m);
            kfree(f);
            *ret = -ENOMEM;
            return true;
        }
        if (!(a2 & 2))
            m->shm->seals = F_SEAL_SEAL;
        f->fops = &memfd_fops;
        f->priv = m;
        f->refs = 1;
        f->flags = O_RDWR;
        *ret = lx_install_fd(f, a2 & 1);
        return true;
    }
    case 77: {      /* ftruncate(fd, len) */
        struct file *f = lx_getf(a1);
        *ret = f ? do_ftruncate(f, a2) : -EBADF;
        if (f) file_close(f);
        return true;
    }
    case 76: {      /* truncate(path, len) */
        char p[PATH_MAX];
        int e = lx_copy_path(p, a1);
        if (e) { *ret = e; return true; }
        struct inode *i = lx_lookup(p, &e);
        *ret = i ? vfs_truncate(i, a2) : e;
        return true;
    }
    case 285: {     /* fallocate(fd, mode, offset, len): mode 0 = grow to offset+len */
        struct file *f = lx_getf(a1);
        if (!f) { *ret = -EBADF; return true; }
        uint64_t sz = f->fops && f->fops->size ? f->fops->size(f) : (f->ino ? (f->ino->shm ? f->ino->shm->size : f->ino->size) : 0);
        *ret = (a3 + r->r10 > sz) ? do_ftruncate(f, a3 + r->r10) : 0;
        file_close(f);
        return true;
    }
    default:
        return false;
    }
}

int monis_prime_export_shm(struct shm *shm, int cloexec)
{
    if (!shm)
        return -EINVAL;
    struct memfd *m = kzalloc(sizeof *m);
    struct file *f = kzalloc(sizeof *f);
    if (!m || !f) {
        kfree(m);
        kfree(f);
        return -ENOMEM;
    }
    shm_ref(shm);
    m->shm = shm;
    f->fops = &memfd_fops;
    f->priv = m;
    f->refs = 1;
    f->flags = O_RDWR;
    int fd = lx_install_fd(f, cloexec ? 1 : 0);
    if (fd < 0) {
        shm_unref(shm);
        kfree(m);
        kfree(f);
    }
    return fd;
}

struct shm *monis_prime_import_fd(int fd)
{
    struct file *f = lx_getf(fd);
    if (!f)
        return NULL;
    struct shm *s = (f->fops && f->fops->get_shm) ? f->fops->get_shm(f) : NULL;
    if (s)
        shm_ref(s);
    file_close(f);
    return s;
}
