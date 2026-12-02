/* mmap/munmap emulation: Monis has no mmap syscall and no MMU-level page
 * remapping in userspace, so a read-only file mapping (MAP_PRIVATE or
 * MAP_SHARED -- both faked identically, a malloc'd copy of the file's
 * bytes) is faked as malloc + pread, and munmap frees the buffer for
 * tracked mappings. MAP_SHARED is safe to fake the same way as
 * MAP_PRIVATE here because it is only ever accepted read-only (PROT_WRITE
 * is rejected below), so there is no writer whose changes would need to
 * be visible to other mappers. Added for WP-161 (NetSurf's file:// fetcher,
 * content/fetchers/file.c, mmaps the whole file MAP_SHARED|PROT_READ).
 * Anything else (writable, anonymous) fails cleanly. */
#include <sys/mman.h>
#include <stdlib.h>
#include <unistd.h>
#include <errno.h>

#define MAX_MAPPINGS 64

struct mapping {
    void *addr;
    size_t length;
    int used;
};

static struct mapping mappings[MAX_MAPPINGS];

void *mmap(void *addr, size_t length, int prot, int flags, int fd, off_t offset)
{
    (void)addr;

    if (fd < 0 || length == 0) {
        errno = EINVAL;
        return MAP_FAILED;
    }
    if ((prot & PROT_WRITE) || !(prot & PROT_READ) ||
        !((flags & MAP_PRIVATE) || (flags & MAP_SHARED))) {
        errno = ENOSYS;
        return MAP_FAILED;
    }

    void *buf = malloc(length);
    if (!buf) {
        errno = ENOMEM;
        return MAP_FAILED;
    }

    ssize_t got = pread(fd, buf, length, offset);
    if (got < 0) {
        free(buf);
        return MAP_FAILED;
    }
    if ((size_t)got < length) {
        /* Short read past EOF: zero-fill the remainder like a real mmap. */
        for (size_t i = (size_t)got; i < length; i++)
            ((char *)buf)[i] = 0;
    }

    int slot = -1;
    for (int i = 0; i < MAX_MAPPINGS; i++) {
        if (!mappings[i].used) { slot = i; break; }
    }
    if (slot < 0) {
        /* Out of tracking slots: still hand back usable memory, but munmap
         * on it will fail since we can't tell it apart from an unmapped
         * pointer. Better than failing the whole mapping. */
        return buf;
    }
    mappings[slot].addr = buf;
    mappings[slot].length = length;
    mappings[slot].used = 1;
    return buf;
}

int munmap(void *addr, size_t length)
{
    (void)length;
    if (addr == MAP_FAILED || !addr) {
        errno = EINVAL;
        return -1;
    }
    for (int i = 0; i < MAX_MAPPINGS; i++) {
        if (mappings[i].used && mappings[i].addr == addr) {
            free(addr);
            mappings[i].used = 0;
            return 0;
        }
    }
    /* Not a tracked mapping (e.g. tracking table was full): free it anyway
     * since mmap() only ever returns malloc'd buffers. */
    free(addr);
    return 0;
}
