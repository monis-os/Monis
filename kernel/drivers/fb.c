/* The linear framebuffer set up by GRUB (VBE): mapping, back buffer, blits. */
#include "gfx.h"
#include "mm.h"
#include "arch.h"
#include "lib.h"
#include "multiboot2.h"
#include "prof.h"

void fb_copy_nt(void *dst, const void *src, size_t bytes);   /* arch/fbcopy.asm: movntdq, bytes % 64 == 0, dst 16-aligned */

#define FB_VBASE 0xFFFFD00000000000ULL

/* Terminal colors (VGA order) used on the framebuffer: a soft dark theme. */
const uint32_t term_palette[16] = {
    0x16181D, 0x3465A4, 0x4E9A06, 0x06989A, 0xCC3333, 0x8E5A9E, 0xC4A000, 0xD3D7CF,
    0x5C6370, 0x729FCF, 0x8AE234, 0x34E2E2, 0xEF5959, 0xC58CE0, 0xFCE94F, 0xFFFFFF,
};

static bool present;
static uint8_t *front;
static uint32_t width, height, pitch, bpp, bytespp;
static uint8_t rpos, rsize, gpos, gsize, bpos, bsize;
static bool std32, pat_ok;
bool fb_tune_old;
static struct surface back;

bool fb_present(void) { return present; }
int fb_width(void)    { return (int)width; }
int fb_height(void)   { return (int)height; }
int fb_bpp(void)      { return (int)bpp; }

struct surface *fb_backbuffer(void)
{
    return back.px ? &back : NULL;
}

bool fb_early_init(void)
{
    struct boot_fb *f = &bootinfo.fb;
    if (!f->present || f->type != MB2_FB_RGB)
        return false;
    if (f->bpp != 32 && f->bpp != 24 && f->bpp != 16)
        return false;
    if (f->width < 640 || f->height < 480 || f->width > 4096 || f->height > 4096)
        return false;
    width = f->width;
    height = f->height;
    pitch = f->pitch;
    bpp = f->bpp;
    bytespp = bpp / 8;
    rpos = f->red_pos; rsize = f->red_size;
    gpos = f->green_pos; gsize = f->green_size;
    bpos = f->blue_pos; bsize = f->blue_size;
    if (!rsize || !gsize || !bsize) {             /* no color layout given: assume xRGB */
        rpos = 16; gpos = 8; bpos = 0;
        rsize = gsize = bsize = 8;
        if (bpp == 16) {
            rpos = 11; gpos = 5; rsize = 5; gsize = 6; bsize = 5;
        }
    }
    std32 = bpp == 32 && rpos == 16 && gpos == 8 && bpos == 0;
    /* Below 4 GiB the direct map reaches the framebuffer for the early boot console; a framebuffer
     * above 4 GiB (some GOP setups) has no early mapping: nothing is drawn until fb_init() maps it. */
    front = (f->addr + (uint64_t)f->pitch * f->height <= 0x100000000ULL) ? P2V(f->addr) : NULL;
    present = true;
    return true;
}

static inline uint32_t pack(uint32_t rgb)
{
    if (std32)
        return rgb;
    uint32_t r = (rgb >> 16) & 0xFF, g = (rgb >> 8) & 0xFF, b = rgb & 0xFF;
    return ((r >> (8 - rsize)) << rpos) | ((g >> (8 - gsize)) << gpos) | ((b >> (8 - bsize)) << bpos);
}

static inline void put_front(uint8_t *p, uint32_t v)
{
    if (bytespp == 4) {
        *(volatile uint32_t *)p = v;
    } else if (bytespp == 3) {
        p[0] = (uint8_t)v;
        p[1] = (uint8_t)(v >> 8);
        p[2] = (uint8_t)(v >> 16);
    } else {
        *(volatile uint16_t *)p = (uint16_t)v;
    }
}

void fb_fill_front(int x, int y, int w, int h, uint32_t rgb)
{
    if (!present || !front)
        return;
    uint32_t v = pack(rgb);
    for (int r = 0; r < h; r++) {
        if (y + r < 0 || y + r >= (int)height)
            continue;
        uint8_t *row = front + (size_t)(y + r) * pitch;
        for (int c = 0; c < w; c++) {
            if (x + c < 0 || x + c >= (int)width)
                continue;
            put_front(row + (size_t)(x + c) * bytespp, v);
        }
    }
}

void fb_glyph_front(int x, int y, uint8_t ch, uint32_t fg, uint32_t bg)
{
    if (!present || !front || x < 0 || y < 0 || x + 8 > (int)width || y + 16 > (int)height)
        return;
    uint32_t f = pack(fg), b = pack(bg);
    for (int r = 0; r < 16; r++) {
        uint8_t bits = font8x16[ch][r];
        uint8_t *row = front + (size_t)(y + r) * pitch + (size_t)x * bytespp;
        for (int c = 0; c < 8; c++)
            put_front(row + (size_t)c * bytespp, (bits & (0x80 >> c)) ? f : b);
    }
}

/* Program IA32_PAT with the standard Linux layout (PA0 WB, PA1 WC, PA2 UC-, PA3 UC, then the same again),
 * so a PTE with PWT=1, PCD=0 is write-combining. Must run on every CPU (call it again for each AP once
 * SMP exists) and before the first WC mapping is used. Returns false if the CPU has no PAT. */
bool pat_init_cpu(void)
{
    uint32_t a, b, c, d;
    cpuid(1, 0, &a, &b, &c, &d);
    if (!(d & (1u << 16)))
        return false;
    wrmsr(0x277, 0x0007010600070106ULL);
    __asm__ volatile("wbinvd" ::: "memory");
    write_cr3(read_cr3());
    return true;
}

/* MTRR view of the framebuffer range: returns the type of the first valid variable MTRR that covers
 * the range (or 0xFF if none), and the default type through *deftype. */
static int mtrr_probe(uint64_t phys, uint64_t size, uint64_t *deftype, int *nvar, int *freeidx)
{
    uint32_t a, b, c, d;
    cpuid(1, 0, &a, &b, &c, &d);
    *deftype = 0xFF;
    *nvar = 0;
    *freeidx = -1;
    if (!(d & (1u << 12)))
        return 0xFE;                                  /* no MTRRs */
    *deftype = rdmsr(0x2FF) & 0xFF;
    int vcnt = (int)(rdmsr(0xFE) & 0xFF);
    *nvar = vcnt;
    int hit = 0xFF;
    for (int i = 0; i < vcnt && i < 16; i++) {
        uint64_t base = rdmsr(0x200 + 2 * (uint32_t)i), mask = rdmsr(0x201 + 2 * (uint32_t)i);
        if (!(mask & (1ULL << 11))) {
            if (*freeidx < 0)
                *freeidx = i;
            continue;
        }
        uint64_t m = mask & 0x000FFFFFFFFFF000ULL, bs = base & 0x000FFFFFFFFFF000ULL;
        /* overlap test for a power-of-two region [bs, bs + len) where len = lowest set bit of m, inverted */
        uint64_t len = (~m + 1) & 0x000FFFFFFFFFFFFFULL;
        if (!len)
            len = 1ULL << 52;
        if (phys < bs + len && phys + size > bs) {
            int t = (int)(base & 0xFF);
            if (hit == 0xFF || t == 0)
                hit = t;                              /* UC (0) wins any overlap */
        }
    }
    return hit;
}

static bool mtrr_set_wc(int idx, uint64_t base, uint64_t len)
{
    uint64_t def = rdmsr(0x2FF);
    uint64_t cr0 = read_cr0();
    write_cr0(cr0 | (1ULL << 30));                    /* CD: no caching while the MTRRs change */
    __asm__ volatile("wbinvd" ::: "memory");
    wrmsr(0x2FF, def & ~(1ULL << 11));                /* MTRRs off */
    wrmsr(0x200 + 2 * (uint32_t)idx, base | 1);       /* WC */
    wrmsr(0x201 + 2 * (uint32_t)idx, (~(len - 1) & 0x000FFFFFFFFFF000ULL) | (1ULL << 11));
    __asm__ volatile("wbinvd" ::: "memory");
    wrmsr(0x2FF, def | (1ULL << 11));
    write_cr0(cr0);
    write_cr3(read_cr3());
    return true;
}


static uint64_t bench_once(bool nt)
{
    bool save = fb_tune_old;
    fb_tune_old = !nt;
    uint64_t t0 = rdtsc();
    fb_blit((struct rect){ 0, 0, (int)width, (int)height });
    uint64_t dt = rdtsc() - t0;
    fb_tune_old = save;
    return dt;
}

/* Called once while the screen is still pure black: times a full-screen blit (non-temporal and rep movsb)
 * and, if the framebuffer is not write-combining in practice, tries an MTRR WC range as a fallback. */
void fb_bench(void)
{
    if (!present || !back.px || !cpu.tsc_mhz)
        return;
    uint64_t bytes = (uint64_t)width * height * bytespp;
    uint64_t nt = bench_once(true), mv = bench_once(false);
    uint64_t nt_mbs = nt ? bytes * cpu.tsc_mhz / nt : 0, mv_mbs = mv ? bytes * cpu.tsc_mhz / mv : 0;
    uint64_t deftype;
    int nvar, freeidx;
    int hit = mtrr_probe(bootinfo.fb.addr, bytes, &deftype, &nvar, &freeidx);
    kprintf("FB: %ux%u pitch %u at %lx (%s): blit %lu MB/s non-temporal, %lu MB/s rep movsb; PAT-WC %s, MTRR default %lx, "
            "%d variable, fb range type %x\n", width, height, pitch, (unsigned long)bootinfo.fb.addr,
            bootinfo.fb.addr >= 0x100000000ULL ? "above 4 GiB" : "below 4 GiB", (unsigned long)nt_mbs,
            (unsigned long)mv_mbs, pat_ok ? "on" : "unavailable", (unsigned long)deftype, nvar, hit);
    uint64_t best = nt_mbs > mv_mbs ? nt_mbs : mv_mbs;
    if (best >= 500 || hit == 0xFE || !pat_ok)
        return;                                      /* fast enough (or nothing we can do) */
    /* Slow: the memory type is effectively uncached. Try an MTRR write-combining range, but only when it
     * is safe: nothing else covers the range, the range is a naturally aligned power of two, a free
     * MTRR exists, and it is not RAM. */
    uint64_t len = 1ULL << 20;
    while (len < bytes)
        len <<= 1;
    uint64_t base = bootinfo.fb.addr;
    if (hit != 0xFF || freeidx < 0 || (base & (len - 1)) || base < 0x100000000ULL / 2 ||
        (hit == 0xFF && deftype != 0)) {
        kprintf("FB: slow (%lu MB/s) but no safe MTRR WC fix (cover %x, free slot %d, align %s)\n", (unsigned long)best,
                hit, freeidx, (base & (len - 1)) ? "bad" : "ok");
        return;
    }
    mtrr_set_wc(freeidx, base, len);
    uint64_t nt2 = bench_once(true);
    kprintf("FB: MTRR %d set to write-combining for %lx+%lx: blit now %lu MB/s\n", freeidx, (unsigned long)base,
            (unsigned long)len, (unsigned long)(nt2 ? bytes * cpu.tsc_mhz / nt2 : 0));
}

void fb_init(void)
{
    if (!present)
        return;
    uint64_t phys = bootinfo.fb.addr;
    uint64_t off = phys & (PAGE_SIZE - 1);
    uint64_t size = ALIGN_UP(off + (uint64_t)pitch * height, PAGE_SIZE);
    uint64_t flags = PTE_W | vmm_nx();

    /* Write-combining through the PAT: entry 1 (PWT=1, PCD=0) is WC. */
    pat_ok = pat_init_cpu();
    if (pat_ok)
        flags |= PTE_PWT;
    for (uint64_t o = 0; o < size; o += PAGE_SIZE)
        vmm_map(kernel_pml4, FB_VBASE + o, ALIGN_DOWN(phys, PAGE_SIZE) + o, flags);
    write_cr3(read_cr3());
    front = (uint8_t *)(FB_VBASE + off);

    back.px = kmalloc((size_t)width * height * 4);
    if (!back.px)
        return;
    back.w = (int)width;
    back.h = (int)height;
    back.stride = (int)width;
    back.clip = (struct rect){ 0, 0, (int)width, (int)height };
    memset(back.px, 0, (size_t)width * height * 4);
}

void fb_blit(struct rect r)
{
    if (!present || !back.px)
        return;
    r = rect_intersect(r, (struct rect){ 0, 0, (int)width, (int)height });
    if (rect_empty(r))
        return;
    uint64_t t0 = rdtsc();
    for (int y = r.y; y < r.y + r.h; y++) {
        const uint32_t *src = back.px + (size_t)y * back.stride + r.x;
        uint8_t *dst = front + (size_t)y * pitch + (size_t)r.x * bytespp;
        if (std32) {
            /* WP-242: 16-byte non-temporal stores fill whole write-combining lines; head and tail by hand */
            size_t n = (size_t)r.w * 4;
            if (cpu.sse2 && n >= 128 && !fb_tune_old) {
                size_t head = (size_t)(-(uintptr_t)dst & 15);
                if (head) {
                    memcpy(dst, src, head);
                    dst += head;
                    src = (const uint32_t *)((const uint8_t *)src + head);
                    n -= head;
                }
                size_t body = n & ~(size_t)63;
                fb_copy_nt(dst, src, body);
                dst += body;
                src = (const uint32_t *)((const uint8_t *)src + body);
                n -= body;
            }
            memcpy(dst, src, n);
        } else {
            for (int i = 0; i < r.w; i++)
                put_front(dst + (size_t)i * bytespp, pack(src[i]));
        }
    }
    prof_blit(rdtsc() - t0, (uint64_t)r.w * r.h * bytespp);
}
