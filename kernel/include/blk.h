#pragma once
#include "types.h"

/* A block device with 512-byte sectors. */
struct blkdev {
    char name[48];
    uint64_t sectors;
    void *ctx;
    int (*read)(void *ctx, uint64_t lba, uint32_t count, void *buf);
    int (*write)(void *ctx, uint64_t lba, uint32_t count, const void *buf);
    /* WP-226 (optional): read whole 4 KiB pages straight into physical frames (DMA). */
    int (*read_pages)(void *ctx, uint64_t lba, const uint64_t *frames, size_t npages);
};

struct partition {
    struct blkdev *dev;
    uint64_t start, sectors;
    uint8_t type;
    int index;
};

int blk_register(const char *name, uint64_t sectors, void *ctx,
                 int (*read)(void *, uint64_t, uint32_t, void *),
                 int (*write)(void *, uint64_t, uint32_t, const void *));
void blk_set_read_pages(int index, int (*fn)(void *, uint64_t, const uint64_t *, size_t));
int blk_count(void);
struct blkdev *blk_get(int i);
bool blk_find_partition(uint8_t type, struct partition *out);
bool blk_find_partition_nth(uint8_t type, int nth, struct partition *out);   /* WP-216 */
int part_read(const struct partition *p, uint64_t lba, uint32_t count, void *buf);
int part_read_pages(const struct partition *p, uint64_t lba, const uint64_t *frames, size_t npages);
int part_write(const struct partition *p, uint64_t lba, uint32_t count, const void *buf);
