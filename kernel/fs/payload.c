/* The read-only payload image (WP-216): Firefox, the CJK font and other big files that are not
 * needed to reach the desktop. Built by scripts/mkpayload.py. It is mounted into the ramfs as
 * lazy inodes (kernel/fs/vfs.c, kernel/mm/pagecache.c): nothing is copied at boot, file pages
 * are read from the medium when first touched (ELF segments of libxul are paged in on demand).
 *
 * Where it lives:
 *   - a GRUB module called "payload" (ISO, VM, UEFI): used straight from module memory;
 *   - otherwise a partition of type 0x7E on a block device (the boot USB stick, read through
 *     the EHCI/mass-storage driver), accepted only if it starts with the pack header.
 * Nothing here ever writes to a disk.
 *
 * Image layout (all little endian, every section 4 KiB aligned):
 *   0x0000  header: "MONPAYLD", u32 version(1), u32 nent, u64 dir_off, u64 dir_len, u64 total
 *   dir_off directory blob: nent * struct pl_ent, then the NUL-terminated strings
 *   ...     file data, each file starts on a 4 KiB boundary
 */
#include "fs.h"
#include "blk.h"
#include "mm.h"
#include "lib.h"
#include "multiboot2.h"
#include "hw.h"
#include "usb.h"

#define PL_PART_TYPE 0x7E
#define PL_MAGIC     "MONPAYLD"
#define PL_HDR_SIZE  4096
#define PL_MAX_DIR   (16u << 20)

struct pl_hdr {
    char magic[8];
    uint32_t version, nent;
    uint64_t dir_off, dir_len, total;
};

struct pl_ent {
    uint32_t path_off, mode;      /* path_off: string in the directory blob; mode: S_IF* | perms */
    uint64_t size;                /* file size; symlink: target length */
    uint64_t data_off;            /* file: byte offset in the image; symlink: target string offset in the blob */
};

struct pl_src {
    struct lazy_src ls;
    uint64_t base;                /* module: physical address of the image */
    uint64_t total;               /* image length in bytes */
    struct partition part;        /* partition source */
    bool from_module;
};

static struct pl_src src;
static bool mounted;
extern struct bootinfo bootinfo;

static int mod_read(const struct lazy_src *s, uint64_t off, void *buf, size_t n)
{
    const struct pl_src *p = (const struct pl_src *)s;
    if (off + n > p->total)
        return -EIO;
    memcpy(buf, (const uint8_t *)P2V(p->base) + off, n);
    return 0;
}

static int part_src_read(const struct lazy_src *s, uint64_t off, void *buf, size_t n)
{
    const struct pl_src *p = (const struct pl_src *)s;
    if (off + n > p->total)
        return -EIO;
    uint8_t *out = buf;
    uint8_t sec[512];
    while (n) {
        uint64_t lba = off / 512;
        size_t skip = (size_t)(off % 512);
        if (!skip && n >= 512) {
            uint32_t cnt = (uint32_t)MIN(n / 512, (size_t)240);       /* up to 120 KiB per call */
            if (part_read(&p->part, lba, cnt, out) < 0)
                return -EIO;
            out += (size_t)cnt * 512;
            off += (uint64_t)cnt * 512;
            n -= (size_t)cnt * 512;
        } else {
            if (part_read(&p->part, lba, 1, sec) < 0)
                return -EIO;
            size_t c = MIN((size_t)512 - skip, n);
            memcpy(out, sec + skip, c);
            out += c;
            off += c;
            n -= c;
        }
    }
    return 0;
}

static int part_src_read_pages(const struct lazy_src *s, uint64_t off, const uint64_t *frames, size_t npages)
{
    const struct pl_src *p = (const struct pl_src *)s;
    if ((off & 511) || off + (uint64_t)npages * PAGE_SIZE > p->total)
        return -EINVAL;
    return part_read_pages(&p->part, off / 512, frames, npages) < 0 ? -EIO : 0;
}

static void mkparent(const char *path)
{
    char parent[PATH_MAX];
    strlcpy(parent, path, sizeof parent);
    char *sl = strrchr(parent, '/');
    if (sl && sl != parent) {
        *sl = 0;
        vfs_mkdir_p(parent);
    }
}

static bool header_ok(const struct pl_hdr *h, uint64_t avail)
{
    return !memcmp(h->magic, PL_MAGIC, 8) && h->version == 1 && h->nent && h->nent < 1000000 &&
           h->dir_len && h->dir_len <= PL_MAX_DIR && h->dir_off >= PL_HDR_SIZE &&
           h->dir_off + h->dir_len <= h->total && h->total <= avail &&
           h->dir_len >= (uint64_t)h->nent * sizeof(struct pl_ent);
}

static bool build_tree(const struct pl_hdr *h)
{
    uint8_t *blob = kmalloc((size_t)h->dir_len);
    if (!blob)
        return false;
    if (src.ls.read(&src.ls, h->dir_off, blob, (size_t)h->dir_len) < 0) {
        kfree(blob);
        return false;
    }
    const struct pl_ent *ents = (const struct pl_ent *)blob;
    uint32_t nfiles = 0;
    uint64_t bytes = 0;
    for (uint32_t k = 0; k < h->nent; k++) {
        const struct pl_ent *e = &ents[k];
        if (e->path_off >= h->dir_len)
            continue;
        const char *path = (const char *)blob + e->path_off;
        if (path[0] != '/' || strnlen(path, h->dir_len - e->path_off) == h->dir_len - e->path_off)
            continue;
        uint32_t type = e->mode & S_IFMT;
        if (type == S_IFDIR) {
            vfs_mkdir_p(path);
        } else if (type == S_IFLNK) {
            if (e->data_off >= h->dir_len)
                continue;
            mkparent(path);
            vfs_symlink((const char *)blob + e->data_off, path);
            nfiles++;
        } else if (type == S_IFREG) {
            if (e->size && e->data_off + e->size > h->total)
                continue;
            mkparent(path);
            int err = 0;
            struct inode *i = vfs_create(path, S_IFREG | (e->mode & 0777), NULL, &err);
            if (!i)
                continue;
            if (e->size) {
                i->lz = &src.ls;
                i->lz_off = e->data_off;
                i->size = e->size;
            }
            nfiles++;
            bytes += e->size;
        }
    }
    kfree(blob);
    boot_ok("Payload: %u files, %lu MiB, read from %s (not unpacked)", nfiles,
            (unsigned long)(bytes >> 20), src.from_module ? "a boot module" : "the boot stick");
    kprintf("payload source: %s\n", src.from_module
            ? "GRUB module held in RAM (reads are memory copies, no USB traffic)"
            : "type 0x7E partition on the USB stick (reads are USB mass-storage bulk transfers, direct DMA into page frames)");
    return true;
}

bool payload_present(void)
{
    return mounted;
}

bool payload_mount(void)
{
    if (mounted)
        return true;
    struct pl_hdr h;

    for (uint32_t m = 0; m < bootinfo.mod_count; m++) {
        if (strcmp(bootinfo.mods[m].cmdline, "payload") != 0)
            continue;
        uint64_t len = bootinfo.mods[m].end - bootinfo.mods[m].start;
        if (len < PL_HDR_SIZE)
            continue;
        memcpy(&h, P2V(bootinfo.mods[m].start), sizeof h);
        if (!header_ok(&h, len))
            continue;
        memset(&src, 0, sizeof src);
        src.ls.read = mod_read;
        src.base = bootinfo.mods[m].start;
        src.total = h.total;
        src.from_module = true;
        mounted = build_tree(&h);
        return mounted;
    }

    for (int n = 0; n < 4; n++) {
        struct partition p;
        if (!blk_find_partition_nth(PL_PART_TYPE, n, &p))
            break;
        uint8_t sec[512];
        if (part_read(&p, 0, 1, sec) < 0)
            continue;
        memcpy(&h, sec, sizeof h);
        if (!header_ok(&h, p.sectors * 512))
            continue;
        memset(&src, 0, sizeof src);
        src.ls.read = part_src_read;
        src.ls.read_pages = part_src_read_pages;
        src.part = p;
        src.total = h.total;
        mounted = build_tree(&h);
        if (mounted)
            return true;
    }
    return false;
}

/* WP-226: `usbbench` on the kernel command line: read `mib` MiB sequentially from the payload
 * partition through the block layer and print the USB statistics. Reads only. */
void payload_bench(uint32_t mib)
{
    struct partition p;
    if (!blk_find_partition_nth(PL_PART_TYPE, 0, &p)) {
        kprintf("USBBENCH: no payload partition\n");
        return;
    }
    size_t chunk = 1u << 20;
    uint8_t *buf = kmalloc(chunk);
    if (!buf) {
        kprintf("USBBENCH: out of memory\n");
        return;
    }
    uint64_t total = (uint64_t)mib << 11;               /* sectors */
    if (total > p.sectors)
        total = p.sectors;
    uint64_t t0 = tsc_now_us();
    uint64_t done = 0;
    int r = 0;
    while (done < total && !r) {
        uint32_t n = (uint32_t)MIN(total - done, (uint64_t)(chunk / 512));
        r = part_read(&p, done, n, buf);
        done += n;
    }
    uint64_t dt = tsc_now_us() - t0;
    kprintf("USBBENCH: sequential %lu MiB from the payload partition in %lu us = %lu KiB/s, rc=%d\n",
            (unsigned long)(done >> 11), (unsigned long)dt,
            (unsigned long)(dt ? (done * 512 * 1000000 / dt) / 1024 : 0), r);
    usb_stat_log("after bench (block read)");
    kfree(buf);

    /* the same again with direct DMA into page frames, 1 MiB per call, as the page cache does */
    uint64_t frames[256];
    size_t nf = 0;
    while (nf < 256) {
        uint64_t pa = pmm_alloc();
        if (!pa)
            break;
        frames[nf++] = pa;
    }
    if (nf) {
        uint64_t pages = (uint64_t)mib * 256, pdone = 0;
        int r2 = 0;
        uint64_t t1 = tsc_now_us();
        while (pdone < pages && !r2) {
            size_t c = (size_t)MIN(pages - pdone, (uint64_t)nf);
            r2 = part_read_pages(&p, pdone * 8, frames, c);
            pdone += c;
        }
        uint64_t d2 = tsc_now_us() - t1;
        kprintf("USBBENCH: direct DMA %lu MiB in %lu us = %lu KiB/s, rc=%d\n", (unsigned long)(pdone >> 8),
                (unsigned long)d2, (unsigned long)(d2 ? (pdone * 4096 * 1000000 / d2) / 1024 : 0), r2);
        usb_stat_log("after bench (direct DMA)");
        for (size_t i = 0; i < nf; i++)
            pmm_free(frames[i]);
    }
}
