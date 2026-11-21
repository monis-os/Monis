/* The linear framebuffer set up by GRUB (VBE): mapping, back buffer, blits. */
#include "gfx.h"
#include "mm.h"
#include "arch.h"
#include "lib.h"
#include "multiboot2.h"
#include "prof.h"
#include "hw.h"
#include "pci.h"

void fb_copy_nt(void *dst, const void *src, size_t bytes);   /* arch/fbcopy.asm: movntdq, bytes % 64 == 0, dst 16-aligned */

#define FB_VBASE 0xFFFFD00000000000ULL

/* Terminal colors (VGA order) used on the framebuffer: a soft dark theme. */
const uint32_t term_palette[16] = {
    0x16181D, 0x3465A4, 0x4E9A06, 0x06989A, 0xCC3333, 0x8E5A9E, 0xC4A000, 0xD3D7CF,
    0x5C6370, 0x729FCF, 0x8AE234, 0x34E2E2, 0xEF5959, 0xC58CE0, 0xFCE94F, 0xFFFFFF,
};

static bool present;
static uint8_t *front;
static uint8_t *front_base;
static uint32_t width, height, pitch, bpp, bytespp;
static uint32_t hw_width, hw_height, hw_pitch;
static uint64_t mapped_size;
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
    front_base = (uint8_t *)(FB_VBASE + off);
    front = front_base;
    hw_width = width;
    hw_height = height;
    hw_pitch = pitch;
    mapped_size = size;

    back.px = kmalloc((size_t)width * height * 4);
    if (!back.px)
        return;
    back.w = (int)width;
    back.h = (int)height;
    back.stride = (int)width;
    back.clip = (struct rect){ 0, 0, (int)width, (int)height };
    memset(back.px, 0, (size_t)width * height * 4);
}

/* Bochs / QEMU / VirtualBox VBE Dispi I/O ports (0x01CE / 0x01CF) */
#define VBE_DISPI_IOPORT_INDEX  0x01CE
#define VBE_DISPI_IOPORT_DATA   0x01CF
#define VBE_DISPI_INDEX_ID      0x0
#define VBE_DISPI_INDEX_XRES    0x1
#define VBE_DISPI_INDEX_YRES    0x2
#define VBE_DISPI_INDEX_BPP     0x3
#define VBE_DISPI_INDEX_ENABLE  0x4
#define VBE_DISPI_INDEX_VIRT_W  0x6
#define VBE_DISPI_INDEX_VIRT_H  0x7
#define VBE_DISPI_INDEX_X_OFF   0x8
#define VBE_DISPI_INDEX_Y_OFF   0x9
#define VBE_DISPI_ENABLED       0x01
#define VBE_DISPI_LFB_ENABLED   0x40

static void bga_write(uint16_t idx, uint16_t val)
{
    outw(VBE_DISPI_IOPORT_INDEX, idx);
    outw(VBE_DISPI_IOPORT_DATA, val);
}

static uint16_t bga_read(uint16_t idx)
{
    outw(VBE_DISPI_IOPORT_INDEX, idx);
    return inw(VBE_DISPI_IOPORT_DATA);
}

static bool bga_supported(void)
{
    uint16_t id = bga_read(VBE_DISPI_INDEX_ID);
    return id >= 0xB0C0 && id <= 0xB0C5;
}

/* WP-305: Runtime display resolution switching.
 * Uses Bochs/QEMU BGA hardware mode set when available, or hardware LFB viewport
 * scaling/centering on fixed VBE/GOP laptop panels. */
int fb_set_resolution(int new_w, int new_h)
{
    if (!present || !front_base || new_w < 640 || new_h < 480 || new_w > 3840 || new_h > 2160)
        return -1;
    if (new_w == (int)width && new_h == (int)height)
        return 0;

    bool use_bga = bga_supported();
    if (!use_bga && ((uint32_t)new_w > hw_width || (uint32_t)new_h > hw_height))
        return -1;

    uint32_t *new_px = kmalloc((size_t)new_w * new_h * 4);
    if (!new_px)
        return -1;
    memset(new_px, 0, (size_t)new_w * new_h * 4);

    uint32_t new_pitch = use_bga ? (uint32_t)new_w * bytespp : hw_pitch;
    uint64_t phys = bootinfo.fb.addr;
    uint64_t off = phys & (PAGE_SIZE - 1);
    uint64_t need_size = ALIGN_UP(off + (uint64_t)new_pitch * (uint32_t)(use_bga ? new_h : hw_height), PAGE_SIZE);
    if (need_size > mapped_size) {
        uint64_t flags = PTE_W | vmm_nx() | (pat_ok ? PTE_PWT : 0);
        for (uint64_t o = mapped_size; o < need_size; o += PAGE_SIZE)
            vmm_map(kernel_pml4, FB_VBASE + o, ALIGN_DOWN(phys, PAGE_SIZE) + o, flags);
        write_cr3(read_cr3());
        mapped_size = need_size;
    }

    if (use_bga) {
        bga_write(VBE_DISPI_INDEX_ENABLE, 0);
        bga_write(VBE_DISPI_INDEX_XRES, (uint16_t)new_w);
        bga_write(VBE_DISPI_INDEX_YRES, (uint16_t)new_h);
        bga_write(VBE_DISPI_INDEX_VIRT_W, (uint16_t)new_w);
        bga_write(VBE_DISPI_INDEX_VIRT_H, (uint16_t)new_h);
        bga_write(VBE_DISPI_INDEX_X_OFF, 0);
        bga_write(VBE_DISPI_INDEX_Y_OFF, 0);
        bga_write(VBE_DISPI_INDEX_BPP, (uint16_t)bpp);
        bga_write(VBE_DISPI_INDEX_ENABLE, VBE_DISPI_ENABLED | VBE_DISPI_LFB_ENABLED);
        front = front_base;
        pitch = new_pitch;
    } else {
        /* Clear full hardware panel and center the new viewport */
        memset(front_base, 0, (size_t)hw_pitch * hw_height);
        uint32_t xoff = (hw_width - (uint32_t)new_w) / 2;
        uint32_t yoff = (hw_height - (uint32_t)new_h) / 2;
        front = front_base + (size_t)yoff * hw_pitch + (size_t)xoff * bytespp;
        pitch = hw_pitch;
    }

    if (back.px)
        kfree(back.px);
    back.px = new_px;
    width = (uint32_t)new_w;
    height = (uint32_t)new_h;
    bootinfo.fb.width = width;
    bootinfo.fb.height = height;
    bootinfo.fb.pitch = pitch;
    back.w = new_w;
    back.h = new_h;
    back.stride = new_w;
    back.clip = (struct rect){ 0, 0, new_w, new_h };
    hwcompat_init();
    kprintf("FB: switched display resolution to %dx%d (%s)\n", new_w, new_h, use_bga ? "BGA modeset" : "LFB viewport");
    return 0;
}

/* Intel Gen9/10 Backlight PWM registers */
#define BLC_PWM_PCH_CTL2 0xC8254
#define BLC_PWM_PCH_CTL1 0xC8250
#define BLC_PWM_CPU_CTL2 0x48254
#define BLC_PWM_CPU_CTL  0x48250

static volatile uint8_t *intel_mmio = NULL;
static bool intel_probed = false;

static inline int clampi(int v, int lo, int hi)
{
    return v < lo ? lo : v > hi ? hi : v;
}

static void intel_backlight_init(void)
{
    if (intel_probed)
        return;
    intel_probed = true;
    struct pci_dev gpus[4];
    int n = pci_find_class(0x03, 0x00, 0x00, gpus, 4);
    for (int i = 0; i < n; i++) {
        if (gpus[i].vendor == 0x8086) {
            uint64_t bar = pci_bar(&gpus[i], 0);
            uint64_t sz = pci_bar_size(&gpus[i], 0);
            if (bar) {
                if (sz < 0x100000) sz = 0x100000;
                if (sz > 0x1000000) sz = 0x1000000;
                intel_mmio = (volatile uint8_t *)mmio_map(bar, sz);
                if (intel_mmio) {
                    kprintf("FB: Intel IGD mapped at %p (BAR0 %#lx, size %#lx)\n", (void *)intel_mmio, (unsigned long)bar, (unsigned long)sz);
                    return;
                }
            }
        }
    }
    struct pci_dev d = { 0, 2, 0, 0, 0, 0, 0, 0, NULL };
    uint32_t id = pci_read32(&d, 0);
    uint32_t cls = pci_read32(&d, 0x08);
    if ((id & 0xFFFF) == 0x8086 && ((cls >> 24) & 0xFF) == 0x03) {
        uint64_t bar = pci_bar(&d, 0);
        uint64_t sz = pci_bar_size(&d, 0);
        if (bar) {
            if (sz < 0x100000) sz = 0x100000;
            if (sz > 0x1000000) sz = 0x1000000;
            intel_mmio = (volatile uint8_t *)mmio_map(bar, sz);
            if (intel_mmio)
                kprintf("FB: Intel IGD at 00:02.0 mapped at %p (BAR0 %#lx)\n", (void *)intel_mmio, (unsigned long)bar);
        }
    }
}

static int fb_brightness = 1000;
static bool fb_night_light = false;

void fb_set_night_light(bool on)
{
    fb_night_light = on;
}

bool fb_get_night_light(void)
{
    return fb_night_light;
}

void fb_set_brightness(int b)
{
    if (b < 50) b = 50;
    if (b > 1000) b = 1000;
    fb_brightness = b;

    intel_backlight_init();
    if (intel_mmio) {
        uint32_t val = *(volatile uint32_t *)(intel_mmio + BLC_PWM_PCH_CTL2);
        uint32_t period = (val >> 16) & 0xFFFF;
        if (period == 0 || period == 0xFFFF) {
            val = *(volatile uint32_t *)(intel_mmio + BLC_PWM_CPU_CTL2);
            period = (val >> 16) & 0xFFFF;
        }
        if (period == 0 || period == 0xFFFF) {
            period = 0x5EB2; /* standard 200 Hz - 1 kHz PWM period on Comet Lake */
        }
        uint32_t duty = (period * (uint32_t)clampi(b, 50, 1000)) / 1000;
        *(volatile uint32_t *)(intel_mmio + BLC_PWM_PCH_CTL2) = (period << 16) | (duty & 0xFFFF);
        *(volatile uint32_t *)(intel_mmio + BLC_PWM_CPU_CTL2) = (period << 16) | (duty & 0xFFFF);
        *(volatile uint32_t *)(intel_mmio + BLC_PWM_PCH_CTL1) |= 0x80000000u; /* Enable */
        *(volatile uint32_t *)(intel_mmio + BLC_PWM_CPU_CTL) |= 0x80000000u;
    }
}

int fb_get_brightness(void)
{
    return fb_brightness;
}

static void fb_copy_line_wc(uint8_t *dst, const uint32_t *src, size_t n)
{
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
    if (n)
        memcpy(dst, src, n);
}

void fb_blit_src(const uint32_t *src_base, int src_stride, int sx, int sy, struct rect r)
{
    if (!present || !src_base)
        return;
    struct rect clipped = rect_intersect(r, (struct rect){ 0, 0, (int)width, (int)height });
    if (rect_empty(clipped))
        return;
    sx += clipped.x - r.x;
    sy += clipped.y - r.y;
    r = clipped;
    int b_lvl = fb_brightness;
    if (b_lvl < 150) b_lvl = 150;
    if (b_lvl > 1000) b_lvl = 1000;
    /* When Intel hardware PWM backlight is mapped, hardware dims the panel directly
     * so we never touch pixels in software. Even when software dimming is used,
     * scale into an L1-cached row buffer first so VRAM always gets 16-byte WC bursts. */
    bool sw_dim = (!intel_mmio && b_lvl < 1000);
    bool warm = fb_night_light;
    uint32_t b_q8 = sw_dim ? ((uint32_t)b_lvl * 256 / 1000) : 256;
    uint32_t r_q8 = b_q8;
    uint32_t g_q8 = warm ? (b_q8 * 224 / 256) : b_q8;
    uint32_t bl_q8 = warm ? (b_q8 * 168 / 256) : b_q8;
    static uint32_t dim_row[4096];
    uint64_t t0 = rdtsc();
    for (int y = 0; y < r.h; y++) {
        const uint32_t *src = src_base + (size_t)(sy + y) * src_stride + sx;
        uint8_t *dst = front + (size_t)(r.y + y) * pitch + (size_t)r.x * bytespp;
        if (std32) {
            if (!sw_dim && !warm) {
                fb_copy_line_wc(dst, src, (size_t)r.w * 4);
            } else {
                int rem = r.w;
                const uint32_t *sp = src;
                uint8_t *dp = dst;
                while (rem > 0) {
                    int chunk = rem > 4096 ? 4096 : rem;
                    for (int i = 0; i < chunk; i++) {
                        uint32_t c = sp[i];
                        uint32_t rc = (((c >> 16) & 0xFF) * r_q8 >> 8) << 16;
                        uint32_t gc = (((c >> 8) & 0xFF) * g_q8 >> 8) << 8;
                        uint32_t bc = ((c & 0xFF) * bl_q8 >> 8);
                        dim_row[i] = (c & 0xFF000000) | rc | gc | bc;
                    }
                    fb_copy_line_wc(dp, dim_row, (size_t)chunk * 4);
                    sp += chunk;
                    dp += (size_t)chunk * 4;
                    rem -= chunk;
                }
            }
        } else {
            for (int i = 0; i < r.w; i++) {
                uint32_t c = src[i];
                if (sw_dim) {
                    uint32_t rb = ((c & 0x00FF00FF) * b_q8 >> 8) & 0x00FF00FF;
                    uint32_t g  = ((c & 0x0000FF00) * b_q8 >> 8) & 0x0000FF00;
                    c = (c & 0xFF000000) | rb | g;
                }
                put_front(dst + (size_t)i * bytespp, pack(c));
            }
        }
    }
    prof_blit(rdtsc() - t0, (uint64_t)r.w * r.h * bytespp);
}

void fb_blit_src_scaled(const uint32_t *src_base, int src_stride, int sx, int sy, int sw, int sh, int dx, int dy, int scale)
{
    if (!present || !src_base || !std32 || sw <= 0 || sh <= 0 || scale < 2 || scale > 3)
        return;
    int b_lvl = fb_brightness;
    if (b_lvl < 150) b_lvl = 150;
    if (b_lvl > 1000) b_lvl = 1000;
    bool sw_dim = (!intel_mmio && b_lvl < 1000);
    bool warm = fb_night_light;
    uint32_t b_q8 = sw_dim ? ((uint32_t)b_lvl * 256 / 1000) : 256;
    uint32_t r_q8 = b_q8;
    uint32_t g_q8 = warm ? (b_q8 * 224 / 256) : b_q8;
    uint32_t bl_q8 = warm ? (b_q8 * 168 / 256) : b_q8;
    static uint32_t row_sc[4096];
    int max_sw = ((int)width - dx) / scale;
    if (max_sw <= 0)
        return;
    if (sw > max_sw) sw = max_sw;
    if (sw * scale > 4096) sw = 4096 / scale;
    uint64_t t0 = rdtsc();
    for (int y = 0; y < sh; y++) {
        int out_y = dy + y * scale;
        if (out_y >= (int)height)
            break;
        const uint32_t *src = src_base + (size_t)(sy + y) * src_stride + sx;
        if (scale == 2 && !sw_dim && !warm) {
            uint64_t *d64 = (uint64_t *)row_sc;
            for (int i = 0; i < sw; i++) {
                uint64_t c = src[i];
                d64[i] = c | (c << 32);
            }
        } else {
            uint32_t *dp = row_sc;
            for (int i = 0; i < sw; i++) {
                uint32_t c = src[i];
                if (sw_dim || warm) {
                    uint32_t rc = (((c >> 16) & 0xFF) * r_q8 >> 8) << 16;
                    uint32_t gc = (((c >> 8) & 0xFF) * g_q8 >> 8) << 8;
                    uint32_t bc = ((c & 0xFF) * bl_q8 >> 8);
                    c = (c & 0xFF000000) | rc | gc | bc;
                }
                dp[0] = c; dp[1] = c;
                if (scale == 3) dp[2] = c;
                dp += scale;
            }
        }
        size_t bytes = (size_t)sw * (size_t)scale * 4;
        uint8_t *dst0 = front + (size_t)out_y * pitch + (size_t)dx * 4;
        for (int r = 0; r < scale && out_y + r < (int)height; r++)
            fb_copy_line_wc(dst0 + (size_t)r * pitch, row_sc, bytes);
    }
    prof_blit(rdtsc() - t0, (uint64_t)sw * sh * (uint64_t)scale * (uint64_t)scale * 4);
}

void fb_blit(struct rect r)
{
    if (!present || !back.px)
        return;
    fb_blit_src(back.px, back.stride, r.x, r.y, r);
}
