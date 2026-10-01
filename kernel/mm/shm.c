/* Shared memory objects (WP-203 step 4): a refcounted array of physical page
 * frames shared by memfd files, /dev/shm files and MAP_SHARED|MAP_ANONYMOUS
 * mappings. A MAP_SHARED VMA references the object; a fault maps the object's
 * page directly (PTE_SHM, never COW); fork shares those PTEs as they are;
 * munmap/exit drop the mapping's frame reference and the VMA's object reference. */
#include "mm.h"
#include "lib.h"
#include "monis/abi.h"

#define SHM_MAX (1ULL << 30)   /* sparse: frames are allocated on first touch (foot asks for 512 MiB pools) */

struct shm *shm_new(uint64_t size)
{
    if (size > SHM_MAX)
        return NULL;
    struct shm *s = kzalloc(sizeof *s);
    if (!s)
        return NULL;
    s->refs = 1;
    if (size && shm_resize(s, size) < 0) {
        kfree(s);
        return NULL;
    }
    return s;
}

void shm_ref(struct shm *s)
{
    s->refs++;
}

void shm_unref(struct shm *s)
{
    if (--s->refs > 0)
        return;
    for (uint64_t i = 0; i < s->ncap; i++)
        if (s->frames[i])
            page_unref(s->frames[i]);
    kfree(s->frames);
    kfree(s);
}

int shm_resize(struct shm *s, uint64_t size)
{
    if (size > SHM_MAX)
        return -EFBIG;
    uint64_t np = (size + PAGE_SIZE - 1) / PAGE_SIZE;
    if (np > s->ncap) {
        uint64_t *nf = krealloc(s->frames, np * sizeof(uint64_t));
        if (!nf)
            return -ENOMEM;
        memset(nf + s->ncap, 0, (np - s->ncap) * sizeof(uint64_t));
        s->frames = nf;
        s->ncap = np;
    } else {
        for (uint64_t i = np; i < s->ncap; i++)
            if (s->frames[i]) {
                page_unref(s->frames[i]);
                s->frames[i] = 0;
            }
        /* zero the tail of the last kept page so a later grow reads zeros */
        if (size < s->size && (size & (PAGE_SIZE - 1)) && s->frames[size / PAGE_SIZE])
            memset((uint8_t *)P2V(s->frames[size / PAGE_SIZE]) + (size & (PAGE_SIZE - 1)), 0,
                   PAGE_SIZE - (size & (PAGE_SIZE - 1)));
    }
    s->size = size;
    return 0;
}

uint64_t shm_frame(struct shm *s, uint64_t idx)
{
    if (idx >= s->ncap)
        return 0;
    if (!s->frames[idx])
        s->frames[idx] = pmm_alloc_zero();
    return s->frames[idx];
}

ssize_t shm_read(struct shm *s, uint64_t off, void *buf, size_t n)
{
    if (off >= s->size)
        return 0;
    if (n > s->size - off)
        n = s->size - off;
    size_t done = 0;
    while (done < n) {
        uint64_t pos = off + done, idx = pos / PAGE_SIZE, po = pos & (PAGE_SIZE - 1);
        size_t c = PAGE_SIZE - po;
        if (c > n - done)
            c = n - done;
        if (s->frames[idx])
            memcpy((uint8_t *)buf + done, (uint8_t *)P2V(s->frames[idx]) + po, c);
        else
            memset((uint8_t *)buf + done, 0, c);
        done += c;
    }
    return (ssize_t)n;
}

ssize_t shm_write(struct shm *s, uint64_t off, const void *buf, size_t n)
{
    if (off + n > s->size) {
        int e = shm_resize(s, off + n);
        if (e < 0)
            return e;
    }
    size_t done = 0;
    while (done < n) {
        uint64_t pos = off + done, idx = pos / PAGE_SIZE, po = pos & (PAGE_SIZE - 1);
        size_t c = PAGE_SIZE - po;
        if (c > n - done)
            c = n - done;
        uint64_t fr = shm_frame(s, idx);
        if (!fr)
            return done ? (ssize_t)done : -ENOMEM;
        memcpy((uint8_t *)P2V(fr) + po, (const uint8_t *)buf + done, c);
        done += c;
    }
    return (ssize_t)n;
}
