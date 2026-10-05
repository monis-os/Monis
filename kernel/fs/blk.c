/* Block devices and MBR partitions. */
#include "blk.h"
#include "mm.h"
#include "lib.h"
#include <monis/abi.h>

#define MAX_BLK 8

static struct blkdev devs[MAX_BLK];
static int ndevs;

int blk_register(const char *name, uint64_t sectors, void *ctx,
                 int (*read)(void *, uint64_t, uint32_t, void *),
                 int (*write)(void *, uint64_t, uint32_t, const void *))
{
    if (ndevs >= MAX_BLK)
        return -1;
    struct blkdev *b = &devs[ndevs];
    strlcpy(b->name, name, sizeof b->name);
    b->sectors = sectors;
    b->ctx = ctx;
    b->read = read;
    b->write = write;
    return ndevs++;
}

void blk_set_read_pages(int index, int (*fn)(void *, uint64_t, const uint64_t *, size_t))
{
    if (index >= 0 && index < ndevs)
        devs[index].read_pages = fn;
}

int blk_count(void)
{
    return ndevs;
}

struct blkdev *blk_get(int i)
{
    return i >= 0 && i < ndevs ? &devs[i] : NULL;
}

bool blk_find_partition_nth(uint8_t type, int nth, struct partition *out)
{
    uint8_t *mbr = kmalloc(512);
    if (!mbr)
        return false;
    for (int d = 0; d < ndevs; d++) {
        if (devs[d].read(devs[d].ctx, 0, 1, mbr) < 0 || mbr[510] != 0x55 || mbr[511] != 0xAA)
            continue;
        for (int i = 0; i < 4; i++) {
            const uint8_t *e = mbr + 446 + i * 16;
            uint64_t start = (uint64_t)e[8] | ((uint64_t)e[9] << 8) | ((uint64_t)e[10] << 16) | ((uint64_t)e[11] << 24);
            uint64_t count = (uint64_t)e[12] | ((uint64_t)e[13] << 8) | ((uint64_t)e[14] << 16) | ((uint64_t)e[15] << 24);
            if (e[4] != type || !start || !count || start + count > devs[d].sectors)
                continue;
            if (nth-- > 0)
                continue;
            out->dev = &devs[d];
            out->start = start;
            out->sectors = count;
            out->type = type;
            out->index = i;
            kfree(mbr);
            return true;
        }
    }
    kfree(mbr);
    return false;
}

bool blk_find_partition(uint8_t type, struct partition *out)
{
    return blk_find_partition_nth(type, 0, out);
}

int part_read(const struct partition *p, uint64_t lba, uint32_t count, void *buf)
{
    if (lba + count > p->sectors)
        return -EINVAL;
    return p->dev->read(p->dev->ctx, p->start + lba, count, buf);
}

int part_write(const struct partition *p, uint64_t lba, uint32_t count, const void *buf)
{
    if (lba + count > p->sectors)
        return -EINVAL;
    return p->dev->write(p->dev->ctx, p->start + lba, count, buf);
}

/* WP-226: npages whole pages (8 sectors each) from sector `lba` of the partition into the given
 * physical frames: direct DMA when the device supports it, page by page otherwise. */
int part_read_pages(const struct partition *p, uint64_t lba, const uint64_t *frames, size_t npages)
{
    if (lba + (uint64_t)npages * 8 > p->sectors)
        return -EINVAL;
    if (p->dev->read_pages)
        return p->dev->read_pages(p->dev->ctx, p->start + lba, frames, npages);
    for (size_t i = 0; i < npages; i++) {
        int r = p->dev->read(p->dev->ctx, p->start + lba + i * 8, 8, P2V(frames[i]));
        if (r < 0)
            return r;
    }
    return 0;
}
