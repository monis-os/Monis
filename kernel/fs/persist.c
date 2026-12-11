/* MonisFS: the contents of /home are saved as a checksummed tar snapshot on
 * the Monis data partition (MBR type 0x7F, created by scripts/mkusbimg.py).
 * Two slots alternate, and a slot's header is written last, so a save that
 * is interrupted (power cut, pulled stick) never destroys the previous one.
 * Monis writes nothing to a partition that lacks its superblock. */
#include "persist.h"
#include "persist_sched.h"
#include "blk.h"
#include "fs.h"
#include "mm.h"
#include "lib.h"
#include "drivers.h"
#include "arch.h"
#include "net.h"

extern bool iwl_seen(void);
extern size_t iwl_log_dump(char *buf, size_t cap);
extern size_t iwl_first_fail_dump(char *buf, size_t cap);
extern size_t klog_size(void);

#define PART_TYPE    0x7F

struct superblock {
    char magic[8];
    uint32_t version, sector_size;
    uint64_t total_sectors, slot_sectors;
    char label[32];
} PACKED;

struct slot_header {
    char magic[8];
    uint64_t generation;
    uint64_t data_len;
    uint32_t crc;
    uint32_t files;
    uint64_t saved_at;
} PACKED;

static struct partition part;
static bool ready;
static uint64_t slot_sectors, generation, last_saved_at, last_bytes;
static struct psched sched;
static uint32_t last_files;
static int current_slot = -1;
static volatile bool logs_dirty;

void persist_mark_logs_dirty(void)
{
    logs_dirty = true;
}

static void persist_write_logs(void)
{
    vfs_mkdir_p("/home/logs");
    char *buf = kmalloc(131072);
    if (!buf)
        return;

    size_t wn = 0;
    if (iwl_seen()) {
        wn += iwl_log_dump(buf, 16384);
        if (wn + 2 < 32768)
            buf[wn++] = '\n';
    }
    wn += wifi_log_dump(buf + wn, 32768 - wn);
    if (wn > 0)
        vfs_write_file("/home/logs/wifi.log", buf, wn);
    if (iwl_seen()) {
        size_t fn = iwl_first_fail_dump(buf, 32768);
        if (fn > 0)
            vfs_write_file("/home/logs/wifi_first_fail.log", buf, fn);
    }

    size_t ksz = klog_size();
    size_t koff = ksz > 32768 ? ksz - 32768 : 0;
    size_t dn = klog_read(buf, koff, 32768);
    if (dn > 0)
        vfs_write_file("/home/logs/dmesg.log", buf, dn);

    /* Auto-save NVIDIA GSP-RM telemetry (/proc/nv + /proc/nvlog) to /home/logs/nvdiag.log */
    extern void nvidia_proc_refresh(void);
    nvidia_proc_refresh();
    int nverr = 0;
    size_t nvpos = 0;
    struct file *nf = vfs_open("/proc/nv", O_RDONLY, &nverr);
    if (nf) {
        ssize_t r = vfs_read(nf, buf, 16384);
        if (r > 0) nvpos += (size_t)r;
        file_close(nf);
    }
    struct file *nlf = vfs_open("/proc/nvlog", O_RDONLY, &nverr);
    if (nlf) {
        if (nvpos + 2 < 131072) buf[nvpos++] = '\n';
        ssize_t r = vfs_read(nlf, buf + nvpos, 131072 - nvpos);
        if (r > 0) nvpos += (size_t)r;
        file_close(nlf);
    }
    if (nvpos > 0)
        vfs_write_file("/home/logs/nvdiag.log", buf, nvpos);
    {
        extern size_t nvidia_gsp_log_raw(int which, const void **out);
        const void *lp = NULL;
        size_t ln = nvidia_gsp_log_raw(0, &lp);
        if (ln) vfs_write_file("/home/logs/gsp_logrm.bin", lp, ln);
        ln = nvidia_gsp_log_raw(1, &lp);
        if (ln) vfs_write_file("/home/logs/gsp_loginit.bin", lp, ln);
    }

    kfree(buf);
}

static uint64_t slot_base(int s)     { return 1 + (uint64_t)s * slot_sectors; }
static uint64_t slot_capacity(void)  { return (slot_sectors - 1) * 512; }

/* ---- writing a ustar archive of /home ---- */

struct tarw {
    uint8_t *buf;
    size_t len, cap;
    bool overflow;
    uint32_t files;
};

static void tw_reserve(struct tarw *t, size_t n)
{
    if (t->overflow)
        return;
    if (t->len + n > slot_capacity()) {
        t->overflow = true;
        return;
    }
    if (t->len + n > t->cap) {
        size_t cap = MAX(t->cap * 2, t->len + n + 65536);
        cap = MIN(cap, (size_t)slot_capacity());
        uint8_t *nb = krealloc(t->buf, cap);
        if (!nb) {
            t->overflow = true;
            return;
        }
        t->buf = nb;
        t->cap = cap;
    }
}

static void octal(char *dst, int width, uint64_t v)
{
    dst[width - 1] = 0;
    for (int i = width - 2; i >= 0; i--) {
        dst[i] = (char)('0' + (v & 7));
        v >>= 3;
    }
}

static void tw_entry(struct tarw *t, const char *path, const struct inode *ino)
{
    size_t data = S_ISREG(ino->mode) ? ino->size : 0;
    size_t pl = strlen(path);
    const char *name = path;
    size_t prefix_len = 0;
    if (pl > 100) {                             /* split into prefix/name at a slash */
        const char *split = NULL;
        for (const char *s = path; *s; s++)
            if (*s == '/' && (size_t)(s - path) <= 155 && strlen(s + 1) <= 100)
                split = s;
        if (!split)
            return;
        prefix_len = (size_t)(split - path);
        name = split + 1;
    }
    tw_reserve(t, 512 + ALIGN_UP(data, 512));
    if (t->overflow)
        return;
    uint8_t *h = t->buf + t->len;
    memset(h, 0, 512);
    memcpy(h, name, strlen(name));
    if (prefix_len)
        memcpy(h + 345, path, prefix_len);
    octal((char *)h + 100, 8, ino->mode & 0777);
    octal((char *)h + 108, 8, 0);
    octal((char *)h + 116, 8, 0);
    octal((char *)h + 124, 12, data);
    octal((char *)h + 136, 12, ino->mtime);
    h[156] = S_ISDIR(ino->mode) ? '5' : '0';
    memcpy(h + 257, "ustar", 6);
    memcpy(h + 263, "00", 2);
    memset(h + 148, ' ', 8);
    uint32_t sum = 0;
    for (int i = 0; i < 512; i++)
        sum += h[i];
    octal((char *)h + 148, 7, sum);
    h[155] = ' ';
    t->len += 512;
    if (data) {
        memcpy(t->buf + t->len, ino->data, data);
        memset(t->buf + t->len + data, 0, ALIGN_UP(data, 512) - data);
        t->len += ALIGN_UP(data, 512);
        t->files++;
    }
}

static void tw_tree(struct tarw *t, const struct inode *dir, char *path, size_t plen)
{
    for (const struct inode *c = dir->children; c && !t->overflow; c = c->next) {
        if (!S_ISDIR(c->mode) && !S_ISREG(c->mode))
            continue;
        size_t nl = strlen(c->name);
        if (plen + 1 + nl >= PATH_MAX)
            continue;
        path[plen] = '/';
        memcpy(path + plen + 1, c->name, nl + 1);
        tw_entry(t, path, c);
        if (S_ISDIR(c->mode))
            tw_tree(t, c, path, plen + 1 + nl);
        path[plen] = 0;
    }
}

int persist_save(void)
{
    if (!ready)
        return -ENODEV;
    logs_dirty = false;
    persist_write_logs();
    int err = 0;
    struct inode *home = vfs_lookup("/home", &err);
    if (!home)
        return err;
    uint64_t vfs_gen = vfs_generation();

    struct tarw t = { 0 };
    char path[PATH_MAX] = "home";
    tw_tree(&t, home, path, 4);
    tw_reserve(&t, 1024);
    if (!t.overflow) {
        memset(t.buf + t.len, 0, 1024);
        t.len += 1024;
    }
    if (t.overflow) {
        kfree(t.buf);
        kprintf("storage: /home is larger than the %lu KiB snapshot space\n",
                (unsigned long)(slot_capacity() >> 10));
        return -ENOSPC;
    }

    int slot = current_slot == 0 ? 1 : 0;
    uint64_t base = slot_base(slot);
    uint8_t *sec = kzalloc(512);
    int r = sec ? 0 : -ENOMEM;
    if (!r)
        r = part_write(&part, base, 1, sec);                     /* invalidate the slot first */
    if (!r)
        r = part_write(&part, base + 1, (uint32_t)(t.len / 512), t.buf);
    if (!r) {
        struct slot_header *h = (struct slot_header *)sec;
        memcpy(h->magic, "MSNAPSHT", 8);
        h->generation = generation + 1;
        h->data_len = t.len;
        h->crc = crc32(t.buf, t.len);
        h->files = t.files;
        h->saved_at = rtc_now();
        r = part_write(&part, base, 1, sec);
        if (!r) {
            generation++;
            current_slot = slot;
            last_saved_at = h->saved_at;
            last_bytes = t.len;
            last_files = t.files;
        }
    }
    ps_result(&sched, r == 0, vfs_gen, timer_ticks());
    kfree(sec);
    kfree(t.buf);
    if (r)
        kprintf("storage: saving /home failed (%d)\n", r);
    return r;
}

/* Lock-free, zero-allocation raw MSOD crash writer safe under cli() in panic_screen(). */
int persist_write_panic(const char *buf, size_t len)
{
    if (!ready || !buf || !len || part.sectors < 16)
        return -ENODEV;
    static uint8_t pbuf[4096];
    memset(pbuf, 0, sizeof(pbuf));
    size_t max_pay = sizeof(pbuf) - 16;
    if (len > max_pay)
        len = max_pay;
    memcpy(pbuf, "MSODLOG1", 8);
    uint32_t ulen = (uint32_t)len;
    uint32_t ucrc = crc32((const uint8_t *)buf, len);
    memcpy(pbuf + 8, &ulen, 4);
    memcpy(pbuf + 12, &ucrc, 4);
    memcpy(pbuf + 16, buf, len);
    return part_write(&part, part.sectors - 8, 8, pbuf);
}

/* WP-247/WP-292: lock-free hint for the idle loop: would persist_tick() save something right now?
 * The scheduler state is only touched here and in persist_tick (BSP idle loop, BKL held). */
bool persist_tick_due(void)
{
    if (!ready)
        return false;
    ps_observe(&sched, vfs_generation() + (logs_dirty ? 1u : 0u), timer_ticks());
    return ps_due(&sched, timer_ticks());
}

void persist_tick(void)
{
    if (persist_tick_due())
        persist_save();
}

/* Save now if anything is unsaved (lock screen, shutdown).  Ignores the debounce, not the backoff. */
int persist_flush(void)
{
    if (!ready)
        return -ENODEV;
    ps_observe(&sched, vfs_generation() + (logs_dirty ? 1u : 0u), timer_ticks());
    if (!sched.dirty && !logs_dirty)
        return 0;
    return persist_save();
}

/* ---- restoring at boot ---- */

static bool read_header(int s, struct slot_header *out, uint8_t *sec)
{
    if (part_read(&part, slot_base(s), 1, sec) < 0)
        return false;
    memcpy(out, sec, sizeof *out);
    return !memcmp(out->magic, "MSNAPSHT", 8) && out->data_len && out->data_len <= slot_capacity();
}

static void clear_dir(const char *path)
{
    int err = 0;
    struct inode *d = vfs_lookup(path, &err);
    if (!d)
        return;
    while (d->children) {
        char p[PATH_MAX];
        ksnprintf(p, sizeof p, "%s/%s", path, d->children->name);
        if (S_ISDIR(d->children->mode))
            clear_dir(p);
        if (vfs_unlink(p) < 0)
            break;
    }
}

void persist_init(void)
{
    if (!blk_find_partition(PART_TYPE, &part)) {
        if (blk_count())
            boot_warn("Storage: no Monis data partition on the USB drive; /home stays in memory");
        else
            boot_warn("Storage: no USB drive found; /home stays in memory");
        return;
    }
    uint8_t *sec = kmalloc(512);
    if (!sec || part_read(&part, 0, 1, sec) < 0) {
        boot_warn("Storage: cannot read the data partition");
        kfree(sec);
        return;
    }
    struct superblock sb;
    memcpy(&sb, sec, sizeof sb);
    if (memcmp(sb.magic, "MONISFS1", 8) || sb.version != 1 || sb.sector_size != 512 ||
        sb.total_sectors > part.sectors || sb.slot_sectors < 2 || 1 + 2 * sb.slot_sectors > sb.total_sectors) {
        boot_warn("Storage: partition 0x7F is not formatted for Monis; not touching it");
        kfree(sec);
        return;
    }
    slot_sectors = sb.slot_sectors;

    struct slot_header hs[2];
    bool valid[2] = { read_header(0, &hs[0], sec), read_header(1, &hs[1], sec) };
    int order[2] = { 0, 1 };
    if (valid[1] && (!valid[0] || hs[1].generation > hs[0].generation)) {
        order[0] = 1;
        order[1] = 0;
    }
    bool restored = false;
    uint32_t nf = 0, nd = 0;
    for (int k = 0; k < 2 && !restored; k++) {
        int s = order[k];
        if (!valid[s])
            continue;
        uint8_t *data = kmalloc(ALIGN_UP(hs[s].data_len, 512));
        if (!data)
            continue;
        if (part_read(&part, slot_base(s) + 1, (uint32_t)(ALIGN_UP(hs[s].data_len, 512) / 512), data) == 0 &&
            crc32(data, hs[s].data_len) == hs[s].crc) {
            clear_dir("/home");
            initrd_load(data, hs[s].data_len, 0, &nf, &nd);
            restored = true;
            generation = hs[s].generation;
            current_slot = s;
            last_saved_at = hs[s].saved_at;
            last_bytes = hs[s].data_len;
            last_files = hs[s].files;
        } else {
            kprintf("storage: snapshot in slot %d is damaged, trying the other one\n", s);
        }
        kfree(data);
    }
    if (!restored) {
        generation = MAX(valid[0] ? hs[0].generation : 0, valid[1] ? hs[1].generation : 0);
        current_slot = valid[0] && hs[0].generation >= generation ? 0 : (valid[1] ? 1 : -1);
    }
    kfree(sec);
    ready = true;
    ps_init(&sched, vfs_generation(), timer_ticks());
    if (restored)
        boot_ok("Storage: %s, restored /home (%u files, snapshot #%lu)", part.dev->name, nf,
                (unsigned long)generation);
    else
        boot_ok("Storage: %s, %lu MiB for /home, nothing saved yet", part.dev->name,
                (unsigned long)(slot_capacity() >> 20));
}

void persist_info(struct storage_info *si)
{
    memset(si, 0, sizeof *si);
    if (!ready)
        return;
    si->state = 1;
    si->files = last_files;
    si->partition_bytes = part.sectors * 512;
    si->capacity_bytes = slot_capacity();
    si->used_bytes = last_bytes;
    si->generation = generation;
    si->saved_at = last_saved_at;
    ps_observe(&sched, vfs_generation(), timer_ticks());
    si->dirty = sched.dirty;
    si->save_state = ps_state(&sched);
    si->save_fails = sched.fails;
    strlcpy(si->device, part.dev->name, sizeof si->device);
}
