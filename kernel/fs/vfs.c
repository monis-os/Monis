/* ramfs: an in-memory hierarchical file system, the root of Monis. */
#include "fs.h"
#include "net.h"
#include "mm.h"
#include "lib.h"
#include "sched.h"
#include "drivers.h"

#define MAX_FILE_SIZE (64ULL << 20)

static struct inode *root;
static uint32_t next_ino = 1;
static uint64_t generation;

uint64_t vfs_generation(void)
{
    return generation;
}

static struct inode *inode_new(const char *name, uint32_t mode)
{
    struct inode *i = kzalloc(sizeof *i);
    if (!i)
        return NULL;
    i->ino = next_ino++;
    i->mode = mode;
    strlcpy(i->name, name, sizeof i->name);
    i->mtime = rtc_now();
    return i;
}

static void inode_free(struct inode *i)
{
    if (i->shm)
        shm_unref(i->shm);
    pagecache_invalidate(i);
    kfree(i->data);
    kfree(i);
}

static void dir_insert(struct inode *dir, struct inode *child)
{
    child->parent = dir;
    struct inode **pp = &dir->children;
    while (*pp && strcmp((*pp)->name, child->name) < 0)
        pp = &(*pp)->next;
    child->next = *pp;
    *pp = child;
    dir->mtime = rtc_now();
}

static void dir_remove(struct inode *dir, struct inode *child)
{
    for (struct inode **pp = &dir->children; *pp; pp = &(*pp)->next) {
        if (*pp == child) {
            *pp = child->next;
            break;
        }
    }
    child->next = NULL;
    child->parent = NULL;
    dir->mtime = rtc_now();
}

static struct inode *dir_find(struct inode *dir, const char *name)
{
    for (struct inode *c = dir->children; c; c = c->next)
        if (!strcmp(c->name, name))
            return c;
    return NULL;
}

void vfs_init(void)
{
    root = inode_new("", S_IFDIR | 0755);
    if (!root)
        panic("VFS: cannot allocate the root directory");
    root->parent = root;
}

struct inode *vfs_root(void)
{
    return root;
}

static struct inode *start_dir(const char *path)
{
    if (path[0] == '/')
        return root;
    if (current && current->fs && current->fs->cwd)
        return current->fs->cwd;
    return root;
}

/* Copies the next path component into name; returns its length, 0 at the end, -1 if too long. */
static int next_comp(const char **p, char *name)
{
    const char *s = *p;
    while (*s == '/')
        s++;
    int n = 0;
    while (s[n] && s[n] != '/')
        n++;
    if (n > NAME_MAX)
        return -1;
    memcpy(name, s, (size_t)n);
    name[n] = 0;
    *p = s + n;
    return n;
}

/* Path walk. Symlinks are followed in every non-final component, and in the
 * final one when follow_last (or a trailing slash) says so; at most 40
 * expansions (K_ELOOP past that). A relative link target is resolved from the
 * directory that contains the link, an absolute one from the root. */
static struct inode *walk(const char *path0, bool follow_last, int *err)
{
    if (!path0[0]) {
        *err = -ENOENT;
        return NULL;
    }
    char buf[PATH_MAX], tmp[PATH_MAX];
    strlcpy(buf, path0, sizeof buf);
    struct inode *cur = start_dir(buf);
    const char *p = buf;
    char name[NAME_MAX + 1];
    int n, links = 0;
    while ((n = next_comp(&p, name)) != 0) {
        if (n < 0) {
            *err = -ENAMETOOLONG;
            return NULL;
        }
        if (!S_ISDIR(cur->mode)) {
            *err = -ENOTDIR;
            return NULL;
        }
        if (!strcmp(name, "."))
            continue;
        if (!strcmp(name, "..")) {
            cur = cur->parent;
            continue;
        }
        struct inode *c = dir_find(cur, name);
        if (!c) {
            *err = -ENOENT;
            return NULL;
        }
        if (S_ISLNK(c->mode)) {
            const char *q = p;
            while (*q == '/')
                q++;
            bool more = *q != 0 || *p == '/';
            if (more || follow_last) {
                if (++links > 40) {
                    *err = -K_ELOOP;
                    return NULL;
                }
                if (!c->data || !c->size) {
                    *err = -ENOENT;
                    return NULL;
                }
                int w = ksnprintf(tmp, sizeof tmp, "%s%s", (const char *)c->data, p);
                if (w < 0 || (size_t)w >= sizeof tmp) {
                    *err = -ENAMETOOLONG;
                    return NULL;
                }
                memcpy(buf, tmp, (size_t)w + 1);
                p = buf;
                if (buf[0] == '/')
                    cur = root;
                continue;
            }
        }
        cur = c;
    }
    size_t len = strlen(buf);
    if (len && buf[len - 1] == '/' && !S_ISDIR(cur->mode)) {
        *err = -ENOTDIR;
        return NULL;
    }
    return cur;
}

struct inode *vfs_lookup(const char *path, int *err)
{
    return walk(path, true, err);
}

struct inode *vfs_lookup_nofollow(const char *path, int *err)
{
    return walk(path, false, err);
}

int vfs_symlink(const char *target, const char *linkpath)
{
    size_t l = strlen(target);
    if (!l)
        return -ENOENT;
    if (l >= PATH_MAX)
        return -ENAMETOOLONG;
    int err = 0;
    struct inode *i = vfs_create(linkpath, S_IFLNK | 0777, NULL, &err);
    if (!i)
        return err;
    i->data = kmalloc(l + 1);
    if (!i->data) {
        vfs_unlink(linkpath);
        return -ENOMEM;
    }
    memcpy(i->data, target, l + 1);
    i->size = l;
    i->cap = l + 1;
    return 0;
}

int vfs_readlink(const struct inode *i, char *buf, size_t n)
{
    if (!S_ISLNK(i->mode))
        return -EINVAL;
    if (n > i->size)
        n = i->size;
    memcpy(buf, i->data, n);
    return (int)n;
}

/* Resolves the directory part of path and copies the final component to leaf. */
static struct inode *lookup_parent(const char *path, char *leaf, int *err)
{
    size_t len = strlen(path);
    while (len > 1 && path[len - 1] == '/')
        len--;
    if (len == 0) {
        *err = -ENOENT;
        return NULL;
    }
    if (len >= PATH_MAX) {
        *err = -ENAMETOOLONG;
        return NULL;
    }
    char buf[PATH_MAX];
    memcpy(buf, path, len);
    buf[len] = 0;

    struct inode *dir;
    const char *name;
    char *slash = strrchr(buf, '/');
    if (!slash) {
        dir = start_dir(buf);
        name = buf;
    } else {
        name = slash + 1;
        if (slash == buf) {
            dir = root;
        } else {
            *slash = 0;
            dir = vfs_lookup(buf, err);
            if (!dir)
                return NULL;
        }
    }
    if (!S_ISDIR(dir->mode)) {
        *err = -ENOTDIR;
        return NULL;
    }
    size_t nl = strlen(name);
    if (nl == 0 || !strcmp(name, ".") || !strcmp(name, "..")) {
        *err = -EEXIST;
        return NULL;
    }
    if (nl > NAME_MAX) {
        *err = -ENAMETOOLONG;
        return NULL;
    }
    memcpy(leaf, name, nl + 1);
    return dir;
}

struct inode *vfs_create(const char *path, uint32_t mode, const struct dev_ops *dev, int *err)
{
    char leaf[NAME_MAX + 1];
    struct inode *dir = lookup_parent(path, leaf, err);
    if (!dir)
        return NULL;
    if (dir_find(dir, leaf)) {
        *err = -EEXIST;
        return NULL;
    }
    struct inode *i = inode_new(leaf, mode);
    if (!i) {
        *err = -ENOMEM;
        return NULL;
    }
    i->dev = dev;
    if (dir->shmdir && S_ISREG(mode)) {
        i->shm = shm_new(0);
        if (!i->shm) {
            inode_free(i);
            *err = -ENOMEM;
            return NULL;
        }
    }
    dir_insert(dir, i);
    generation++;
    return i;
}

int vfs_mkdir(const char *path)
{
    int err = 0;
    return vfs_create(path, S_IFDIR | 0755, NULL, &err) ? 0 : err;
}

int vfs_mkdir_p(const char *path)
{
    char buf[PATH_MAX];
    strlcpy(buf, path, sizeof buf);
    for (char *p = buf + 1;; p++) {
        if (*p == '/' || *p == 0) {
            char saved = *p;
            *p = 0;
            int err = 0;
            struct inode *i = vfs_lookup(buf, &err);
            if (!i) {
                int r = vfs_mkdir(buf);
                if (r < 0)
                    return r;
            } else if (!S_ISDIR(i->mode)) {
                return -ENOTDIR;
            }
            *p = saved;
            if (!saved)
                break;
        }
    }
    return 0;
}

int vfs_unlink(const char *path)
{
    int err = 0;
    struct inode *i = vfs_lookup_nofollow(path, &err);
    if (!i)
        return err;
    if (i == root)
        return -EBUSY;
    if (S_ISCHR(i->mode))
        return -EPERM;
    if (S_ISDIR(i->mode)) {
        if (i->children)
            return -ENOTEMPTY;
        for (struct task *t = task_list; t; t = t->next)
            if (t->fs && t->fs->cwd == i)
                return -EBUSY;
    }
    dir_remove(i->parent, i);
    if (i->open_count > 0)
        i->unlinked = true;
    else
        inode_free(i);
    generation++;
    return 0;
}

int vfs_rename(const char *oldpath, const char *newpath)
{
    int err = 0;
    struct inode *src = vfs_lookup_nofollow(oldpath, &err);
    if (!src)
        return err;
    if (src == root)
        return -EBUSY;
    if (S_ISCHR(src->mode))
        return -EPERM;
    char leaf[NAME_MAX + 1];
    struct inode *dir = lookup_parent(newpath, leaf, &err);
    if (!dir)
        return err;
    for (struct inode *a = dir;; a = a->parent) {
        if (a == src)
            return -EINVAL;              /* cannot move a directory into itself */
        if (a == root)
            break;
    }
    struct inode *dst = dir_find(dir, leaf);
    if (dst == src)
        return 0;
    if (dst) {
        if (S_ISDIR(dst->mode))
            return -EISDIR;
        if (S_ISDIR(src->mode))
            return -ENOTDIR;
        if (S_ISCHR(dst->mode))
            return -EPERM;
        dir_remove(dir, dst);
        if (dst->open_count > 0)
            dst->unlinked = true;
        else
            inode_free(dst);
    }
    dir_remove(src->parent, src);
    strlcpy(src->name, leaf, sizeof src->name);
    dir_insert(dir, src);
    generation++;
    return 0;
}

struct file *vfs_open(const char *path, int flags, int *err)
{
    bool nofollow = flags & 0x20000;        /* O_NOFOLLOW (Linux numbering) */
    struct inode *i = nofollow ? vfs_lookup_nofollow(path, err) : vfs_lookup(path, err);
    if (i && nofollow && S_ISLNK(i->mode)) {
        *err = -K_ELOOP;
        return NULL;
    }
    if (!i) {
        if (!(flags & O_CREAT) || *err != -ENOENT)
            return NULL;
        i = vfs_create(path, S_IFREG | 0644, NULL, err);
        if (!i)
            return NULL;
    } else if ((flags & O_CREAT) && (flags & O_EXCL)) {
        *err = -EEXIST;
        return NULL;
    }
    if (((i->mode & S_IFMT) == S_IFSOCK)) {
        *err = -6;                          /* ENXIO: open() of a socket inode */
        return NULL;
    }
    int acc = flags & O_ACCMODE;
    if (S_ISDIR(i->mode) && acc != O_RDONLY) {
        *err = -EISDIR;
        return NULL;
    }
    if ((flags & O_DIRECTORY) && !S_ISDIR(i->mode)) {
        *err = -ENOTDIR;
        return NULL;
    }
    if ((flags & O_TRUNC) && S_ISREG(i->mode) && acc != O_RDONLY) {
        if (i->shm)
            shm_resize(i->shm, 0);
        pagecache_invalidate(i);
        i->lz = NULL;
        i->size = 0;
        i->mtime = rtc_now();
        generation++;
    }
    struct file *f = kzalloc(sizeof *f);
    if (!f) {
        *err = -ENOMEM;
        return NULL;
    }
    f->ino = i;
    f->flags = flags;
    f->refs = 1;
    i->open_count++;
    return f;
}

int vfs_write_file(const char *path, const void *data, size_t n)
{
    int err = 0;
    struct file *f = vfs_open(path, O_WRONLY | O_CREAT | O_TRUNC, &err);
    if (!f)
        return err;
    ssize_t w = vfs_write(f, data, n);
    file_close(f);
    return w < 0 ? (int)w : 0;
}

ssize_t vfs_read(struct file *f, void *buf, size_t n)
{
    if (f->fops)
        return f->fops->read ? f->fops->read(f, buf, n) : -EINVAL;
    if (f->sock)
    {
        sock_set_fnb(f->sock, f->flags & O_NONBLOCK);
        return sock_recvfrom(f->sock, buf, n, NULL);
    }
    if (f->pipe)
        return f->pipe_write ? -EBADF : pipe_read(f->pipe, buf, n, f->flags & O_NONBLOCK);
    struct inode *i = f->ino;
    if (i->dev)
        return i->dev->read ? i->dev->read(f, buf, n) : -EINVAL;
    if (S_ISDIR(i->mode))
        return -EISDIR;
    if (i->shm) {
        ssize_t r = shm_read(i->shm, f->off, buf, n);
        if (r > 0)
            f->off += (uint64_t)r;
        return r;
    }
    if (f->off >= i->size)
        return 0;
    if (n > i->size - f->off)
        n = i->size - f->off;
    if (i->lz) {
        ssize_t r = inode_read_at(i, f->off, buf, n);
        if (r > 0)
            f->off += (uint64_t)r;
        return r;
    }
    memcpy(buf, i->data + f->off, n);
    f->off += n;
    return (ssize_t)n;
}

/* Bytes of a regular file's contents, wherever they live. Lazy files go through the page cache. */
ssize_t inode_read_at(struct inode *i, uint64_t off, void *buf, size_t n)
{
    if (off >= i->size)
        return 0;
    if (n > i->size - off)
        n = i->size - off;
    if (!i->lz) {
        memcpy(buf, i->data + off, n);
        return (ssize_t)n;
    }
    uint8_t *out = buf;
    size_t done = 0;
    while (done < n) {
        uint64_t pos = off + done;
        uint64_t fr = pagecache_get(i, pos / PAGE_SIZE);
        if (!fr)
            return done ? (ssize_t)done : -EIO;
        size_t po = (size_t)(pos % PAGE_SIZE);
        size_t c = MIN((size_t)PAGE_SIZE - po, n - done);
        memcpy(out + done, (uint8_t *)P2V(fr) + po, c);
        done += c;
    }
    return (ssize_t)n;
}

int inode_materialize(struct inode *i)
{
    if (!i->lz)
        return 0;
    uint8_t *d = kmalloc(i->size ? i->size : 1);
    if (!d)
        return -ENOMEM;
    int r = i->lz->read(i->lz, i->lz_off, d, i->size);
    if (r < 0) {
        kfree(d);
        return r;
    }
    pagecache_invalidate(i);
    i->data = d;
    i->cap = i->size;
    i->lz = NULL;
    return 0;
}

ssize_t vfs_write(struct file *f, const void *buf, size_t n)
{
    if (f->fops)
        return f->fops->write ? f->fops->write(f, buf, n) : -EINVAL;
    if (f->sock)
    {
        sock_set_fnb(f->sock, f->flags & O_NONBLOCK);
        return sock_sendto(f->sock, buf, n, NULL);
    }
    if (f->pipe)
        return f->pipe_write ? pipe_write(f->pipe, buf, n, f->flags & O_NONBLOCK) : -EBADF;
    struct inode *i = f->ino;
    if (i->parent && !strcmp(i->parent->name, "proc")) {
        if (!strcmp(i->name, "cast") && !(n > 0 && ((const char *)buf)[0] == '#')) {
            extern int cast_handle_command(const char *cmd, size_t len);
            cast_handle_command((const char *)buf, n);
            return (ssize_t)n;
        }
        if (!strcmp(i->name, "displays") && !(n > 0 && ((const char *)buf)[0] == '#')) {
            extern int display_manager_handle_command(const char *cmd, size_t len);
            display_manager_handle_command((const char *)buf, n);
            return (ssize_t)n;
        }
    }
    if (i->dev)
        return i->dev->write ? i->dev->write(f, buf, n) : -EINVAL;
    if (S_ISDIR(i->mode))
        return -EISDIR;
    if (i->shm) {
        if (f->flags & O_APPEND)
            f->off = i->shm->size;
        ssize_t r = shm_write(i->shm, f->off, buf, n);
        if (r > 0)
            f->off += (uint64_t)r;
        return r;
    }
    if (i->lz && inode_materialize(i) < 0)
        return -ENOSPC;
    if (f->flags & O_APPEND)
        f->off = i->size;
    uint64_t end = f->off + n;
    if (end > MAX_FILE_SIZE)
        return -EFBIG;
    if (end > i->cap) {
        uint64_t cap = MAX(end, MAX(i->cap * 2, 256));
        uint8_t *d = krealloc(i->data, cap);
        if (!d)
            return -ENOSPC;
        i->data = d;
        i->cap = cap;
    }
    if (f->off > i->size)
        memset(i->data + i->size, 0, f->off - i->size);
    pagecache_invalidate(i);
    memcpy(i->data + f->off, buf, n);
    f->off = end;
    if (end > i->size)
        i->size = end;
    i->mtime = rtc_now();
    generation++;
    return (ssize_t)n;
}

int vfs_readdir(struct file *f, struct dirent *d)
{
    if (!f->ino || !S_ISDIR(f->ino->mode))
        return -ENOTDIR;
    struct inode *dir = f->ino, *e;
    const char *name;
    if (f->off == 0) {
        e = dir;
        name = ".";
    } else if (f->off == 1) {
        e = dir->parent ? dir->parent : dir;
        name = "..";
    } else {
        e = dir->children;
        for (uint64_t k = 2; e && k < f->off; k++)
            e = e->next;
        if (!e)
            return 0;
        name = e->name;
    }
    memset(d, 0, sizeof *d);
    d->d_ino = e->ino;
    d->d_type = S_ISDIR(e->mode) ? DT_DIR : S_ISCHR(e->mode) ? DT_CHR : S_ISLNK(e->mode) ? DT_LNK : DT_REG;
    strlcpy(d->d_name, name, sizeof d->d_name);
    f->off++;
    return 1;
}

int64_t vfs_seek(struct file *f, int64_t off, int whence)
{
    if (f->fops && !f->fops->size)
        return -ESPIPE;
    if (f->pipe || f->sock || (f->ino && f->ino->dev))
        return -ESPIPE;
    int64_t base;
    if (whence == SEEK_SET)
        base = 0;
    else if (whence == SEEK_CUR)
        base = (int64_t)f->off;
    else if (whence == SEEK_END)
        base = f->fops ? (int64_t)f->fops->size(f) : (int64_t)f->ino->size;
    else
        return -EINVAL;
    int64_t pos = base + off;
    if (pos < 0)
        return -EINVAL;
    f->off = (uint64_t)pos;
    return pos;
}

void vfs_stat(const struct inode *i, struct stat *st)
{
    memset(st, 0, sizeof *st);
    st->st_ino = i->ino;
    st->st_mode = i->mode;
    st->st_nlink = 1;
    if (S_ISDIR(i->mode)) {
        uint64_t n = 0;
        for (struct inode *c = i->children; c; c = c->next)
            n++;
        st->st_size = n;
    } else {
        st->st_size = i->shm ? i->shm->size : i->size;
    }
    st->st_mtime = i->mtime;
}

int vfs_getpath(const struct inode *i, char *buf, size_t n)
{
    char tmp[PATH_MAX];
    size_t pos = PATH_MAX - 1;
    tmp[pos] = 0;
    if (i == root) {
        tmp[--pos] = '/';
    } else {
        for (const struct inode *c = i; c != root; c = c->parent) {
            if (!c)
                return -ENOENT;
            size_t l = strlen(c->name);
            if (l + 1 > pos)
                return -ENAMETOOLONG;
            pos -= l;
            memcpy(tmp + pos, c->name, l);
            tmp[--pos] = '/';
        }
    }
    size_t len = PATH_MAX - 1 - pos;
    if (len + 1 > n)
        return -ERANGE;
    memcpy(buf, tmp + pos, len + 1);
    return (int)len;
}

static void count_tree(const struct inode *d, uint32_t *files, uint32_t *dirs, uint64_t *bytes)
{
    for (const struct inode *c = d->children; c; c = c->next) {
        if (S_ISDIR(c->mode)) {
            (*dirs)++;
            count_tree(c, files, dirs, bytes);
        } else if (S_ISREG(c->mode)) {
            (*files)++;
            *bytes += c->size;
        }
    }
}

void vfs_counts(uint32_t *files, uint32_t *dirs, uint64_t *bytes)
{
    *files = *dirs = 0;
    *bytes = 0;
    count_tree(root, files, dirs, bytes);
}

struct file *file_dup(struct file *f)
{
    __atomic_add_fetch(&f->refs, 1, __ATOMIC_ACQ_REL);
    return f;
}

/* ftruncate() of a regular file or /dev/shm file. */
int vfs_truncate(struct inode *i, uint64_t size)
{
    if (!S_ISREG(i->mode))
        return -EINVAL;
    if (i->shm)
        return shm_resize(i->shm, size);
    if (size > MAX_FILE_SIZE)
        return -EFBIG;
    if (i->lz && inode_materialize(i) < 0)
        return -ENOSPC;
    if (size > i->cap) {
        uint8_t *d = krealloc(i->data, size);
        if (!d)
            return -ENOSPC;
        i->data = d;
        i->cap = size;
    }
    pagecache_invalidate(i);
    if (size > i->size)
        memset(i->data + i->size, 0, size - i->size);
    i->size = size;
    i->mtime = rtc_now();
    generation++;
    return 0;
}

void vfs_iref(struct inode *i)
{
    i->open_count++;
}

void vfs_iput(struct inode *i)
{
    if (--i->open_count == 0 && i->unlinked)
        inode_free(i);
}

void file_close(struct file *f)
{
    if (__atomic_sub_fetch(&f->refs, 1, __ATOMIC_ACQ_REL) > 0)
        return;
    if (f->fops && f->fops->release)
        f->fops->release(f);
    if (f->pipe)
        pipe_close(f->pipe, f->pipe_write);
    if (f->sock)
        sock_close(f->sock);
    if (f->ino) {
        struct inode *i = f->ino;
        if (--i->open_count == 0 && i->unlinked)
            inode_free(i);
    }
    kfree(f);
}
