/* Global descriptor table and task state segment: one GDT + TSS per CPU (WP-244). */
#include "arch.h"
#include "lib.h"
#include "smp.h"

struct gdt_ptr {
    uint16_t limit;
    uint64_t base;
} PACKED;

/* The BSP's IST stacks are static (it runs before the heap exists); APs allocate theirs. */
static uint8_t df_stack[8192] __attribute__((aligned(16)));
static uint8_t nmi_stack[4096] __attribute__((aligned(16)));

struct cpu cpus[MAX_CPUS];

void gdt_load_cpu(struct cpu *c)
{
    uint64_t *gdt = c->gdt;
    struct tss64 *tss = &c->tss;

    gdt[0] = 0;
    gdt[1] = 0x00AF9A000000FFFFULL;   /* 0x08 kernel code (64-bit)   */
    gdt[2] = 0x00CF92000000FFFFULL;   /* 0x10 kernel data            */
    gdt[3] = 0x00CFF2000000FFFFULL;   /* 0x18 user data, DPL 3       */
    gdt[4] = 0x00AFFA000000FFFFULL;   /* 0x20 user code, DPL 3       */

    uint64_t rsp0 = tss->rsp[0];      /* survive a reload of an already running CPU */
    memset(tss, 0, sizeof *tss);
    tss->rsp[0] = rsp0;
    tss->iomap_base = sizeof *tss;    /* no I/O permission bitmap    */
    if (c->id == 0 && !c->df_stack) {
        c->df_stack = df_stack;
        c->nmi_stack = nmi_stack;
    }
    tss->ist[0] = (uint64_t)c->df_stack + (c->id == 0 ? sizeof df_stack : 8192);    /* IST1: double fault */
    tss->ist[1] = (uint64_t)c->nmi_stack + (c->id == 0 ? sizeof nmi_stack : 4096);  /* IST2: NMI          */

    uint64_t base = (uint64_t)tss, limit = sizeof *tss - 1;
    gdt[5] = (limit & 0xFFFF) | ((base & 0xFFFFFF) << 16) | (0x89ULL << 40) |
             (((limit >> 16) & 0xF) << 48) | (((base >> 24) & 0xFF) << 56);
    gdt[6] = base >> 32;

    struct gdt_ptr ptr = { sizeof c->gdt - 1, (uint64_t)gdt };
    __asm__ volatile(
        "lgdt %0\n\t"
        "pushq $0x08\n\t"
        "leaq 1f(%%rip), %%rax\n\t"
        "pushq %%rax\n\t"
        "lretq\n"
        "1:\n\t"
        "movw $0x10, %%ax\n\t"
        "movw %%ax, %%ds\n\t"
        "movw %%ax, %%es\n\t"
        "movw %%ax, %%ss\n\t"
        "xorw %%ax, %%ax\n\t"
        "movw %%ax, %%fs\n\t"
        "movw %%ax, %%gs\n\t"
        :: "m"(ptr) : "rax", "memory");
    __asm__ volatile("ltr %w0" :: "r"((uint16_t)0x28));
    /* Loading a selector into GS cleared its base: point it at this CPU's struct now.
     * KERNEL_GS_BASE holds the (empty) user GS base while we are in the kernel. */
    wrmsr(0xC0000101, (uint64_t)c);
    wrmsr(0xC0000102, 0);
}

void gdt_init(void)
{
    cpus[0].self = &cpus[0];
    cpus[0].id = 0;
    gdt_load_cpu(&cpus[0]);
}

void tss_set_rsp0(uint64_t rsp0)
{
    struct cpu *c = this_cpu();
    c->tss.rsp[0] = rsp0;
    c->kstack_top = rsp0;
}
