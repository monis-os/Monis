/* PCIe NVMe 1.4 Storage Driver (class 01/08/02).
 *
 * Clean-room implementation from the public NVM Express 1.4 specification:
 *   - Discovers PCIe NVMe controllers (class 0x01, subclass 0x08, prog_if 0x02)
 *   - Initializes Admin Queue (ASQ/ACQ) + I/O Queue 1 (IOSQ/IOCQ) in polling mode
 *   - Runs Identify Controller (Model, Serial, Firmware Rev) & Identify Namespace 1
 *   - Registers namespace 1 with Monis's block layer (nvme0n1, ...)
 *   - Publishes controller & namespace telemetry to /proc/nvme
 */
#include "pci.h"
#include "blk.h"
#include "mm.h"
#include "hw.h"
#include "fs.h"
#include "lib.h"
#include "arch.h"

#define MAX_NVME_CTRLS  4
#define NVME_AQ_DEPTH   32
#define NVME_IOQ_DEPTH  64

/* NVMe Controller Registers (BAR0) */
#define NVME_REG_CAP    0x00
#define NVME_REG_VS     0x08
#define NVME_REG_INTMS  0x0C
#define NVME_REG_CC     0x14
#define NVME_REG_CSTS   0x1C
#define NVME_REG_AQA    0x24
#define NVME_REG_ASQ    0x28
#define NVME_REG_ACQ    0x30

/* Admin Opcodes */
#define NVME_ADM_CREATE_SQ  0x01
#define NVME_ADM_CREATE_CQ  0x05
#define NVME_ADM_IDENTIFY   0x06

/* NVM I/O Opcodes */
#define NVME_CMD_WRITE      0x01
#define NVME_CMD_READ       0x02

struct nvme_sqe {
    uint8_t  opc;
    uint8_t  flags;
    uint16_t cid;
    uint32_t nsid;
    uint64_t rsvd;
    uint64_t mptr;
    uint64_t prp1;
    uint64_t prp2;
    uint32_t cdw10;
    uint32_t cdw11;
    uint32_t cdw12;
    uint32_t cdw13;
    uint32_t cdw14;
    uint32_t cdw15;
} __attribute__((packed));

struct nvme_cqe {
    uint32_t dw0;
    uint32_t dw1;
    uint16_t sq_head;
    uint16_t sq_id;
    uint16_t cid;
    uint16_t status;
} __attribute__((packed));

struct nvme_queue {
    struct nvme_sqe *sq;
    struct nvme_cqe *cq;
    uint64_t sq_phys;
    uint64_t cq_phys;
    uint16_t depth;
    uint16_t sq_tail;
    uint16_t cq_head;
    uint16_t qid;
    uint16_t next_cid;
    uint8_t  cq_phase;
};

struct nvme_ctrl {
    bool active;
    int  index;
    struct pci_dev pdev;
    volatile uint8_t *mmio;
    uint32_t dstrd_bytes;
    uint32_t vs;
    struct nvme_queue adm;
    struct nvme_queue io;
    uint64_t bounce_phys;
    uint8_t *bounce_virt;
    char model[41];
    char serial[21];
    char fwrev[9];
    uint64_t ns_blocks;     /* in native LBA units */
    uint32_t lba_size;      /* 512 or 4096 */
    uint64_t sectors_512;   /* exposed to blk_register */
    uint64_t read_ops;
    uint64_t write_ops;
    uint64_t err_ops;
};

static struct nvme_ctrl ctrls[MAX_NVME_CTRLS];
static int nctrls;

static inline uint32_t nvme_r32(struct nvme_ctrl *c, uint32_t off)
{
    return *(volatile uint32_t *)(c->mmio + off);
}

static inline uint64_t nvme_r64(struct nvme_ctrl *c, uint32_t off)
{
    uint32_t lo = *(volatile uint32_t *)(c->mmio + off);
    uint32_t hi = *(volatile uint32_t *)(c->mmio + off + 4);
    return ((uint64_t)hi << 32) | lo;
}

static inline void nvme_w32(struct nvme_ctrl *c, uint32_t off, uint32_t v)
{
    *(volatile uint32_t *)(c->mmio + off) = v;
}

static inline void nvme_w64(struct nvme_ctrl *c, uint32_t off, uint64_t v)
{
    *(volatile uint32_t *)(c->mmio + off) = (uint32_t)(v & 0xFFFFFFFFu);
    *(volatile uint32_t *)(c->mmio + off + 4) = (uint32_t)(v >> 32);
}

static void nvme_ring_sq(struct nvme_ctrl *c, struct nvme_queue *q)
{
    uint32_t off = 0x1000u + (2u * q->qid) * c->dstrd_bytes;
    __sync_synchronize();
    nvme_w32(c, off, q->sq_tail);
}

static void nvme_ring_cq(struct nvme_ctrl *c, struct nvme_queue *q)
{
    uint32_t off = 0x1000u + (2u * q->qid + 1u) * c->dstrd_bytes;
    __sync_synchronize();
    nvme_w32(c, off, q->cq_head);
}

static void trim_ascii(char *dst, const uint8_t *src, size_t n)
{
    memcpy(dst, src, n);
    dst[n] = '\0';
    for (size_t i = 0; i < n; i++) {
        if ((uint8_t)dst[i] < 0x20 || (uint8_t)dst[i] > 0x7E)
            dst[i] = ' ';
    }
    size_t end = n;
    while (end > 0 && dst[end - 1] == ' ')
        dst[--end] = '\0';
}

static int nvme_submit_sync(struct nvme_ctrl *c, struct nvme_queue *q, const struct nvme_sqe *cmd)
{
    uint16_t cid = ++q->next_cid;
    if (cid == 0)
        cid = ++q->next_cid;

    struct nvme_sqe *slot = &q->sq[q->sq_tail];
    *slot = *cmd;
    slot->cid = cid;

    q->sq_tail = (uint16_t)((q->sq_tail + 1u) % q->depth);
    nvme_ring_sq(c, q);

    /* Poll completion queue up to 2000 ms */
    for (int i = 0; i < 20000; i++) {
        __sync_synchronize();
        volatile struct nvme_cqe *cqe = &q->cq[q->cq_head];
        uint16_t st = cqe->status;
        if ((st & 1u) == q->cq_phase) {
            uint16_t sc = (uint16_t)((st >> 1) & 0x7FFu);
            q->cq_head = (uint16_t)((q->cq_head + 1u) % q->depth);
            if (q->cq_head == 0)
                q->cq_phase ^= 1u;
            nvme_ring_cq(c, q);
            return sc == 0 ? 0 : -(int)sc;
        }
        udelay(100);
    }
    return -ETIMEDOUT;
}

static int nvme_rw_blocks(struct nvme_ctrl *c, uint64_t lba_512, uint32_t count_512, void *buf, bool write)
{
    if (!c || !c->active || !c->lba_size)
        return -EIO;
    if (lba_512 + count_512 > c->sectors_512)
        return -EINVAL;
    if (count_512 == 0)
        return 0;

    uint8_t *p = (uint8_t *)buf;
    if (c->lba_size == 512) {
        while (count_512 > 0) {
            uint32_t chunk = count_512 > 8 ? 8 : count_512; /* up to 4 KiB per PRP1 */
            if (write)
                memcpy(c->bounce_virt, p, (size_t)chunk * 512);
            struct nvme_sqe cmd;
            memset(&cmd, 0, sizeof cmd);
            cmd.opc = write ? NVME_CMD_WRITE : NVME_CMD_READ;
            cmd.nsid = 1;
            cmd.prp1 = c->bounce_phys;
            cmd.cdw10 = (uint32_t)(lba_512 & 0xFFFFFFFFu);
            cmd.cdw11 = (uint32_t)(lba_512 >> 32);
            cmd.cdw12 = chunk - 1;
            int rc = nvme_submit_sync(c, &c->io, &cmd);
            if (rc < 0) {
                c->err_ops++;
                return -EIO;
            }
            if (!write)
                memcpy(p, c->bounce_virt, (size_t)chunk * 512);
            if (write) c->write_ops++; else c->read_ops++;
            p += (size_t)chunk * 512;
            lba_512 += chunk;
            count_512 -= chunk;
        }
        return 0;
    }

    /* Native 4096-byte LBA sectors: read-modify-write via 4 KiB bounce page */
    if (c->lba_size == 4096) {
        while (count_512 > 0) {
            uint64_t nlba = lba_512 / 8;
            uint32_t off_sec = (uint32_t)(lba_512 % 8);
            uint32_t take = 8 - off_sec;
            if (take > count_512)
                take = count_512;
            struct nvme_sqe cmd;
            if (!write || take < 8) {
                memset(&cmd, 0, sizeof cmd);
                cmd.opc = NVME_CMD_READ;
                cmd.nsid = 1;
                cmd.prp1 = c->bounce_phys;
                cmd.cdw10 = (uint32_t)(nlba & 0xFFFFFFFFu);
                cmd.cdw11 = (uint32_t)(nlba >> 32);
                cmd.cdw12 = 0;
                if (nvme_submit_sync(c, &c->io, &cmd) < 0) {
                    c->err_ops++;
                    return -EIO;
                }
            }
            if (write) {
                memcpy(c->bounce_virt + off_sec * 512, p, (size_t)take * 512);
                memset(&cmd, 0, sizeof cmd);
                cmd.opc = NVME_CMD_WRITE;
                cmd.nsid = 1;
                cmd.prp1 = c->bounce_phys;
                cmd.cdw10 = (uint32_t)(nlba & 0xFFFFFFFFu);
                cmd.cdw11 = (uint32_t)(nlba >> 32);
                cmd.cdw12 = 0;
                if (nvme_submit_sync(c, &c->io, &cmd) < 0) {
                    c->err_ops++;
                    return -EIO;
                }
                c->write_ops++;
            } else {
                memcpy(p, c->bounce_virt + off_sec * 512, (size_t)take * 512);
                c->read_ops++;
            }
            p += (size_t)take * 512;
            lba_512 += take;
            count_512 -= take;
        }
        return 0;
    }

    return -ENOSYS;
}

static int nvme_blk_read(void *ctx, uint64_t lba, uint32_t count, void *buf)
{
    return nvme_rw_blocks((struct nvme_ctrl *)ctx, lba, count, buf, false);
}

static int nvme_blk_write(void *ctx, uint64_t lba, uint32_t count, const void *buf)
{
    return nvme_rw_blocks((struct nvme_ctrl *)ctx, lba, count, (void *)buf, true);
}

static void nvme_publish(void)
{
    static char buf[2048];
    int len = 0;
    len += ksnprintf(buf + len, sizeof(buf) - len,
                     "Monis PCIe NVMe Storage Subsystem\n"
                     "Controllers detected: %d\n\n", nctrls);
    for (int i = 0; i < nctrls; i++) {
        struct nvme_ctrl *c = &ctrls[i];
        uint64_t mib = (c->sectors_512 * 512ULL) / (1024ULL * 1024ULL);
        len += ksnprintf(buf + len, sizeof(buf) - len,
                         "nvme%dn1  PCI %02x:%02x.%u (%04x:%04x)  NVMe %u.%u\n"
                         "  Model    : %s\n"
                         "  Serial   : %s\n"
                         "  Firmware : %s\n"
                         "  Capacity : %llu MiB (%llu sectors x %u B)\n"
                         "  I/O Ops  : reads=%llu writes=%llu errors=%llu\n\n",
                         c->index, c->pdev.bus, c->pdev.slot, c->pdev.func,
                         c->pdev.vendor, c->pdev.device,
                         (unsigned)(c->vs >> 16), (unsigned)((c->vs >> 8) & 0xFF),
                         c->model[0] ? c->model : "NVMe SSD",
                         c->serial[0] ? c->serial : "-",
                         c->fwrev[0] ? c->fwrev : "-",
                         (unsigned long long)mib,
                         (unsigned long long)c->ns_blocks, (unsigned)c->lba_size,
                         (unsigned long long)c->read_ops,
                         (unsigned long long)c->write_ops,
                         (unsigned long long)c->err_ops);
    }
    if (nctrls == 0)
        len += ksnprintf(buf + len, sizeof(buf) - len, "  (no PCIe NVMe controllers found)\n");
    vfs_write_file("/proc/nvme", buf, (size_t)len);
}

static bool nvme_init_one(const struct pci_dev *pd, int idx)
{
    uint64_t bar0 = pci_bar(pd, 0);
    uint64_t barsz = pci_bar_size(pd, 0);
    if (!bar0)
        return false;
    if (barsz < 0x4000)
        barsz = 0x4000;

    pci_enable_dma(pd);
    volatile uint8_t *mmio = (volatile uint8_t *)mmio_map(bar0, barsz);
    if (!mmio)
        return false;

    struct nvme_ctrl *c = &ctrls[idx];
    memset(c, 0, sizeof *c);
    c->index = idx;
    c->pdev = *pd;
    c->mmio = mmio;

    uint64_t cap = nvme_r64(c, NVME_REG_CAP);
    c->vs = nvme_r32(c, NVME_REG_VS);
    uint32_t dstrd = (uint32_t)((cap >> 32) & 0xFu);
    c->dstrd_bytes = 4u << dstrd;

    /* 1. Disable controller and wait for CSTS.RDY == 0 */
    nvme_w32(c, NVME_REG_INTMS, 0xFFFFFFFFu);
    uint32_t cc = nvme_r32(c, NVME_REG_CC);
    if (cc & 1u) {
        nvme_w32(c, NVME_REG_CC, cc & ~1u);
        for (int w = 0; w < 1000 && (nvme_r32(c, NVME_REG_CSTS) & 1u); w++)
            mdelay(2);
    }

    /* 2. Allocate Admin SQ/CQ + I/O SQ/CQ + 4 KiB DMA bounce page */
    c->adm.sq_phys = dma_alloc_page();
    c->adm.cq_phys = dma_alloc_page();
    c->io.sq_phys  = dma_alloc_page();
    c->io.cq_phys  = dma_alloc_page();
    c->bounce_phys = dma_alloc_page();
    if (!c->adm.sq_phys || !c->adm.cq_phys || !c->io.sq_phys || !c->io.cq_phys || !c->bounce_phys)
        return false;

    c->adm.sq = (struct nvme_sqe *)P2V(c->adm.sq_phys);
    c->adm.cq = (struct nvme_cqe *)P2V(c->adm.cq_phys);
    c->io.sq  = (struct nvme_sqe *)P2V(c->io.sq_phys);
    c->io.cq  = (struct nvme_cqe *)P2V(c->io.cq_phys);
    c->bounce_virt = (uint8_t *)P2V(c->bounce_phys);
    memset(c->adm.sq, 0, 4096);
    memset(c->adm.cq, 0, 4096);
    memset(c->io.sq,  0, 4096);
    memset(c->io.cq,  0, 4096);
    c->adm.depth = NVME_AQ_DEPTH;
    c->adm.qid = 0;
    c->adm.cq_phase = 1;
    c->io.depth = NVME_IOQ_DEPTH;
    c->io.qid = 1;
    c->io.cq_phase = 1;

    /* 3. Program AQA, ASQ, ACQ and enable controller (EN=1, MPS=0, IOSQES=6, IOCQES=4) */
    nvme_w32(c, NVME_REG_AQA, ((NVME_AQ_DEPTH - 1u) << 16) | (NVME_AQ_DEPTH - 1u));
    nvme_w64(c, NVME_REG_ASQ, c->adm.sq_phys);
    nvme_w64(c, NVME_REG_ACQ, c->adm.cq_phys);
    nvme_w32(c, NVME_REG_CC, (1u << 0) | (6u << 16) | (4u << 20));

    bool ready = false;
    for (int w = 0; w < 1500; w++) {
        uint32_t csts = nvme_r32(c, NVME_REG_CSTS);
        if (csts & 2u) {
            kprintf("NVMe: controller %02x:%02x.%u fatal status (CSTS=%#x)\n",
                    pd->bus, pd->slot, pd->func, csts);
            return false;
        }
        if (csts & 1u) {
            ready = true;
            break;
        }
        mdelay(2);
    }
    if (!ready) {
        kprintf("NVMe: controller %02x:%02x.%u timed out waiting for RDY\n",
                pd->bus, pd->slot, pd->func);
        return false;
    }

    /* 4. Identify Controller (CNS=1) */
    struct nvme_sqe cmd;
    memset(&cmd, 0, sizeof cmd);
    cmd.opc = NVME_ADM_IDENTIFY;
    cmd.prp1 = c->bounce_phys;
    cmd.cdw10 = 1;
    if (nvme_submit_sync(c, &c->adm, &cmd) < 0)
        return false;
    trim_ascii(c->serial, c->bounce_virt + 4, 20);
    trim_ascii(c->model,  c->bounce_virt + 24, 40);
    trim_ascii(c->fwrev,  c->bounce_virt + 64, 8);

    /* 5. Identify Namespace 1 (CNS=0, NSID=1) */
    memset(&cmd, 0, sizeof cmd);
    cmd.opc = NVME_ADM_IDENTIFY;
    cmd.nsid = 1;
    cmd.prp1 = c->bounce_phys;
    cmd.cdw10 = 0;
    if (nvme_submit_sync(c, &c->adm, &cmd) < 0)
        return false;
    uint64_t nsze = *(const uint64_t *)(c->bounce_virt + 0);
    uint8_t flbas = c->bounce_virt[26] & 0x0Fu;
    uint32_t lbaf = *(const uint32_t *)(c->bounce_virt + 128 + flbas * 4u);
    uint8_t lba_ds = (uint8_t)((lbaf >> 16) & 0xFFu);
    uint32_t lba_sz = (lba_ds >= 9 && lba_ds <= 12) ? (1u << lba_ds) : 512u;
    c->ns_blocks = nsze;
    c->lba_size = lba_sz;
    c->sectors_512 = nsze * (lba_sz / 512u);

    /* 6. Create I/O CQ 1 and I/O SQ 1 */
    memset(&cmd, 0, sizeof cmd);
    cmd.opc = NVME_ADM_CREATE_CQ;
    cmd.prp1 = c->io.cq_phys;
    cmd.cdw10 = ((NVME_IOQ_DEPTH - 1u) << 16) | 1u;
    cmd.cdw11 = 1u; /* PC=1, polling */
    if (nvme_submit_sync(c, &c->adm, &cmd) < 0)
        return false;

    memset(&cmd, 0, sizeof cmd);
    cmd.opc = NVME_ADM_CREATE_SQ;
    cmd.prp1 = c->io.sq_phys;
    cmd.cdw10 = ((NVME_IOQ_DEPTH - 1u) << 16) | 1u;
    cmd.cdw11 = (1u << 16) | 1u; /* CQID=1, PC=1 */
    if (nvme_submit_sync(c, &c->adm, &cmd) < 0)
        return false;

    c->active = true;
    pci_claim(pd, "nvme");

    char bname[16];
    ksnprintf(bname, sizeof bname, "nvme%dn1", idx);
    blk_register(bname, c->sectors_512, c, nvme_blk_read, nvme_blk_write);

    uint64_t mib = (c->sectors_512 * 512ULL) / (1024ULL * 1024ULL);
    boot_ok("NVMe: %s %s (%llu MiB, %u B LBA, NVMe %u.%u)",
            bname, c->model[0] ? c->model : "NVMe SSD",
            (unsigned long long)mib, (unsigned)c->lba_size,
            (unsigned)(c->vs >> 16), (unsigned)((c->vs >> 8) & 0xFF));
    return true;
}

void nvme_init(void)
{
    struct pci_dev found[MAX_NVME_CTRLS];
    int n = pci_find_class(0x01, 0x08, 0x02, found, MAX_NVME_CTRLS);
    for (int i = 0; i < n && nctrls < MAX_NVME_CTRLS; i++) {
        if (nvme_init_one(&found[i], nctrls))
            nctrls++;
    }
    nvme_publish();
}
