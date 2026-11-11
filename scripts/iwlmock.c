/* Host test for kernel/net/iwlwifi/iwl.c against a software model of the AX201.
 *
 * The driver is compiled unchanged except -DIWL_MOCK, which routes its register reads and writes
 * to mock_rd()/mock_wr() below. The model implements just enough of the hardware behaviour the
 * driver relies on (NIC_READY/MAC clock handshakes, peripheral register window, context-info
 * kick, ALIVE interrupt, receive ring through the used-ring + status block, command queue with
 * TFDs) and CHECKS the driver's DMA structures: context info layout, that the firmware sections
 * in DMA memory equal the real .ucode sections, the TFD/TB split of every command, ring indices.
 * It proves the driver's logic and memory safety (ASan/UBSan), NOT that the real chip agrees:
 * the model encodes what Linux's driver implies, nothing more.
 *
 *   scripts/iwlmock.sh builds and runs it; modes: ok noalive deadhw nofw noinit badalive hwerr
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include "../kernel/net/iwlwifi/iwl.h"
#include "../kernel/net/iwlwifi/iwl_fw.h"

enum mode { M_OK, M_NOALIVE, M_DEADHW, M_NOFW, M_NOINIT, M_BADALIVE, M_HWERR, M_BADID };
static enum mode mode;
static int bad;                                   /* model-detected driver bugs */
#define BUG(...) do { printf("MOCK BUG: " __VA_ARGS__); printf("\n"); bad++; } while (0)

/* ---------- host glue for the kernel API the driver uses ---------- */
static uint8_t cfg[256];
static uint16_t cfg_r16(unsigned o) { return (uint16_t)(cfg[o] | cfg[o + 1] << 8); }
uint32_t pci_read32(const struct pci_dev *d, uint8_t o) { (void)d; return (uint32_t)cfg_r16(o) | (uint32_t)cfg_r16(o + 2) << 16; }
uint16_t pci_read16(const struct pci_dev *d, uint8_t o) { (void)d; return cfg_r16(o); }
uint8_t pci_read8(const struct pci_dev *d, uint8_t o) { (void)d; return cfg[o]; }
void pci_write32(const struct pci_dev *d, uint8_t o, uint32_t v) { (void)d; cfg[o] = (uint8_t)v; cfg[o + 1] = (uint8_t)(v >> 8); cfg[o + 2] = (uint8_t)(v >> 16); cfg[o + 3] = (uint8_t)(v >> 24); }
void pci_write16(const struct pci_dev *d, uint8_t o, uint16_t v) { (void)d; cfg[o] = (uint8_t)v; cfg[o + 1] = (uint8_t)(v >> 8); }
void pci_write8(const struct pci_dev *d, uint8_t o, uint8_t v) { (void)d; cfg[o] = v; }
uint64_t pci_bar(const struct pci_dev *d, int i) { (void)d; (void)i; return 0xd0000000ull; }
uint64_t pci_bar_size(const struct pci_dev *d, int i) { (void)d; (void)i; return 0x4000; }
void pci_enable_dma(const struct pci_dev *d) { (void)d; cfg[4] |= 6; }
void pci_claim(const struct pci_dev *d, const char *drv) { (void)d; printf("[pci] claimed by %s\n", drv); }
void udelay(uint64_t us) { (void)us; }
void mdelay(uint64_t ms) { (void)ms; }
uint64_t tsc_now_us(void) { struct timespec t; clock_gettime(CLOCK_MONOTONIC, &t); return (uint64_t)t.tv_sec * 1000000 + (uint64_t)t.tv_nsec / 1000; }
void *mmio_map(uint64_t p, uint64_t s) { (void)p; static uint8_t dummy[0x100000]; (void)s; return dummy; }
/* like the kernel's page allocator: frames come out in address order; FRAG=n skips every n-th one */
static uint8_t *arena;
static unsigned arena_next;
uint64_t dma_alloc_page(void)
{
    static int frag;
    if (!arena) { arena = aligned_alloc(4096, 4096u * 4096u); frag = getenv("FRAG") ? atoi(getenv("FRAG")) : 0; }
    if (frag && arena_next % (unsigned)frag == (unsigned)frag - 1) arena_next++;
    if (arena_next >= 4096) return 0;
    uint8_t *p = arena + (size_t)arena_next++ * 4096;
    memset(p, 0, 4096);
    return (uint64_t)(uintptr_t)p;
}
void pmm_free(uint64_t phys) { (void)phys; }
static uint64_t ticks;
uint64_t timer_ticks(void) { return ticks += 60; }
void *kmalloc(size_t n) { return malloc(n); }
void *kzalloc(size_t n) { return calloc(1, n); }
void kfree(void *p) { free(p); }
void kprintf(const char *fmt, ...) { va_list ap; va_start(ap, fmt); vprintf(fmt, ap); va_end(ap); }
int kvsnprintf(char *b, size_t n, const char *fmt, va_list ap) { return vsnprintf(b, n, fmt, ap); }
int ksnprintf(char *b, size_t n, const char *fmt, ...) { va_list ap; va_start(ap, fmt); int r = vsnprintf(b, n, fmt, ap); va_end(ap); return r; }
void boot_ok(const char *fmt, ...) { va_list ap; printf("[ OK ] "); va_start(ap, fmt); vprintf(fmt, ap); va_end(ap); printf("\n"); }
void boot_warn(const char *fmt, ...) { va_list ap; printf("[WARN] "); va_start(ap, fmt); vprintf(fmt, ap); va_end(ap); printf("\n"); }
size_t strlcpy(char *d, const char *s, size_t n) { size_t l = strlen(s); if (n) { size_t c = l >= n ? n - 1 : l; memcpy(d, s, c); d[c] = 0; } return l; }
bool cmdline_has(const char *w) { if (!strcmp(w, "noiwl")) return getenv("IWL_OFF") != NULL; return false; }

static const char *fwdir = "third_party/iwlwifi-fw";
struct file *vfs_open(const char *path, int flags, int *err)
{
    (void)flags;
    const char *base = strrchr(path, '/');
    char host[256];
    snprintf(host, sizeof host, "%s/%s", fwdir, base ? base + 1 : path);
    FILE *f = mode == M_NOFW ? NULL : fopen(host, "rb");
    printf("[vfs] open %s -> %s\n", path, f ? host : "ENOENT");
    if (!f) { *err = -ENOENT; return NULL; }
    struct file *fl = calloc(1, sizeof *fl);
    fl->ino = calloc(1, sizeof *fl->ino);
    fl->priv = f;
    fseek(f, 0, SEEK_END);
    fl->ino->size = (uint64_t)ftell(f);
    fseek(f, 0, SEEK_SET);
    return fl;
}
ssize_t vfs_read(struct file *f, void *b, size_t n) { return (ssize_t)fread(b, 1, n, f->priv); }
void file_close(struct file *f) { fclose(f->priv); free(f->ino); free(f); }

/* ---------- the NIC model ---------- */
static uint32_t csr[0x2000 / 4];
static uint32_t *prph;
static uint32_t inta, waddr, raddr, memptr;
static uint64_t ctxt_ba;
static bool booted, alive_sent, alive_wanted;
static unsigned free_rd, free_wptr, used_wr, cmd_rd;
static bool stop_master, free_announced;
static uint8_t *ci;                                 /* the driver's context info (identity-mapped DMA) */
static struct iwl_fw modelfw;
static uint8_t *modelfw_buf;

static uint64_t rd64(const uint8_t *p) { uint64_t v; memcpy(&v, p, 8); return v; }

static uint32_t mac_a0 = 0x6e1b5c10, mac_a1 = 0x0000a1b2;

uint32_t mock_rd(uint32_t off)
{
    if (mode == M_DEADHW)
        return 0xffffffffu;
    switch (off) {
    case 0x028: return 0x351;                          /* HW_REV: QuZ */
    case 0x09c: return 0x0010a100;                     /* RF_ID: HR */
    case 0x008: return inta | (mode == M_HWERR && booted ? (1u << 29) : 0);
    case 0x010: return 0;
    case 0x020: return csr[off / 4] | (stop_master ? 0x100u : 0);
    case 0x450: return prph[raddr / 4];
    case 0x41c: return 0x12340000u + (memptr += 4);
    case 0x380: case 0x388: return off == 0x380 ? mac_a0 : 0;
    case 0x384: case 0x38c: return off == 0x384 ? mac_a1 : 0;
    default: return csr[off / 4 % (0x2000 / 4)];
    }
}

static void check_ctxt(void)
{
    ci = (uint8_t *)(uintptr_t)ctxt_ba;
    uint32_t cf;
    memcpy(&cf, ci + 8, 4);
    if (!(cf & 0x100)) BUG("ctxt: long TFD format flag missing (%08x)", cf);
    if (((cf >> 4) & 0xf) != 8) BUG("ctxt: rbd ring exponent %u", (cf >> 4) & 0xf);
    if (((cf >> 9) & 0xf) != 4) BUG("ctxt: rb size code %u", (cf >> 9) & 0xf);
    uint16_t sz; memcpy(&sz, ci + 4, 2);
    if (sz != 1792 / 4) BUG("ctxt: size field %u", sz);
    if (ci[56] != 2) BUG("ctxt: cmd queue size code %u", ci[56]);
    for (int k = 0; k < 3; k++) {
        uint64_t a = rd64(ci + (k == 0 ? 24 : k == 1 ? 32 : 40));
        if (!a || (a & 0xfff)) BUG("ctxt: ring address %d = %lx", k, (unsigned long)a);
    }
    /* every section in DMA memory must equal the file's section, in order, per part */
    int part = 0, idx[3] = { 0, 0, 0 };
    for (int i = 0; i < modelfw.rt.nsec; i++) {
        const struct iwl_fw_sec *s = &modelfw.rt.sec[i];
        if (s->offset == IWL_SEC_SEP_CPU || s->offset == IWL_SEC_SEP_PAGING) { part++; continue; }
        if (!s->len) continue;
        uint64_t a = rd64(ci + (part == 0 ? 704 : part == 1 ? 192 : 1216) + (size_t)idx[part] * 8);
        idx[part]++;
        if (!a || (a & 0xfff)) { BUG("ctxt: section %d dma address %lx", i, (unsigned long)a); continue; }
        if (memcmp((void *)(uintptr_t)a, s->data, s->len)) BUG("ctxt: section %d contents differ", i);
    }
    printf("[mock] context info checked: %d lmac, %d umac, %d paging sections match the firmware file\n", idx[0],
           idx[1], idx[2]);
}

/* receive buffer in progress */
static uint8_t *cur_rb;
static unsigned cur_off, cur_vid;

static void rb_begin(void)
{
    uint8_t *freeb = (uint8_t *)(uintptr_t)rd64(ci + 24);
    if (((free_wptr - free_rd) & 255) == 0 || !free_announced) {
        BUG("firmware has no receive buffer to write to (free_rd %u, announced wptr %u)", free_rd, free_wptr);
        cur_rb = NULL;
        return;
    }
    uint64_t e = rd64(freeb + (size_t)(free_rd & 255) * 8);
    cur_vid = (unsigned)(e & 0xfff);
    cur_rb = (uint8_t *)(uintptr_t)(e & ~0xfffull);
    if (!cur_vid || cur_vid > 255) BUG("free ring entry %u has vid %u", free_rd & 255, cur_vid);
    free_rd++;
    cur_off = 0;
    memset(cur_rb, 0xa5, 4096);
}

static void rb_add(uint8_t grp, uint8_t cmd, uint16_t seq, const void *d, unsigned dlen)
{
    if (!cur_rb) return;
    uint32_t lf = 4 + dlen;
    memcpy(cur_rb + cur_off, &lf, 4);
    cur_rb[cur_off + 4] = cmd; cur_rb[cur_off + 5] = grp;
    cur_rb[cur_off + 6] = (uint8_t)seq; cur_rb[cur_off + 7] = (uint8_t)(seq >> 8);
    if (dlen) memcpy(cur_rb + cur_off + 8, d, dlen);
    cur_off += (lf + 4 + 63) & ~63u;
}

static void rb_end(void)
{
    if (!cur_rb) return;
    uint32_t marker = 0x55550000u;
    if (cur_off + 4 <= 4096) memcpy(cur_rb + cur_off, &marker, 4);
    uint32_t *used = (uint32_t *)(uintptr_t)rd64(ci + 32);
    used[used_wr & 255] = cur_vid;
    used_wr++;
    uint16_t closed = (uint16_t)(used_wr & 255);
    memcpy((void *)(uintptr_t)rd64(ci + 40), &closed, 2);
    cur_rb = NULL;
}

static void send_alive(void)
{
    uint8_t p[144];
    memset(p, 0, sizeof p);
    uint16_t status = mode == M_BADALIVE ? 0xdead : 0xcafe;
    memcpy(p, &status, 2);
    uint32_t v = 77, mn = 0x2753b721, errtbl = 0x405000, scd = 0x806000, umac = 77;
    memcpy(p + 4, &v, 4); memcpy(p + 8, &mn, 4); p[12] = 0; p[13] = 1;
    memcpy(p + 20, &errtbl, 4); memcpy(p + 40, &scd, 4);
    memcpy(p + 100, &umac, 4); memcpy(p + 104, &mn, 4);
    rb_begin(); rb_add(0, 0x01, 0x8000, p, sizeof p); rb_end();
    alive_sent = true;
    printf("[mock] ALIVE notification delivered\n");
}

static void process_cmds(unsigned wptr)
{
    struct { uint16_t n; uint8_t raw[250]; uint32_t pad; } __attribute__((packed)) *tfd = (void *)(uintptr_t)rd64(ci + 48);
    while (cmd_rd != wptr) {
        uint8_t *t = (uint8_t *)tfd + (size_t)cmd_rd * 256;
        uint16_t ntb; memcpy(&ntb, t, 2);
        uint8_t buf[512];
        unsigned total = 0;
        for (unsigned i = 0; i < ntb && i < 25; i++) {
            uint16_t l; uint64_t a;
            memcpy(&l, t + 2 + i * 10, 2); memcpy(&a, t + 4 + i * 10, 8);
            if (i == 0 && l != 20 && !(ntb == 1 && l < 20)) BUG("TB0 length %u", l);
            if (total + l > sizeof buf) { BUG("command too long"); break; }
            memcpy(buf + total, (void *)(uintptr_t)a, l);
            total += l;
        }
        uint8_t cmd = buf[0], grp = buf[1];
        uint16_t seq = (uint16_t)(buf[2] | buf[3] << 8), len = (uint16_t)(buf[4] | buf[5] << 8);
        if (total != 8u + len) BUG("command %02x/%02x: TBs carry %u bytes, header says %u", grp, cmd, total, 8u + len);
        if (seq != cmd_rd) BUG("command %02x/%02x: sequence %04x for queue slot %u", grp, cmd, seq, cmd_rd);
        printf("[mock] command group %02x cmd %02x seq %04x len %u (%u TBs)\n", grp, cmd, seq, len, ntb);
        uint8_t resp[64];
        memset(resp, 0, sizeof resp);
        unsigned rl = 4;
        if (grp == 0xc && cmd == 2) {
            resp[4] = 0x34; resp[5] = 0x12; resp[6] = 1; resp[7] = 2;
            resp[8] = 0xff; resp[12] = 3; resp[16] = 3;
            rl = 24;
        } else if (grp == 0 && cmd == 3) {
            memcpy(resp, buf + 8, len);
            rl = len;
        } else if (grp == 2 && cmd == 3) {
            uint32_t fl; memcpy(&fl, buf + 8, 4);
            if (fl != 2) BUG("INIT_EXTENDED_CFG flags %08x", fl);
        }
        rb_begin();
        rb_add(grp, cmd, seq, resp, rl);
        if (grp == 0xc && cmd == 0 && mode != M_NOINIT) {
            uint8_t z[8] = { 0 };
            rb_add(0, 0x04, 0x8000, z, 8);                /* INIT_COMPLETE_NOTIF in the same buffer */
        }
        rb_end();
        cmd_rd = (cmd_rd + 1) & 31;
    }
}

void mock_wr(uint32_t off, uint32_t v)
{
    if (mode == M_DEADHW)
        return;
    switch (off) {
    case 0x008: inta &= ~v; return;
    case 0x024:
        csr[off / 4] = v;
        if (v & 4) csr[off / 4] |= 1;
        if (v & 8) csr[off / 4] |= 1;
        return;
    case 0x020:
        csr[off / 4] = v;
        stop_master = v & 0x200;
        return;
    case 0x040: ctxt_ba = (ctxt_ba & ~0xffffffffull) | v; return;
    case 0x044:
        ctxt_ba = (ctxt_ba & 0xffffffffull) | (uint64_t)v << 32;
        return;
    case 0x40c: memptr = v; return;
    case 0x444: waddr = v & 0xfffff; return;
    case 0x448: raddr = v & 0xfffff; return;
    case 0x44c:
        prph[waddr / 4] = v;
        if (waddr == 0x05c44 && v == 1) {
            if (!ctxt_ba) { BUG("CPU_INIT_RUN before CTXT_INFO_BA was written"); return; }
            check_ctxt();
            booted = true;
            if (mode != M_NOALIVE) {
                if (!(csr[0x00c / 4] & 1)) BUG("ALIVE cause not enabled in INT_MASK (%08x)", csr[0x00c / 4]);
                inta |= 1;
                alive_wanted = true;
            }
        }
        return;
    case 0x460: process_cmds(v & 0xff); return;
    case 0x010: return;                                /* FH_INT_STATUS: write 1 to clear, nothing latched here */
    case 0x1c80:
        free_wptr = v;
        free_announced = true;
        if (alive_wanted && !alive_sent) send_alive();
        return;
    default: csr[off / 4 % (0x2000 / 4)] = v; return;
    }
}

static void put_line(const char *l) { printf("%s\n", l); }

/* ---------- test driver ---------- */
int main(int argc, char **argv)
{
    const char *m = argc > 1 ? argv[1] : "ok";
    if (!strcmp(m, "ok")) mode = M_OK;
    else if (!strcmp(m, "noalive")) mode = M_NOALIVE;
    else if (!strcmp(m, "deadhw")) mode = M_DEADHW;
    else if (!strcmp(m, "nofw")) mode = M_NOFW;
    else if (!strcmp(m, "noinit")) mode = M_NOINIT;
    else if (!strcmp(m, "badalive")) mode = M_BADALIVE;
    else if (!strcmp(m, "hwerr")) mode = M_HWERR;
    else if (!strcmp(m, "badid")) mode = M_BADID;      /* WP-295: Intel class-0280 function with an id that is not in the table */
    else { printf("unknown mode %s\n", m); return 2; }
    if (argc > 2) fwdir = argv[2];
    prph = calloc(1 << 18, 4);

    /* the real firmware file, for the section comparison */
    {
        char path[300];
        snprintf(path, sizeof path, "%s/iwlwifi-QuZ-a0-hr-b0-77.ucode", fwdir);
        FILE *f = fopen(path, "rb");
        if (f) {
            fseek(f, 0, SEEK_END); long n = ftell(f); fseek(f, 0, SEEK_SET);
            modelfw_buf = malloc((size_t)n);
            if (fread(modelfw_buf, 1, (size_t)n, f) != (size_t)n) return 2;
            fclose(f);
            /* check_ctxt() reparses with length 0 on purpose-free path: parse once here */
            iwl_fw_parse(modelfw_buf, (size_t)n, &modelfw);
        }
    }
    /* PCI config space: vendor/device, status with capability list, PM cap @0x40, PCIe cap @0x50 */
    cfg[0] = 0x86; cfg[1] = 0x80; cfg[2] = 0xf0; cfg[3] = 0x06;
    cfg[8] = 0x00; cfg[0x0b] = 0x02; cfg[0x0a] = 0x80;
    cfg[6] = 0x10; cfg[0x34] = 0x40;
    cfg[0x40] = 0x01; cfg[0x41] = 0x50; cfg[0x44] = 0x00;
    cfg[0x50] = 0x10; cfg[0x51] = 0x00; cfg[0x60] = 0x03;   /* link control: ASPM L0s+L1 on */
    struct pci_info e;
    memset(&e, 0, sizeof e);
    e.dev.vendor = 0x8086; e.dev.device = 0x06f0; e.dev.class_code = 2; e.dev.subclass = 0x80; e.dev.bus = 0; e.dev.slot = 20; e.dev.func = 3;
    e.sub_vendor = 0x8086; e.sub_device = 0x0074;

    if (mode == M_BADID) e.dev.device = 0x1234;
    if (!iwl_candidate(&e)) { printf("iwl_candidate failed\n"); return 1; }
    if (mode != M_BADID && !iwl_match(0x8086, 0x06f0)) { printf("iwl_match failed\n"); return 1; }
    if (iwl_match(0x8086, 0x1234) || iwl_match(0x10ec, 0x06f0)) { printf("iwl_match accepts a wrong id\n"); return 1; }
    iwl_probe(&e);
    printf("\n---- diagnostic report ----\n");
    iwl_diag_lines(put_line);
    printf("\n---- driver log ----\n");
    static char logb[9000];
    size_t n = iwl_log_dump(logb, sizeof logb - 1);
    logb[n] = 0;
    fputs(logb, stdout);
    struct wifi_status st;
    iwl_ctl(WIFI_STATUS, &st, 1);
    printf("---- status: chip \"%s\" state %u message \"%s\"\n%s", st.chip, st.state, st.message, st.counters);

    if (mode == M_OK && iwl_running()) {
        /* late notifications after start-up are drained by the tick hook */
        for (int i = 0; i < 3; i++) {
            rb_begin(); uint8_t d[16] = { 1, 2, 3 }; rb_add(0, 0xf7, 0x8000, d, 16); rb_add(1, 0x47, 0x8000, d, 8); rb_end();
        }
        for (int i = 0; i < 4; i++) iwl_poll();
        iwl_ctl(WIFI_STATUS, &st, 1);
        printf("---- after ticks:\n%s", st.counters);
        if (!iwl_running()) BUG("driver not running at the end");
        if (strstr(st.counters, "rx packets 0")) BUG("tick hook did not drain late notifications");
    } else {
        if (iwl_running()) BUG("driver claims to run in failure mode %s", m);
        printf("diag: %s\n", iwl_diag());
    }
    printf("\niwlmock %s: %s\n", m, bad ? "FAIL" : "PASS");
    return bad ? 1 : 0;
}
