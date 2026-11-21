/* CPU identification and FPU/SSE enablement. */
#include "arch.h"
#include "lib.h"
#include "smp.h"

struct cpu_info cpu;
uint8_t fpu_default_state[FPU_STATE_SIZE] __attribute__((aligned(64)));

void cpu_init(void)
{
    uint32_t a, b, c, d;

    cpuid(0, 0, &a, &b, &c, &d);
    uint32_t max_leaf = a;
    memcpy(cpu.vendor, &b, 4);
    memcpy(cpu.vendor + 4, &d, 4);
    memcpy(cpu.vendor + 8, &c, 4);
    cpu.vendor[12] = 0;

    if (max_leaf >= 1) {
        cpuid(1, 0, &a, &b, &c, &d);
        cpu.stepping = a & 0xF;
        cpu.model = (a >> 4) & 0xF;
        cpu.family = (a >> 8) & 0xF;
        if (cpu.family == 0xF)
            cpu.family += (a >> 20) & 0xFF;
        if (cpu.family == 0x6 || cpu.family >= 0xF)
            cpu.model |= ((a >> 16) & 0xF) << 4;
        cpu.fxsr   = (d & (1u << 24)) != 0;
        cpu.sse2   = (d & (1u << 26)) != 0;
        cpu.ssse3  = (c & (1u << 9))  != 0;
        cpu.fma    = (c & (1u << 12)) != 0;
        cpu.sse4_1 = (c & (1u << 19)) != 0;
        cpu.sse4_2 = (c & (1u << 20)) != 0;
        cpu.popcnt = (c & (1u << 23)) != 0;
        bool has_xsave = (c & (1u << 26)) != 0;
        bool has_avx   = (c & (1u << 28)) != 0;
        if (has_xsave && has_avx && max_leaf >= 0x0D) {
            uint32_t xa, xb, xc, xd;
            cpuid(0x0D, 0, &xa, &xb, &xc, &xd);
            if ((xa & 7u) == 7u) {
                cpu.xsave = true;
                cpu.avx = true;
            }
        }
    }
    if (max_leaf >= 7 && cpu.avx) {
        cpuid(7, 0, &a, &b, &c, &d);
        cpu.bmi1 = (b & (1u << 3)) != 0;
        cpu.avx2 = (b & (1u << 5)) != 0;
        cpu.bmi2 = (b & (1u << 8)) != 0;
    }

    cpuid(0x80000000, 0, &a, &b, &c, &d);
    uint32_t max_ext = a;
    if (max_ext >= 0x80000001) {
        cpuid(0x80000001, 0, &a, &b, &c, &d);
        cpu.nx = d & (1u << 20);
    }
    if (max_ext >= 0x80000004) {
        uint32_t words[12];
        for (uint32_t i = 0; i < 3; i++)
            cpuid(0x80000002 + i, 0, &words[i * 4], &words[i * 4 + 1], &words[i * 4 + 2], &words[i * 4 + 3]);
        memcpy(cpu.brand, words, 48);
        cpu.brand[48] = 0;
        char *s = cpu.brand;
        while (*s == ' ')
            s++;
        memmove(cpu.brand, s, strlen(s) + 1);
    } else {
        strlcpy(cpu.brand, "Unknown x86_64 CPU", sizeof cpu.brand);
    }

    cpu_setup_percpu();
    memset(fpu_default_state, 0, sizeof fpu_default_state);
    fpu_save(fpu_default_state);
}

/* WP-244: the part of CPU setup every CPU runs for itself (the BSP from cpu_init, each AP from ap_main). */
extern bool pat_init_cpu(void) __attribute__((weak));   /* fb.c (WP-242): IA32_PAT layout shared by all CPUs */
void cpu_setup_percpu(void)
{
    /* x87 + SSE (+ AVX via XSAVE when supported): CR0.EM=0, CR0.TS=0, CR0.MP=1, CR0.NE=1;
     * CR4.OSFXSR, CR4.OSXMMEXCPT, and CR4.OSXSAVE + XCR0=7 (x87|SSE|AVX). */
    uint64_t cr0 = read_cr0();
    cr0 &= ~((1ULL << 2) | (1ULL << 3));
    cr0 |= (1ULL << 1) | (1ULL << 5);
    write_cr0(cr0);
    uint64_t cr4 = read_cr4() | (1ULL << 9) | (1ULL << 10);
    if (cpu.xsave)
        cr4 |= (1ULL << 18);
    write_cr4(cr4);
    if (cpu.xsave)
        __asm__ volatile("xsetbv" :: "c"(0u), "a"(7u), "d"(0u));
    __asm__ volatile("fninit");

    /* `syscall`/`sysret`: EFER.SCE, kernel CS 0x08 (SS 0x10) on entry, user base 0x10
     * (sysret CS 0x23, SS 0x1B), entry point, and IF/DF/TF cleared on entry */
    {
        extern char syscall_entry[];
        wrmsr(0xC0000080, rdmsr(0xC0000080) | 1);
        wrmsr(0xC0000081, (0x10ULL << 48) | (0x08ULL << 32));
        wrmsr(0xC0000082, (uint64_t)syscall_entry);
        wrmsr(0xC0000084, 0x700);
    }
    uint32_t mxcsr = 0x1F80;
    __asm__ volatile("ldmxcsr %0" :: "m"(mxcsr));
    {   /* WP-247: IA32_TSC_AUX = CPU number, so RDTSCP is a getcpu() for the vDSO */
        uint32_t xa, xb, xc, xd;
        cpuid(0x80000000, 0, &xa, &xb, &xc, &xd);
        if (xa >= 0x80000001) {
            cpuid(0x80000001, 0, &xa, &xb, &xc, &xd);
            if (xd & (1u << 27))
                wrmsr(0xC0000103, (uint64_t)this_cpu()->id);
        }
    }
    /* Enable Intel HWP Max-Performance / Turbo Boost on bare-metal Intel CPUs (Comet/Tiger/Alder/Raptor Lake).
     * Strictly CPUID-guarded so QEMU and non-Intel CPUs skip it cleanly with zero #GP risk. */
    if (!memcmp(cpu.vendor, "GenuineIntel", 12)) {
        uint32_t ma, mb, mc, md;
        cpuid(0, 0, &ma, &mb, &mc, &md);
        if (ma >= 6) {
            uint32_t pa, pb, pc, pd;
            cpuid(6, 0, &pa, &pb, &pc, &pd);
            if (pa & (1u << 7)) { /* Intel HWP supported */
                wrmsr(0x770, 1ULL); /* IA32_PM_ENABLE = 1 */
                uint64_t cap = rdmsr(0x771); /* IA32_HWP_CAPABILITIES */
                uint64_t highest = cap & 0xFFULL;
                uint64_t guaranteed = (cap >> 8) & 0xFFULL;
                uint64_t min_p = guaranteed ? guaranteed : (cap >> 24) & 0xFFULL;
                if (highest && min_p <= highest) {
                    /* min=guaranteed, max=highest turbo, desired=0 (autonomous), EPP=0x00 (max performance) */
                    uint64_t req = min_p | (highest << 8);
                    wrmsr(0x774, req); /* IA32_HWP_REQUEST */
                }
            } else if (pa & (1u << 1)) { /* Legacy Intel Turbo Boost */
                uint64_t misc = rdmsr(0x1A0);
                misc |= (1ULL << 16);  /* EIST enable */
                misc &= ~(1ULL << 38); /* Clear Turbo Mode Disable */
                wrmsr(0x1A0, misc);
            }
        }
    }
    /* The BSP programs IA32_PAT in fb_init (WP-242); every AP must end up with the same layout. */
    if (this_cpu()->id != 0 && pat_init_cpu)
        pat_init_cpu();
}

/* Read live Intel Digital Thermal Sensor / Package Thermal Status in °C (CPUID-guarded).
 * Returns -1 on QEMU or CPUs without Intel DTS. */
int cpu_temp_c(void)
{
    if (memcmp(cpu.vendor, "GenuineIntel", 12) != 0)
        return -1;
    uint32_t ma, mb, mc, md;
    cpuid(0, 0, &ma, &mb, &mc, &md);
    if (ma < 6)
        return -1;
    uint32_t pa, pb, pc, pd;
    cpuid(6, 0, &pa, &pb, &pc, &pd);
    bool has_pkg = (pa & (1u << 6)) != 0;
    bool has_dts = (pa & (1u << 0)) != 0;
    if (!has_pkg && !has_dts)
        return -1;

    uint64_t ttarget = rdmsr(0x1A2); /* MSR_TEMPERATURE_TARGET */
    int tjmax = (int)((ttarget >> 16) & 0xFFu);
    if (tjmax < 70 || tjmax > 125)
        tjmax = 100;

    uint64_t status = has_pkg ? rdmsr(0x1B1) : rdmsr(0x19C);
    if (has_dts && !has_pkg && !(status & (1ULL << 31)))
        return -1;
    int delta = (int)((status >> 16) & 0x7Fu);
    int temp = tjmax - delta;
    if (temp < 0 || temp > 130)
        return -1;
    return temp;
}

/* Needs the PIT running and interrupts enabled. */
void cpu_calibrate_tsc(void)
{
    uint64_t t0 = timer_ticks();
    while (timer_ticks() == t0)
        cpu_relax();
    uint64_t start_tick = timer_ticks();
    uint64_t start = rdtsc();
    while (timer_ticks() - start_tick < 50)
        cpu_relax();
    cpu.tsc_mhz = (uint32_t)((rdtsc() - start) / 50000);
}
