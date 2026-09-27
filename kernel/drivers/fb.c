/* The linear framebuffer set up by GRUB (VBE): mapping, back buffer, blits. */
#include "gfx.h"
#include "mm.h"
#include "arch.h"
#include "lib.h"
#include "multiboot2.h"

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
static bool std32;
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
    if (f->addr + (uint64_t)f->pitch * f->height > 0x100000000ULL)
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
    front = P2V(f->addr);                    /* uncached until fb_init() remaps it */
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
    if (!present)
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
    if (!present || x < 0 || y < 0 || x + 8 > (int)width || y + 16 > (int)height)
        return;
    uint32_t f = pack(fg), b = pack(bg);
    for (int r = 0; r < 16; r++) {
        uint8_t bits = font8x16[ch][r];
        uint8_t *row = front + (size_t)(y + r) * pitch + (size_t)x * bytespp;
        for (int c = 0; c < 8; c++)
            put_front(row + (size_t)c * bytespp, (bits & (0x80 >> c)) ? f : b);
    }
}

void fb_init(void)
{
    if (!present)
        return;
    uint64_t phys = bootinfo.fb.addr;
    uint64_t off = phys & (PAGE_SIZE - 1);
    uint64_t size = ALIGN_UP(off + (uint64_t)pitch * height, PAGE_SIZE);
    uint64_t flags = PTE_W | vmm_nx();

    /* Write-combining through the PAT: entry 1 (PWT=1, PCD=0) becomes WC. */
    uint32_t a, b, c, d;
    cpuid(1, 0, &a, &b, &c, &d);
    if (d & (1u << 16)) {
        uint64_t pat = rdmsr(0x277);
        pat = (pat & ~(0xFFULL << 8)) | (0x01ULL << 8);
        wrmsr(0x277, pat);
        __asm__ volatile("wbinvd" ::: "memory");
        flags |= PTE_PWT;
    }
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
    for (int y = r.y; y < r.y + r.h; y++) {
        const uint32_t *src = back.px + (size_t)y * back.stride + r.x;
        uint8_t *dst = front + (size_t)y * pitch + (size_t)r.x * bytespp;
        if (std32) {
            memcpy(dst, src, (size_t)r.w * 4);
        } else {
            for (int i = 0; i < r.w; i++)
                put_front(dst + (size_t)i * bytespp, pack(src[i]));
        }
    }
}
