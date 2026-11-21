#pragma once
#include "types.h"

/* ---- port I/O and CPU helpers ---- */
static inline void outb(uint16_t port, uint8_t v)  { __asm__ volatile("outb %0, %1" :: "a"(v), "Nd"(port)); }
static inline void outw(uint16_t port, uint16_t v) { __asm__ volatile("outw %0, %1" :: "a"(v), "Nd"(port)); }
static inline void outl(uint16_t port, uint32_t v) { __asm__ volatile("outl %0, %1" :: "a"(v), "Nd"(port)); }
static inline uint8_t inb(uint16_t port)  { uint8_t v;  __asm__ volatile("inb %1, %0" : "=a"(v) : "Nd"(port)); return v; }
static inline uint16_t inw(uint16_t port) { uint16_t v; __asm__ volatile("inw %1, %0" : "=a"(v) : "Nd"(port)); return v; }
static inline uint32_t inl(uint16_t port) { uint32_t v; __asm__ volatile("inl %1, %0" : "=a"(v) : "Nd"(port)); return v; }
static inline void io_wait(void) { outb(0x80, 0); }

static inline void cli(void) { __asm__ volatile("cli" ::: "memory"); }
static inline void sti(void) { __asm__ volatile("sti" ::: "memory"); }
static inline void hlt(void) { __asm__ volatile("hlt" ::: "memory"); }
static inline void cpu_relax(void) { __asm__ volatile("pause" ::: "memory"); }
/* WP-242: the kernel runs with interrupts off, so a driver spinning on hardware froze the desktop (the
 * compositor, mouse and input polling all run from the timer tick, and ticks were lost). Call this from
 * spin-wait loops that hold no state the interrupt handlers touch: it lets pending IRQs run, then masks again. */
static inline void irq_window(void)
{
    uint64_t f;
    __asm__ volatile("pushfq; pop %0" : "=r"(f));
    if (!(f & 0x200))
        __asm__ volatile("sti; nop; nop; nop; cli" ::: "memory");
}

static inline uint64_t read_cr0(void) { uint64_t v; __asm__ volatile("mov %%cr0, %0" : "=r"(v)); return v; }
static inline uint64_t read_cr2(void) { uint64_t v; __asm__ volatile("mov %%cr2, %0" : "=r"(v)); return v; }
static inline uint64_t read_cr3(void) { uint64_t v; __asm__ volatile("mov %%cr3, %0" : "=r"(v)); return v; }
static inline uint64_t read_cr4(void) { uint64_t v; __asm__ volatile("mov %%cr4, %0" : "=r"(v)); return v; }
static inline void write_cr0(uint64_t v) { __asm__ volatile("mov %0, %%cr0" :: "r"(v) : "memory"); }
static inline void write_cr3(uint64_t v) { __asm__ volatile("mov %0, %%cr3" :: "r"(v) : "memory"); }
static inline void write_cr4(uint64_t v) { __asm__ volatile("mov %0, %%cr4" :: "r"(v) : "memory"); }
static inline void invlpg(uint64_t va) { __asm__ volatile("invlpg (%0)" :: "r"(va) : "memory"); }

static inline uint64_t rdmsr(uint32_t msr)
{
    uint32_t lo, hi;
    __asm__ volatile("rdmsr" : "=a"(lo), "=d"(hi) : "c"(msr));
    return ((uint64_t)hi << 32) | lo;
}
static inline void wrmsr(uint32_t msr, uint64_t v)
{
    __asm__ volatile("wrmsr" :: "c"(msr), "a"((uint32_t)v), "d"((uint32_t)(v >> 32)));
}
static inline uint64_t rdtsc(void)
{
    uint32_t lo, hi;
    __asm__ volatile("rdtsc" : "=a"(lo), "=d"(hi));
    return ((uint64_t)hi << 32) | lo;
}
static inline void cpuid(uint32_t leaf, uint32_t sub, uint32_t *a, uint32_t *b, uint32_t *c, uint32_t *d)
{
    __asm__ volatile("cpuid" : "=a"(*a), "=b"(*b), "=c"(*c), "=d"(*d) : "a"(leaf), "c"(sub));
}
static inline uint64_t read_rflags(void)
{
    uint64_t f;
    __asm__ volatile("pushfq; popq %0" : "=r"(f));
    return f;
}

/* ---- CPU state saved on interrupt entry (layout must match isr.asm) ---- */
struct regs {
    uint64_t r15, r14, r13, r12, r11, r10, r9, r8;
    uint64_t rbp, rdi, rsi, rdx, rcx, rbx, rax;
    uint64_t int_no, err;
    uint64_t rip, cs, rflags, rsp, ss;
};

#define KERNEL_CS 0x08
#define KERNEL_DS 0x10
#define USER_DS   0x1B
#define USER_CS   0x23

/* gdt.c */
void gdt_init(void);
void tss_set_rsp0(uint64_t rsp0);

/* idt.c */
typedef void (*irq_handler_t)(struct regs *r);
void idt_init(void);
void irq_register(int irq, irq_handler_t handler);
const char *exception_name(uint64_t vector);

/* pic.c */
void pic_init(void);
void pic_eoi(int irq);
void pic_unmask(int irq);
void pic_mask(int irq);

/* pit.c: 1 tick = 1 ms */
void pit_init(uint32_t hz);
uint64_t timer_ticks(void);

/* cpu.c */
#define FPU_STATE_SIZE 1024  /* 512 legacy FXSAVE + 64 XSAVE header + 256 AVX YMM = 832 <= 1024 */
struct cpu_info {
    char vendor[13];
    char brand[49];
    uint32_t family, model, stepping;
    bool nx, sse2, fxsr;
    bool ssse3, sse4_1, sse4_2, popcnt, xsave, avx, fma, avx2, bmi1, bmi2;
    uint32_t tsc_mhz;
};
extern struct cpu_info cpu;
extern uint8_t fpu_default_state[FPU_STATE_SIZE];
void cpu_init(void);
void cpu_calibrate_tsc(void);
int  cpu_temp_c(void); /* Intel DTS/PTM CPU temperature in °C, or -1 if unavailable */
static inline void fpu_save(void *area)
{
    if (cpu.xsave)
        __asm__ volatile("xsave64 (%0)" :: "r"(area), "a"(7u), "d"(0u) : "memory");
    else
        __asm__ volatile("fxsave64 (%0)" :: "r"(area) : "memory");
}
static inline void fpu_restore(const void *area)
{
    if (cpu.xsave)
        __asm__ volatile("xrstor64 (%0)" :: "r"(area), "a"(7u), "d"(0u) : "memory");
    else
        __asm__ volatile("fxrstor64 (%0)" :: "r"(area) : "memory");
}

/* isr.asm / switch.asm */
extern void isr_return(void);
extern void task_first_run(void);
void context_switch(uint64_t *save_sp, uint64_t load_sp);
