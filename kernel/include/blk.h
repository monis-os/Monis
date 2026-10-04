#pragma once
#include "types.h"

/* A block device with 512-byte sectors. */
struct blkdev {
    char name[48];
    uint64_t sectors;
    void *ctx;
    int (*read)(void *ctx, uint64_t lba, uint32_t count, void *buf);
    int (*write)(void *ctx, uint64_t lba, uint32_t count, const void *buf);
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
int blk_count(void);
struct blkdev *blk_get(int i);
bool blk_find_partition(uint8_t type, struct partition *out);
bool blk_find_partition_nth(uint8_t type, int nth, struct partition *out);   /* WP-216 */
int part_read(const struct partition *p, uint64_t lba, uint32_t count, void *buf);
int part_write(const struct partition *p, uint64_t lba, uint32_t count, const void *buf);
