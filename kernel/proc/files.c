/* struct files (fd table) and struct fs_info (cwd/umask): refcounted so
 * CLONE_FILES/CLONE_FS threads can share them (WP-195, Stage 3). fork()
 * always copies (files_fork/fs_fork, same behaviour as before this file
 * existed); clone() with the CLONE_FILES/CLONE_FS flags instead shares the
 * same struct via files_ref/fs_ref. */
#include "sched.h"
#include "mm.h"
#include "fs.h"
#include "lib.h"

struct files *files_new(void)
{
    struct files *f = kzalloc(sizeof *f);
    if (!f)
        return NULL;
    f->users = 1;
    return f;
}

struct files *files_fork(struct files *src)
{
    struct files *f = kzalloc(sizeof *f);
    if (!f)
        return NULL;
    uint64_t fl = spin_lock_irqsave(&src->lock);
    memcpy(f->cloexec, src->cloexec, sizeof f->cloexec);
    f->users = 1;
    for (int i = 0; i < MAX_FDS; i++)
        if (src->fds[i])
            f->fds[i] = file_dup(src->fds[i]);
    spin_unlock_irqrestore(&src->lock, fl);
    return f;
}

void files_ref(struct files *f)
{
    if (f)
        __atomic_add_fetch(&f->users, 1, __ATOMIC_ACQ_REL);
}

void files_unref(struct files *f)
{
    if (!f)
        return;
    if (__atomic_sub_fetch(&f->users, 1, __ATOMIC_ACQ_REL) > 0)
        return;
    for (int i = 0; i < MAX_FDS; i++) {
        if (f->fds[i]) {
            file_close(f->fds[i]);
            f->fds[i] = NULL;
        }
    }
    kfree(f);
}

struct fs_info *fs_new(struct inode *cwd)
{
    struct fs_info *fs = kzalloc(sizeof *fs);
    if (!fs)
        return NULL;
    fs->cwd = cwd;
    fs->users = 1;
    return fs;
}

struct fs_info *fs_fork(struct fs_info *src)
{
    struct fs_info *fs = kzalloc(sizeof *fs);
    if (!fs)
        return NULL;
    fs->cwd = src->cwd;
    fs->umask = src->umask;
    fs->users = 1;
    return fs;
}

void fs_ref(struct fs_info *fs)
{
    if (fs)
        fs->users++;
}

void fs_unref(struct fs_info *fs)
{
    if (!fs)
        return;
    if (--fs->users > 0)
        return;
    kfree(fs);
}
