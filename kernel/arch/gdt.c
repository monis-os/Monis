/* Global descriptor table and task state segment. */
#include "arch.h"
#include "lib.h"

struct tss64 {
    uint32_t reserved0;
    uint64_t rsp[3];
    uint64_t reserved1;
    uint64_t ist[7];
    uint64_t reserved2;
    uint16_t reserved3;
    uint16_t iomap_base;
} PACKED;

struct gdt_ptr {
    uint16_t limit;
    uint64_t base;
} PACKED;

static uint64_t gdt[7];
static struct tss64 tss;
static uint8_t df_stack[8192] __attribute__((aligned(16)));
static uint8_t nmi_stack[4096] __attribute__((aligned(16)));

void gdt_init(void)
{
    gdt[0] = 0;
    gdt[1] = 0x00AF9A000000FFFFULL;   /* 0x08 kernel code (64-bit)   */
    gdt[2] = 0x00CF92000000FFFFULL;   /* 0x10 kernel data            */
    gdt[3] = 0x00CFF2000000FFFFULL;   /* 0x18 user data, DPL 3       */
    gdt[4] = 0x00AFFA000000FFFFULL;   /* 0x20 user code, DPL 3       */

    memset(&tss, 0, sizeof tss);
    tss.iomap_base = sizeof tss;      /* no I/O permission bitmap    */
    tss.ist[0] = (uint64_t)df_stack + sizeof df_stack;    /* IST1: double fault */
    tss.ist[1] = (uint64_t)nmi_stack + sizeof nmi_stack;  /* IST2: NMI          */

    uint64_t base = (uint64_t)&tss, limit = sizeof tss - 1;
    gdt[5] = (limit & 0xFFFF) | ((base & 0xFFFFFF) << 16) | (0x89ULL << 40) |
             (((limit >> 16) & 0xF) << 48) | (((base >> 24) & 0xFF) << 56);
    gdt[6] = base >> 32;

    struct gdt_ptr ptr = { sizeof gdt - 1, (uint64_t)gdt };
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
}

extern uint64_t syscall_kstack_top;   /* isr.asm: the stack `syscall` switches to */

void tss_set_rsp0(uint64_t rsp0)
{
    tss.rsp[0] = rsp0;
    syscall_kstack_top = rsp0;
}
