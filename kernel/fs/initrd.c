/* Unpacks the ustar initrd (a GRUB module) into the ramfs. */
#include "fs.h"
#include "mm.h"
#include "lib.h"

struct tar_header {
    char name[100];
    char mode[8];
    char uid[8];
    char gid[8];
    char size[12];
    char mtime[12];
    char chksum[8];
    char typeflag;
    char linkname[100];
    char magic[6];
    char version[2];
    char uname[32];
    char gname[32];
    char devmajor[8];
    char devminor[8];
    char prefix[155];
    char pad[12];
};

static uint64_t octal(const char *s, size_t n)
{
    uint64_t v = 0;
    for (size_t i = 0; i < n && s[i]; i++) {
        if (s[i] >= '0' && s[i] <= '7')
            v = v * 8 + (uint64_t)(s[i] - '0');
        else if (s[i] != ' ')
            break;
    }
    return v;
}

/* `phys` is the module's physical address (0: keep the module). The unpacked
 * files are copies on the kernel heap, so every module page already consumed is
 * returned to the PMM as we go: a 350 MB payload costs ~350 MB, not 700 MB. */
void initrd_load(const void *data, size_t len, uint64_t phys, uint32_t *nfiles, uint32_t *ndirs)
{
    uint64_t freed = phys ? ALIGN_UP(phys, PAGE_SIZE) : 0;
    const uint8_t *base = data;
    size_t off = 0;
    *nfiles = *ndirs = 0;

    while (off + 512 <= len) {
        const struct tar_header *h = (const struct tar_header *)(base + off);
        if (!h->name[0])
            break;
        if (memcmp(h->magic, "ustar", 5) != 0) {
            kprintf("initrd: bad header at offset %lu\n", (unsigned long)off);
            break;
        }
        uint64_t size = octal(h->size, sizeof h->size);
        uint32_t perm = (uint32_t)octal(h->mode, sizeof h->mode) & 0777;
        if (off + 512 + size > len)
            break;

        char raw[PATH_MAX];
        size_t p = 0;
        size_t pl = strnlen(h->prefix, sizeof h->prefix);
        size_t nl = strnlen(h->name, sizeof h->name);
        if (pl + nl + 2 < sizeof raw) {
            if (pl) {
                memcpy(raw, h->prefix, pl);
                p = pl;
                raw[p++] = '/';
            }
            memcpy(raw + p, h->name, nl);
            raw[p + nl] = 0;

            const char *s = raw;
            while (s[0] == '.' && s[1] == '/')
                s += 2;
            while (*s == '/')
                s++;
            char path[PATH_MAX];
            path[0] = '/';
            strlcpy(path + 1, s, sizeof path - 1);
            size_t L = strlen(path);
            while (L > 1 && path[L - 1] == '/')
                path[--L] = 0;

            if (strcmp(path, "/") != 0 && strcmp(path, "/.") != 0) {
                if (h->typeflag == '5') {
                    if (vfs_mkdir_p(path) == 0)
                        (*ndirs)++;
                } else if (h->typeflag == '2') {
                    char parent[PATH_MAX], target[101];
                    memcpy(target, h->linkname, 100);
                    target[100] = 0;
                    strlcpy(parent, path, sizeof parent);
                    char *sl = strrchr(parent, '/');
                    if (sl && sl != parent) {
                        *sl = 0;
                        vfs_mkdir_p(parent);
                    }
                    if (vfs_symlink(target, path) == 0)
                        (*nfiles)++;
                } else if (h->typeflag == '0' || h->typeflag == 0) {
                    char parent[PATH_MAX];
                    strlcpy(parent, path, sizeof parent);
                    char *sl = strrchr(parent, '/');
                    if (sl && sl != parent) {
                        *sl = 0;
                        vfs_mkdir_p(parent);
                    }
                    int err = 0;
                    struct inode *i = vfs_create(path, S_IFREG | (perm ? perm : 0644), NULL, &err);
                    if (i && size) {
                        i->data = kmalloc(size);
                        if (i->data) {
                            memcpy(i->data, base + off + 512, size);
                            i->size = i->cap = size;
                        }
                    }
                    if (i)
                        (*nfiles)++;
                    else
                        kprintf("initrd: cannot create %s (%d)\n", path, err);
                }
            }
        }
        off += 512 + ALIGN_UP(size, 512);
        if (phys) {
            uint64_t upto = ALIGN_DOWN(phys + off, PAGE_SIZE);
            for (; freed < upto; freed += PAGE_SIZE)
                pmm_free(freed);
        }
    }
    if (phys) {   /* the tail: trailing zero blocks and padding */
        uint64_t upto = ALIGN_DOWN(phys + len, PAGE_SIZE);
        for (; freed < upto; freed += PAGE_SIZE)
            pmm_free(freed);
    }
}
