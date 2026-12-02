/* Busy-wait delays, MMIO mappings and DMA pages for device drivers. */
#include "hw.h"
#include "arch.h"
#include "mm.h"
#include "lib.h"

#define MMIO_BASE 0xFFFFE00000000000ULL

static uint64_t mmio_next = MMIO_BASE;

uint64_t tsc_now_us(void)
{
    if (cpu.tsc_mhz)
        return rdtsc() / cpu.tsc_mhz;
    return timer_ticks() * 1000;
}

void udelay(uint64_t us)
{
    if (!cpu.tsc_mhz) {
        for (uint64_t i = 0; i < us; i++)
            io_wait();
        return;
    }
    uint64_t end = rdtsc() + us * cpu.tsc_mhz;
    while (rdtsc() < end)
        cpu_relax();
}

void mdelay(uint64_t ms)
{
    udelay(ms * 1000);
}

void *mmio_map(uint64_t phys, uint64_t size)
{
    uint64_t off = phys & (PAGE_SIZE - 1);
    uint64_t base = phys - off;
    uint64_t len = ALIGN_UP(size + off, PAGE_SIZE);
    uint64_t va = mmio_next;
    for (uint64_t o = 0; o < len; o += PAGE_SIZE)
        if (vmm_map(kernel_pml4, va + o, base + o, PTE_W | PTE_PCD | PTE_PWT | vmm_nx()) < 0)
            return NULL;
    mmio_next += len + PAGE_SIZE;               /* leave an unmapped guard page */
    return (void *)(va + off);
}

/* Write-combining MMIO mapping (IA32_PAT entry 1: PWT=1, PCD=0) for GPU VRAM BAR1 apertures. */
void *mmio_map_wc(uint64_t phys, uint64_t size)
{
    uint64_t off = phys & (PAGE_SIZE - 1);
    uint64_t base = phys - off;
    uint64_t len = ALIGN_UP(size + off, PAGE_SIZE);
    uint64_t va = mmio_next;
    for (uint64_t o = 0; o < len; o += PAGE_SIZE)
        if (vmm_map(kernel_pml4, va + o, base + o, PTE_W | PTE_PWT | vmm_nx()) < 0)
            return NULL;
    mmio_next += len + PAGE_SIZE;               /* leave an unmapped guard page */
    return (void *)(va + off);
}

/* WP-216: boot timeline. rdtsc is recorded at each milestone (cheap, works with interrupts
 * off and before the TSC is calibrated); boot_stamp_report() prints ms since the first stamp. */
#define MAX_STAMPS 24
static struct { const char *label; uint64_t tsc; } stamps[MAX_STAMPS];
static int nstamps, nreported;

void boot_stamp(const char *label)
{
    if (nstamps < MAX_STAMPS) {
        stamps[nstamps].label = label;
        stamps[nstamps].tsc = rdtsc();
        nstamps++;
    }
}

void boot_stamp_report(void)
{
    if (!cpu.tsc_mhz || !nstamps)
        return;
    for (; nreported < nstamps; nreported++)
        kprintf("BOOTTIME: %6lu ms  %s\n",
                (unsigned long)((stamps[nreported].tsc - stamps[0].tsc) / ((uint64_t)cpu.tsc_mhz * 1000)),
                stamps[nreported].label);
}

uint64_t dma_alloc_page(void)
{
    uint64_t held[16];
    int n = 0;
    uint64_t p = 0;
    while (n < 16) {
        p = pmm_alloc_zero();
        if (!p || p < 0x100000000ULL)
            break;
        held[n++] = p;                          /* above 4 GiB: keep looking */
        p = 0;
    }
    for (int i = 0; i < n; i++)
        pmm_free(held[i]);
    return p;
}
