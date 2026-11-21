/* WP-244: SMP stage 1. MADT parsing, the local APIC (xAPIC MMIO or x2APIC MSRs), per-CPU data and
 * application processor (AP) bring-up with an INIT-SIPI-SIPI sequence. The APs come online, start a
 * 250 Hz LAPIC timer that only counts ticks, and idle in `sti; hlt`. No task ever runs on them and they
 * never touch the scheduler, the GUI or any driver (see docs/design/smp.md, stage S1). */
#include "smp.h"
#include "acpi.h"
#include "hw.h"
#include "lib.h"
#include "mm.h"
#include "fs.h"
#include "multiboot2.h"
#include "sched.h"
#include "rcu.h"

/* ---- trampoline (ap_tramp.asm) and boot page tables (boot.asm) ---- */
extern char ap_tramp_start[], ap_tramp_end[];
extern char ap_t_gdtr[], ap_t_gdt[], ap_t_pm32[], ap_t_lm[], ap_t_p32off[], ap_t_p64off[], ap_t_cr3[],
            ap_t_efer[], ap_t_stack[], ap_t_entry[], ap_t_index[], ap_t_started[];
extern char boot_pml4[];

_Static_assert(__builtin_offsetof(struct cpu, self) == CPU_OFF_SELF, "cpu.self");
_Static_assert(__builtin_offsetof(struct cpu, cur) == CPU_OFF_CUR, "cpu.cur");
_Static_assert(__builtin_offsetof(struct cpu, kstack_top) == CPU_OFF_KSTACK_TOP, "cpu.kstack_top");
_Static_assert(__builtin_offsetof(struct cpu, user_rsp) == CPU_OFF_USER_RSP, "cpu.user_rsp");

int ncpus_online = 1;                    /* CPUs that run code (the BSP counts) */
int ncpus_found = 1;                     /* CPUs the firmware listed */
int ncpu_slots = 1;                       /* cpus[0..n) have been used; some may have failed to start */
#define nslots ncpu_slots

/* ---- what the MADT says ---- */
struct madt_cpu { uint32_t apic_id; uint32_t uid; bool enabled; };
struct madt_ioapic {
    uint8_t id;
    uint32_t phys;
    uint32_t gsi_base;
    uint8_t ver;
    uint8_t max_redir;
    volatile uint32_t *mmio;
};
struct madt_iso {
    uint8_t irq;
    uint32_t gsi;
    uint16_t flags;
};
static struct madt_cpu found[MAX_CPUS];
static int nfound;
static struct madt_ioapic ioapics[8];
static int nioapics;
static struct madt_iso isos[24];
static int nisos;
static bool ioapic_active;
static spinlock_t ioapic_lock = SPINLOCK_INIT;

static __attribute__((unused)) uint32_t ioapic_read_reg(struct madt_ioapic *io, uint8_t reg)
{
    if (!io || !io->mmio)
        return 0;
    io->mmio[0] = reg;
    return io->mmio[4];
}

static void ioapic_write_reg(struct madt_ioapic *io, uint8_t reg, uint32_t val)
{
    if (!io || !io->mmio)
        return;
    io->mmio[0] = reg;
    io->mmio[4] = val;
}

static uint32_t ioapic_irq_to_gsi(uint8_t irq, uint16_t *flags_out)
{
    for (int i = 0; i < nisos; i++) {
        if (isos[i].irq == irq) {
            if (flags_out)
                *flags_out = isos[i].flags;
            return isos[i].gsi;
        }
    }
    if (flags_out)
        *flags_out = 0;
    return irq;
}

int ioapic_set_gsi(uint32_t gsi, uint8_t vector, uint32_t dest_apic_id, uint16_t flags, bool masked)
{
    for (int i = 0; i < nioapics && i < 8; i++) {
        struct madt_ioapic *io = &ioapics[i];
        if (!io->mmio)
            continue;
        if (gsi >= io->gsi_base && gsi <= io->gsi_base + io->max_redir) {
            uint8_t pin = (uint8_t)(gsi - io->gsi_base);
            uint32_t lo = (uint32_t)vector;
            if ((flags & 3) == 3)
                lo |= (1u << 13);                 /* Active Low */
            if (((flags >> 2) & 3) == 3)
                lo |= (1u << 15);                 /* Level Triggered */
            if (masked)
                lo |= (1u << 16);                 /* Masked */
            uint32_t hi = (dest_apic_id & 0xFFu) << 24;
            uint64_t fl = spin_lock_irqsave(&ioapic_lock);
            ioapic_write_reg(io, (uint8_t)(0x11 + 2 * pin), hi);
            ioapic_write_reg(io, (uint8_t)(0x10 + 2 * pin), lo);
            spin_unlock_irqrestore(&ioapic_lock, fl);
            return 0;
        }
    }
    return -1;
}

int ioapic_route_isa_irq(uint8_t irq, uint8_t vector, int dest_cpu, bool masked)
{
    if (irq == 2 || dest_cpu < 0 || dest_cpu >= nslots)
        return -1;
    uint16_t flags = 0;
    uint32_t gsi = ioapic_irq_to_gsi(irq, &flags);
    return ioapic_set_gsi(gsi, vector, cpus[dest_cpu].apic_id, flags, masked);
}

bool smp_ioapic_active(void)
{
    return ioapic_active;
}

/* ---- local APIC ---- */
#define LAPIC_ID        0x20
#define LAPIC_TPR       0x80
#define LAPIC_EOI       0xB0
#define LAPIC_SVR       0xF0
#define LAPIC_ICR_LO    0x300
#define LAPIC_ICR_HI    0x310
#define LAPIC_LVT_TIMER 0x320
#define LAPIC_LVT_THERM 0x330
#define LAPIC_LVT_PERF  0x340
#define LAPIC_LINT0     0x350
#define LAPIC_LINT1     0x360
#define LAPIC_LVT_ERR   0x370
#define LAPIC_TIMER_INIT 0x380
#define LAPIC_TIMER_CUR  0x390
#define LAPIC_TIMER_DIV  0x3E0
#define MSR_APIC_BASE   0x1B
#define LVT_MASKED      0x10000u

static bool lapic_ready;
static bool x2apic;
static uint64_t lapic_phys;
static volatile uint32_t *lapic_mmio;
static uint32_t lapic_timer_count;       /* initial count for one 4 ms period (divide by 16) */

static uint32_t lapic_read(uint32_t reg)
{
    if (x2apic)
        return (uint32_t)rdmsr(0x800 + (reg >> 4));
    return lapic_mmio[reg >> 2];
}

static void lapic_write(uint32_t reg, uint32_t v)
{
    if (x2apic)
        wrmsr(0x800 + (reg >> 4), v);
    else
        lapic_mmio[reg >> 2] = v;
}

void lapic_eoi(void)
{
    lapic_write(LAPIC_EOI, 0);
}

static uint32_t lapic_id(void)
{
    return x2apic ? (uint32_t)rdmsr(0x802) : lapic_read(0x20) >> 24;
}

/* Send an IPI. xAPIC: destination in ICR[63:56]; x2APIC: ICR is one 64-bit MSR with the full id. */
static void lapic_send(uint32_t dest, uint32_t lo)
{
    if (x2apic) {
        wrmsr(0x830, ((uint64_t)dest << 32) | lo);
        return;
    }
    for (int i = 0; i < 100000 && (lapic_read(LAPIC_ICR_LO) & (1u << 12)); i++)
        cpu_relax();
    lapic_write(LAPIC_ICR_HI, dest << 24);
    lapic_write(LAPIC_ICR_LO, lo);
    for (int i = 0; i < 100000 && (lapic_read(LAPIC_ICR_LO) & (1u << 12)); i++)
        cpu_relax();
}

const char *smp_apic_mode(void)
{
    return x2apic ? "x2APIC" : "xAPIC";
}

void lapic_timer_irq(void)
{
    this_cpu()->lapic_ticks++;
}

/* Enable this CPU's local APIC. The BSP keeps the 8259 PIC working exactly as before: LINT0 = ExtINT
 * (the virtual wire), LINT1 = NMI. An AP masks both (it never receives device interrupts in S1). */
static void lapic_enable_local(bool bsp)
{
    uint64_t cur = rdmsr(MSR_APIC_BASE);
    uint64_t want = (bsp ? (cur & 0xFFFFF000ULL) : lapic_phys) | (cur & 0x100) | (1ULL << 11) |
                    (x2apic ? (1ULL << 10) : 0);
    if (cur != want)
        wrmsr(MSR_APIC_BASE, want);

    lapic_write(LAPIC_TPR, 0);
    lapic_write(LAPIC_SVR, 0x100 | LAPIC_SPURIOUS_VECTOR);
    lapic_write(LAPIC_LINT0, bsp ? 0x700 : (LVT_MASKED | 0x700));       /* ExtINT / masked */
    lapic_write(LAPIC_LINT1, bsp ? 0x400 : (LVT_MASKED | 0x400));       /* NMI / masked    */
    lapic_write(LAPIC_LVT_ERR, LVT_MASKED);
    lapic_write(LAPIC_LVT_THERM, LVT_MASKED);
    lapic_write(LAPIC_LVT_PERF, LVT_MASKED);
    lapic_write(LAPIC_LVT_TIMER, LVT_MASKED | LAPIC_TIMER_VECTOR);
}

/* Measure the LAPIC timer against the PIT (needs interrupts on so the PIT keeps ticking). */
static void lapic_calibrate_timer(void)
{
    lapic_write(LAPIC_TIMER_DIV, 0x3);                         /* divide by 16 */
    lapic_write(LAPIC_LVT_TIMER, LVT_MASKED | LAPIC_TIMER_VECTOR);
    sti();
    uint64_t t0 = timer_ticks();
    while (timer_ticks() == t0)
        cpu_relax();
    uint64_t start = timer_ticks();
    lapic_write(LAPIC_TIMER_INIT, 0xFFFFFFFFu);
    while (timer_ticks() - start < 20)
        cpu_relax();
    uint32_t left = lapic_read(LAPIC_TIMER_CUR);
    cli();
    lapic_write(LAPIC_TIMER_INIT, 0);
    uint32_t per_ms = (0xFFFFFFFFu - left) / 20;
    lapic_timer_count = per_ms * (1000 / LAPIC_TIMER_HZ);
}

static void lapic_start_timer(void)
{
    if (!lapic_timer_count)
        return;
    lapic_write(LAPIC_TIMER_DIV, 0x3);
    lapic_write(LAPIC_LVT_TIMER, LAPIC_TIMER_VECTOR | (1u << 17));    /* periodic, unmasked */
    lapic_write(LAPIC_TIMER_INIT, lapic_timer_count);
}

/* ---- MADT ---- */
static uint32_t rd32(const uint8_t *p) { return *(const uint32_t *)p; }
static uint32_t rd16(const uint8_t *p) { return *(const uint16_t *)p; }

static void madt_parse(void)
{
    uint32_t len = 0;
    const uint8_t *m = acpi_madt_table(&len);
    if (!m || len < 44)
        return;
    const uint8_t *p = m + 44, *end = m + len;
    while (p + 2 <= end) {
        uint8_t type = p[0], l = p[1];
        if (l < 2 || p + l > end)
            break;
        uint32_t fl;
        switch (type) {
        case 0:                                   /* processor local APIC */
            if (l < 8)
                break;
            fl = rd32(p + 4);
            if (nfound < MAX_CPUS && (fl & 3)) {  /* enabled, or online-capable (ACPI 6.3) */
                found[nfound++] = (struct madt_cpu){ p[3], p[2], (fl & 1) != 0 };
                kprintf("SMP: MADT: CPU uid %u, APIC id %u, %s\n", p[2], p[3],
                        (fl & 1) ? "enabled" : "online-capable");
            }
            break;
        case 9:                                   /* processor local x2APIC */
            if (l < 16)
                break;
            fl = rd32(p + 8);
            if (nfound < MAX_CPUS && (fl & 3)) {
                found[nfound++] = (struct madt_cpu){ rd32(p + 4), rd32(p + 12), (fl & 1) != 0 };
                kprintf("SMP: MADT: CPU uid %u, x2APIC id %u, %s\n", rd32(p + 12), rd32(p + 4),
                        (fl & 1) ? "enabled" : "online-capable");
            }
            break;
        case 1:                                   /* I/O APIC */
            if (l < 12)
                break;
            if (nioapics < 8) {
                struct madt_ioapic *io = &ioapics[nioapics];
                io->id = p[2];
                io->phys = rd32(p + 4);
                io->gsi_base = rd32(p + 8);
                io->mmio = mmio_map(io->phys, 64);
                if (io->mmio) {
                    io->mmio[0] = 0x01;           /* IOREGSEL = IOAPICVER */
                    uint32_t v = io->mmio[4];     /* IOWIN */
                    io->ver = (uint8_t)(v & 0xFF);
                    io->max_redir = (uint8_t)((v >> 16) & 0xFF);
                }
            }
            nioapics++;
            kprintf("SMP: MADT: IOAPIC id %u at 0x%x, GSI base %u\n", p[2], rd32(p + 4), rd32(p + 8));
            break;
        case 2:                                   /* interrupt source override */
            if (l >= 10) {
                if (nisos < 24)
                    isos[nisos++] = (struct madt_iso){ p[3], rd32(p + 4), (uint16_t)rd16(p + 8) };
                kprintf("SMP: MADT: IRQ %u -> GSI %u (flags 0x%x)\n", p[3], rd32(p + 4), rd16(p + 8));
            }
            break;
        case 4:                                   /* local APIC NMI */
            if (l >= 6)
                kprintf("SMP: MADT: NMI on uid 0x%x, LINT%u (flags 0x%x)\n", p[2], p[5], rd16(p + 3));
            break;
        case 0x0A:                                /* local x2APIC NMI */
            if (l >= 12)
                kprintf("SMP: MADT: NMI on uid 0x%x, LINT%u (flags 0x%x)\n", rd32(p + 4), p[8], rd16(p + 2));
            break;
        }
        p += l;
    }
}

/* ---- AP bring-up ---- */
static uint8_t ap_boot_stack[8192] __attribute__((aligned(16)));   /* shared: APs start one at a time */

#define AP_STACK_SIZE 32768

/* ---- WP-247: cross-CPU TSC skew, measured at AP start against the BSP ----
 * Ping-pong with the TSC: the BSP stamps t1 and raises the flag, the AP stamps t2 on seeing it and t3 right
 * before answering, the BSP stamps t4. t2 - t1 = skew + latency, t4 - t3 = latency - skew, so the smallest round
 * trip gives skew ~ ((t2 - t1) - (t4 - t3)) / 2. The vDSO uses the TSC only if every AP is within 2 us. */
#define SK_ROUNDS 24
static volatile uint32_t sk_state, sk_cpu;
static volatile uint64_t sk_t2, sk_t3;
static int64_t tsc_skew[MAX_CPUS];
static bool tsc_skew_known[MAX_CPUS];

static void tsc_sync_ap(int idx)
{
    uint64_t deadline = rdtsc() + (uint64_t)cpu.tsc_mhz * 400000ULL;     /* give up after 400 ms */
    for (uint32_t r = 0; r < SK_ROUNDS; r++) {
        while (__atomic_load_n(&sk_state, __ATOMIC_ACQUIRE) != 2 * r + 1 || sk_cpu != (uint32_t)idx + 1) {
            cpu_relax();
            if (rdtsc() > deadline)
                return;
        }
        sk_t2 = rdtsc();
        sk_t3 = rdtsc();
        __atomic_store_n(&sk_state, 2 * r + 2, __ATOMIC_RELEASE);
    }
}

static void tsc_sync_bsp(int idx)
{
    uint64_t span = (uint64_t)cpu.tsc_mhz * 400000ULL;
    int64_t best = 0x7FFFFFFFFFFFFFFFLL, skew = 0;
    __atomic_store_n(&sk_state, 0, __ATOMIC_RELEASE);
    sk_cpu = (uint32_t)idx + 1;
    for (uint32_t r = 0; r < SK_ROUNDS; r++) {
        uint64_t t1 = rdtsc();
        __atomic_store_n(&sk_state, 2 * r + 1, __ATOMIC_RELEASE);
        uint64_t deadline = t1 + span;
        while (__atomic_load_n(&sk_state, __ATOMIC_ACQUIRE) != 2 * r + 2) {
            cpu_relax();
            if (rdtsc() > deadline) {
                sk_cpu = 0;
                return;
            }
        }
        uint64_t t4 = rdtsc();
        int64_t d1 = (int64_t)(sk_t2 - t1), d2 = (int64_t)(t4 - sk_t3);
        if (d1 + d2 < best) {
            best = d1 + d2;
            skew = (d1 - d2) / 2;
        }
    }
    sk_cpu = 0;
    tsc_skew[idx] = skew;
    tsc_skew_known[idx] = true;
    kprintf("SMP: CPU %d TSC skew vs the BSP %ld cycles (round trip %ld)\n", idx, (long)skew, (long)best);
}

bool smp_tsc_skew_ok(void)
{
    for (int i = 1; i < ncpu_slots; i++) {
        if (!cpus[i].online)
            continue;
        if (!tsc_skew_known[i])
            return false;
        int64_t s = tsc_skew[i] < 0 ? -tsc_skew[i] : tsc_skew[i];
        if ((uint64_t)s * 1000 >= 2000ULL * cpu.tsc_mhz)        /* >= 2 us */
            return false;
    }
    return true;
}

void ap_main(uint32_t idx) __attribute__((noreturn, noinline, used));
void ap_entry(uint32_t idx) __attribute__((noreturn, used));

void ap_main(uint32_t idx)
{
    struct cpu *c = &cpus[idx];
    gdt_load_cpu(c);
    idt_load();
    cpu_setup_percpu();
    lapic_enable_local(false);
    lapic_start_timer();
    __atomic_store_n(&c->online, 1, __ATOMIC_RELEASE);
    tsc_sync_ap((int)idx);                    /* WP-247 */
    /* WP-246: wait (interrupts off, so the LAPIC timer cannot fire into a BKL the boot code holds for
     * seconds) until the BSP says the scheduler is up, then become an ordinary CPU with an idle task. */
    while (!__atomic_load_n(&smp_go, __ATOMIC_ACQUIRE))
        cpu_relax();
    c->cur = c->idle;
    c->slice_start = timer_ticks();
    lapic_start_timer();
    bkl_enter(BKL_CTX_IDLE);
    idle_loop();
}

/* First C code of an AP: still on the boot page tables and the shared bootstrap stack. */
void ap_entry(uint32_t idx)
{
    write_cr3(kernel_pml4);
    struct cpu *c = &cpus[idx];
    uint64_t top = (uint64_t)c->idle_stack + c->idle_stack_size;
    __asm__ volatile("movq %0, %%rsp\n\t"
                     "xorl %%ebp, %%ebp\n\t"
                     "call ap_main"
                     :: "r"(top), "D"(idx) : "memory");
    for (;;)
        hlt();
}

/* A page below 1 MiB, inside available RAM according to the Multiboot memory map. */
static uint64_t tramp_find_page(void)
{
    static const uint64_t cand[] = { 0x8000, 0x7000, 0x6000, 0x5000, 0x4000, 0x3000, 0x2000, 0x9000, 0x1000 };
    for (unsigned i = 0; i < sizeof cand / sizeof cand[0]; i++) {
        uint64_t p = cand[i];
        if (bootinfo.mbi_start < p + PAGE_SIZE && bootinfo.mbi_end > p)
            continue;
        for (uint32_t m = 0; m < bootinfo.mmap_count; m++) {
            struct mb2_mmap_entry *e = &bootinfo.mmap[m];
            if (e->type == MB2_MMAP_AVAILABLE && e->addr <= p && e->addr + e->len >= p + PAGE_SIZE)
                return p;
        }
    }
    return 0;
}

static bool ap_alloc(struct cpu *c)
{
    uint8_t *s = kmalloc(AP_STACK_SIZE + 16), *d = kmalloc(8192 + 16), *n = kmalloc(4096 + 16);
    if (!s || !d || !n)
        return false;
    c->idle_stack = (uint8_t *)ALIGN_UP((uint64_t)s, 16);
    c->idle_stack_size = AP_STACK_SIZE;
    c->df_stack = (uint8_t *)ALIGN_UP((uint64_t)d, 16);
    c->nmi_stack = (uint8_t *)ALIGN_UP((uint64_t)n, 16);
    struct task *it = kzalloc(sizeof *it);       /* WP-246: this CPU's idle task */
    if (!it)
        return false;
    it->pid = 0;
    ksnprintf(it->name, sizeof it->name, "idle/%d", c->id);
    it->state = TASK_RUNNING;
    it->on_cpu = c->id;
    it->last_cpu = c->id;
    memcpy(task_fpu(it), fpu_default_state, FPU_STATE_SIZE);
    c->idle = it;
    return true;
}

#define TOFF(sym) ((size_t)((sym) - ap_tramp_start))

static bool ap_start(int idx, uint64_t page)
{
    struct cpu *c = &cpus[idx];
    uint8_t *tp = P2V(page);
    memcpy(tp, ap_tramp_start, (size_t)(ap_tramp_end - ap_tramp_start));
    *(uint32_t *)(tp + TOFF(ap_t_gdtr) + 2) = (uint32_t)(page + TOFF(ap_t_gdt));
    *(uint32_t *)(tp + TOFF(ap_t_p32off)) = (uint32_t)(page + TOFF(ap_t_pm32));
    *(uint32_t *)(tp + TOFF(ap_t_p64off)) = (uint32_t)(page + TOFF(ap_t_lm));
    *(uint64_t *)(tp + TOFF(ap_t_cr3)) = (uint64_t)boot_pml4;
    *(uint64_t *)(tp + TOFF(ap_t_efer)) = rdmsr(0xC0000080) & ~(1ULL << 10);
    *(uint64_t *)(tp + TOFF(ap_t_stack)) = (uint64_t)ap_boot_stack + sizeof ap_boot_stack;
    *(uint64_t *)(tp + TOFF(ap_t_entry)) = (uint64_t)ap_entry;
    *(uint64_t *)(tp + TOFF(ap_t_index)) = (uint64_t)idx;
    volatile uint32_t *started = (volatile uint32_t *)(tp + TOFF(ap_t_started));
    *started = 0;
    __atomic_thread_fence(__ATOMIC_SEQ_CST);

    uint32_t dest = c->apic_id;
    lapic_send(dest, 0x4500);                           /* INIT, level assert */
    mdelay(10);
    for (int n = 0; n < 2 && !*started; n++) {
        lapic_send(dest, 0x4600 | (uint32_t)(page >> 12));   /* STARTUP */
        for (int w = 0; w < 20 && !*started; w++)       /* 200 us for it to reach the trampoline */
            udelay(10);
    }
    c->started = *started;
    for (int w = 0; w < 1000 && !__atomic_load_n(&c->online, __ATOMIC_ACQUIRE); w++)   /* up to 100 ms */
        udelay(100);
    return __atomic_load_n(&c->online, __ATOMIC_ACQUIRE) != 0;
}

/* ---- boot ---- */
void smp_early_init(void)
{
    cpus[0].self = &cpus[0];
    cpus[0].id = 0;
    wrmsr(0xC0000101, (uint64_t)&cpus[0]);    /* kernel GS base, so `current` works from here on */
    wrmsr(0xC0000102, 0);
    bkl_enter(BKL_CTX_BOOT);                  /* WP-246: the boot code owns the kernel until the first idle */
}

static int parse_uint(const char *s)
{
    int v = 0;
    for (; *s >= '0' && *s <= '9'; s++)
        v = v * 10 + (*s - '0');
    return v;
}

void smp_init(void)
{
    struct cpu *bsp = &cpus[0];
    bsp->online = 1;
    bkl_options();
    madt_parse();
    if (cmdline_has("nosmp")) {
        boot_ok("SMP: disabled by the nosmp boot option, 1 CPU");
        smp_publish();
        return;
    }
    if (!nfound) {
        boot_warn("SMP: no usable MADT, running on 1 CPU");
        smp_publish();
        return;
    }

    uint32_t a, b, c2, d;
    cpuid(1, 0, &a, &b, &c2, &d);
    if (!(d & (1u << 9))) {
        boot_warn("SMP: the CPU has no local APIC, 1 CPU");
        smp_publish();
        return;
    }
    uint64_t base = rdmsr(MSR_APIC_BASE);
    if (base & (1ULL << 10)) {
        x2apic = true;                        /* firmware handed over in x2APIC mode: we cannot go back */
    } else if (cmdline_has("x2apic") && (c2 & (1u << 21))) {
        wrmsr(MSR_APIC_BASE, base | (1ULL << 11) | (1ULL << 10));
        x2apic = true;                        /* test option: switch to x2APIC ourselves */
    }
    lapic_phys = base & 0xFFFFF000ULL;
    if (!x2apic) {
        lapic_mmio = mmio_map(lapic_phys, 4096);
        if (!lapic_mmio) {
            boot_warn("SMP: cannot map the local APIC, 1 CPU");
            smp_publish();
            return;
        }
    }
    lapic_enable_local(true);
    lapic_ready = true;
    bsp->apic_id = lapic_id();
    lapic_calibrate_timer();
    ncpus_found = nfound < 1 ? 1 : nfound;

    int maxcpus = MAX_CPUS;
    char mc[12];
    if (cmdline_get("maxcpus", mc, sizeof mc))
        maxcpus = parse_uint(mc);
    if (maxcpus < 1)
        maxcpus = 1;
    if (maxcpus > MAX_CPUS)
        maxcpus = MAX_CPUS;

    uint64_t page = tramp_find_page();
    if (!page && nfound > 1)
        boot_warn("SMP: no free page below 1 MiB for the AP trampoline");
    for (int i = 0; i < nfound && page; i++) {
        if (found[i].apic_id == bsp->apic_id)
            continue;
        if (nslots >= maxcpus)
            break;
        if (!x2apic && found[i].apic_id > 0xFE) {
            kprintf("SMP: APIC id %u does not fit xAPIC mode, skipped\n", found[i].apic_id);
            continue;
        }
        int idx = nslots++;                  /* a slot is never reused: a late AP may still wake up in it */
        struct cpu *c = &cpus[idx];
        memset(c, 0, sizeof *c);
        c->self = c;
        c->id = idx;
        c->apic_id = found[i].apic_id;
        if (!ap_alloc(c)) {
            boot_warn("SMP: out of memory for the CPU with APIC id %u", c->apic_id);
            break;
        }
        if (ap_start(idx, page)) {
            ncpus_online++;
            tsc_sync_bsp(idx);
            kprintf("SMP: CPU %d (APIC id %u) is online\n", idx, c->apic_id);
        } else {
            boot_warn("SMP: CPU with APIC id %u did not start (%s), continuing without it",
                      c->apic_id, c->started ? "stuck after the trampoline" : "no answer to INIT-SIPI");
        }
    }

    /* WP-310: Initialize IOAPIC redirection table and activate IOAPIC interrupt routing
     * (with automatic 5 ms PIT timer verification and fallback to 8259 Virtual Wire if needed). */
    if (nioapics > 0 && ioapics[0].mmio && lapic_ready && !cmdline_has("noioapic")) {
        uint8_t m1 = inb(0x21), m2 = inb(0xA1);
        uint16_t pic_unmasked = (uint16_t)~(m1 | ((uint16_t)m2 << 8)) & (uint16_t)~(1u << 2);
        for (int i = 0; i < nioapics && i < 8; i++) {
            struct madt_ioapic *io = &ioapics[i];
            if (!io->mmio)
                continue;
            for (uint8_t pin = 0; pin <= io->max_redir; pin++) {
                ioapic_write_reg(io, (uint8_t)(0x11 + 2 * pin), (bsp->apic_id & 0xFFu) << 24);
                ioapic_write_reg(io, (uint8_t)(0x10 + 2 * pin), (1u << 16) | (0x20u + (pin & 0x1Fu)));
            }
        }
        for (uint8_t irq = 0; irq < 16; irq++) {
            if (irq == 2)
                continue;
            bool mask_pin = (pic_unmasked & (1u << irq)) == 0;
            ioapic_route_isa_irq(irq, (uint8_t)(32 + irq), 0, mask_pin);
        }
        outb(0x21, 0xFF);
        outb(0xA1, 0xFF);
        lapic_write(LAPIC_LINT0, LVT_MASKED | 0x700);
        ioapic_active = true;

        /* Verify PIT IRQ 0 -> GSI delivery over IOAPIC within 5 ms */
        uint64_t t0 = timer_ticks();
        sti();
        for (int w = 0; w < 50 && timer_ticks() == t0; w++)
            udelay(100);
        cli();
        if (timer_ticks() == t0) {
            ioapic_active = false;
            lapic_write(LAPIC_LINT0, 0x700);
            outb(0x21, m1);
            outb(0xA1, m2);
            boot_warn("SMP: IOAPIC PIT timer did not fire, keeping 8259 Virtual Wire");
        }
    }
    boot_ok("SMP: %d of %d CPUs online (%s, %d IOAPIC%s)", ncpus_online, ncpus_found, smp_apic_mode(),
            nioapics, ioapic_active ? " active" : "");
    smp_publish();
}

int smp_cpus_for_tasks(void)
{
    return ncpus_online;    /* WP-246: tasks run on every online CPU */
}

volatile uint32_t smp_go;

/* Send a fixed-vector IPI to the CPU in slot `cpu`. Callers hold the BKL (the ICR is a shared resource). */
void smp_ipi(int cpu, uint8_t vector)
{
    if (!lapic_ready || cpu < 0 || cpu >= nslots)
        return;
    lapic_send(cpus[cpu].apic_id, 0x4000 | vector);
}

void smp_panic_stop(void)
{
    if (!lapic_ready || ncpus_online < 2)
        return;
    lapic_send(0, 0xC4400);     /* NMI to all excluding self (shorthand 3); their NMI stub halts in_panic */
}

/* ---- text for /proc ---- */
int smp_cpuinfo_text(char *buf, size_t n, bool linux_format)
{
    int w = 0;
    for (int i = 0; i < nslots && w < (int)n - 1; i++) {
        struct cpu *c = &cpus[i];
        if (!c->online)
            continue;
        int k;
        if (linux_format)
            k = ksnprintf(buf + w, n - w,
                "processor\t: %d\nvendor_id\t: %s\ncpu family\t: %u\nmodel\t\t: %u\nmodel name\t: %s\n"
                "stepping\t: %u\ncpu MHz\t\t: %u.000\ncache size\t: 4096 KB\nphysical id\t: 0\nsiblings\t: %d\n"
                "core id\t\t: %d\ncpu cores\t: %d\napicid\t\t: %u\nfpu\t\t: yes\nfpu_exception\t: yes\ncpuid level\t: 13\nwp\t\t: yes\n"
                "flags\t\t: fpu tsc msr pae cx8 apic cmov mmx fxsr sse sse2 syscall nx lm%s%s%s%s%s%s%s%s%s\n"
                "bogomips\t: %u.00\nclflush size\t: 64\ncache_alignment\t: 64\n"
                "address sizes\t: 40 bits physical, 48 bits virtual\n\n",
                i, cpu.vendor, cpu.family, cpu.model, cpu.brand, cpu.stepping, cpu.tsc_mhz, ncpus_online,
                i, ncpus_online, c->apic_id,
                cpu.ssse3 ? " ssse3" : "", cpu.sse4_1 ? " sse4_1" : "", cpu.sse4_2 ? " sse4_2" : "",
                cpu.popcnt ? " popcnt" : "", cpu.xsave ? " xsave osxsave" : "",
                cpu.avx ? " avx" : "", cpu.fma ? " fma" : "", cpu.avx2 ? " avx2" : "",
                (cpu.bmi1 && cpu.bmi2) ? " bmi1 bmi2" : "",
                cpu.tsc_mhz * 2);
        else
            k = ksnprintf(buf + w, n - w,
                "processor  : %d\napic id    : %u\nvendor     : %s\nmodel name : %s\nfamily     : %u\n"
                "model      : %u\nstepping   : %u\nnx         : %s\ntsc MHz    : %u\n\n",
                i, c->apic_id, cpu.vendor, cpu.brand, cpu.family, cpu.model, cpu.stepping,
                cpu.nx ? "yes" : "no", cpu.tsc_mhz);
        if (k < 0)
            break;
        w += k;
        if (w > (int)n - 1)
            w = (int)n - 1;
    }
    return w;
}

int smp_proc_text(char *buf, size_t n)
{
    int w = ksnprintf(buf, n, "online : %d of %d (%s)\nmaxcpus: %d\n\ncpu  apic  state   lapic_ticks\n",
                      ncpus_online, ncpus_found, smp_apic_mode(), MAX_CPUS);
    for (int i = 0; i < nslots && w < (int)n - 1; i++) {
        struct cpu *c = &cpus[i];
        int k;
        if (i == 0)
            k = ksnprintf(buf + w, n - w, "%-4d %-5u online  n/a (boot CPU, PIT %lu)\n", i, c->apic_id,
                          (unsigned long)timer_ticks());
        else
            k = ksnprintf(buf + w, n - w, "%-4d %-5u %s  %lu\n", i, c->apic_id, c->online ? "online " : "failed ",
                          (unsigned long)c->lapic_ticks);
        if (k < 0)
            break;
        w += k;
        if (w > (int)n - 1)
            w = (int)n - 1;
    }
    for (int i = 0; i < nioapics && i < 8 && w < (int)n - 128; i++) {
        struct madt_ioapic *io = &ioapics[i];
        w += ksnprintf(buf + w, n - w, "\nioapic %d: id=%u phys=0x%x gsi=%u..%u ver=0x%02x routing=%s\n",
                       i, io->id, io->phys, io->gsi_base, io->gsi_base + io->max_redir, io->ver,
                       ioapic_active ? "active" : "virtual-wire");
    }
    for (int i = 0; i < nisos && w < (int)n - 64; i++) {
        w += ksnprintf(buf + w, n - w, "iso: irq %u -> gsi %u flags=0x%x\n",
                       isos[i].irq, isos[i].gsi, isos[i].flags);
    }
    if (w < (int)n - 256) {
        w += ksnprintf(buf + w, n - w, "\ncpu  switches    stolen      resched_ipi callfunc_ipi\n");
        for (int i = 0; i < nslots && w < (int)n - 64; i++) {
            struct cpu *c = &cpus[i];
            if (!c->online)
                continue;
            w += ksnprintf(buf + w, n - w, "%-4d %-11lu %-11lu %-11u %-11u\n",
                           i, (unsigned long)c->sched_switches, (unsigned long)c->tasks_stolen,
                           c->resched_ipis, c->callfunc_ipis);
        }
    }
    return w;
}

static void cf_ping_cb(void *arg)
{
    if (arg)
        __atomic_fetch_add((uint32_t *)arg, 1, __ATOMIC_RELAXED);
}

void smp_publish(void)
{
    static bool cf_tested;
    if (!cf_tested && __atomic_load_n(&smp_go, __ATOMIC_ACQUIRE) && ncpus_online > 1) {
        cf_tested = true;
        static uint32_t acks;          /* static: a late callback after a timeout must not hit a dead stack frame */
        smp_call_all_others(cf_ping_cb, &acks, true);
    }
    static char buf[8192];
    int w = smp_proc_text(buf, sizeof buf);
    vfs_write_file("/proc/smp", buf, (size_t)w);
    w = bkl_stats_text(buf, sizeof buf);
    vfs_write_file("/proc/bkl", buf, (size_t)w);
    rcu_publish();
    kthreads_publish();
    static bool cpuinfo_done;
    if (!cpuinfo_done) {
        cpuinfo_done = true;
        w = smp_cpuinfo_text(buf, sizeof buf, false);
        vfs_write_file("/proc/cpuinfo", buf, (size_t)w);
    }
}
