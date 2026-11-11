# SMP for LumOS (design)

Goal: use every CPU core on both laptops (K52JC: 2 cores / 4 threads; Tulpar i7-10750H: 6 cores / 12 threads)
without destabilising a kernel that was written for one CPU. Driver for the owner: Firefox and the desktop
are too slow; V1 (Minecraft) needs all cores.

## 0. Starting point (inventory 2026-10-08)

- One CPU. 8259 PIC + PIT at 1000 Hz. No LAPIC/IOAPIC code, no AP trampoline, no IPIs.
- Mutual exclusion = interrupts off. Syscalls run with IF=0 (SFMASK 0x700), the kernel is non-preemptive,
  and the only sti windows are the idle loop and TSC calibration. About 94 sleep/wakeup sites, pmm/heap/vmm,
  the GUI, audio, USB, net, tty and klog all rely on this.
- Globals that must become per CPU: `current`, idle_task, need_resched, slice_start (kernel/proc/sched.c:14-23),
  the TSS + GDT + IST stacks (kernel/arch/gdt.c:20-23), `syscall_kstack_top` / `syscall_user_rsp` used by the
  `syscall` entry (kernel/arch/isr.asm:68-82).
- The kernel never uses GS; user FS/GS bases are swapped via MSR 0xC0000100/0xC0000101 in schedule().
- FPU state is saved eagerly on every switch (fxsave), good for SMP.
- TLB handling is local only (invlpg / CR3 reload on this CPU).
- All device work (GUI compositor, xHCI/HID, net, audio, tty status) runs in the PIT tick, in IRQ context.

## 1. Core decision: a Big Kernel Lock (BKL) first

Rewriting every subsystem for fine-grained locking at once is how kernels get months of heisenbugs.
Instead, Stage 2 keeps the exact single-CPU semantics inside the kernel:

- **Invariant:** at most one CPU executes kernel code at a time (except the tiny lock-free paths listed
  below). Whoever runs kernel code holds the BKL. Therefore every existing "IF=0 means exclusive" assumption
  stays true, unchanged.
- User code runs on all CPUs in parallel. Firefox, Java and games spend most of their time in user mode, so
  this already gives most of the speed-up.
- The BKL is a fair ticket spinlock with an owner CPU id. Acquire spins with IF=0.
- **Depth is per task** (`task->bkl_depth`), like the old Linux BKL: entries nest (an exception inside a
  syscall). schedule() keeps the lock held across a switch between two kernel-resident tasks on the same CPU
  and swaps the depth; it only matters that the CPU holds the lock while it runs kernel code.
- Acquire points: every entry from user mode (int 0x80, `syscall`, exceptions, interrupts that arrive while
  the CPU was in user mode) and every interrupt that arrives while the CPU is idle. Release points: the last
  exit back to user mode, and the idle loop before `sti; hlt`.
- Lock-free paths (must NOT take the BKL, or a holder waiting on them deadlocks): the TLB-shootdown IPI
  handler, the panic-stop NMI handler, and the spin loop of BKL acquire itself (it polls the per-CPU
  "flush pending" flag, see 5).

Stage 3 then splits the BKL subsystem by subsystem (pmm, heap, vmm/mm, scheduler run queue, pipes/futex,
VFS, net, GUI, audio, USB), measuring contention with the profiler from WP-242 to pick the order.

## 2. Per-CPU data

- `struct cpu { struct cpu *self; int id; uint32_t apic_id; struct task *cur; struct task *idle;
  uint64_t kstack_top; uint64_t user_rsp; struct tss tss; uint64_t gdt[7]; bool need_resched;
  uint64_t slice_start; volatile uint32_t flush_pending; ... }`, an array `cpus[MAX_CPUS]` (MAX_CPUS 64).
- Accessed through GS: the kernel's GS base = &cpus[i] while in kernel mode. `swapgs` on every entry from
  user mode and before every `iretq`/return to user mode (check the saved CS RPL). The `syscall` entry uses
  `swapgs` then `gs:user_rsp` / `gs:kstack_top` instead of the globals.
- The user's GS base therefore lives in MSR KERNEL_GS_BASE (0xC0000102) while in kernel: schedule() and
  arch_prctl(ARCH_SET_GS/GET_GS) must use 0xC0000102, not 0xC0000101. FS stays 0xC0000100.
  (Wine/Windows code uses GS for the TEB, so this must be exactly right.)
- `current` becomes `#define current (this_cpu()->cur)`, a single `mov %gs:off`. Same for need_resched etc.
- Each CPU has its own GDT copy with its own TSS descriptor (ltr per CPU, busy bit), its own IST stacks
  (double fault, NMI) and its own 32 KiB idle/boot stack. The IDT is shared (lidt on each CPU).

## 3. Discovering and starting CPUs

- Parse the ACPI MADT fully (kernel/drivers/acpi.c already finds it): type 0 LAPIC (processor id, APIC id,
  flags: enabled, or online-capable per ACPI 6.3), type 9 x2APIC, type 1 IOAPIC, type 2 interrupt source
  overrides, type 4/0x0A NMI entries. Log every CPU found. Skip entries that are neither enabled nor
  online-capable.
- LAPIC access through two accessors, `lapic_read/lapic_write`, backed by either MMIO (xAPIC, base from
  MSR IA32_APIC_BASE, mapped uncached) or MSRs (x2APIC). If firmware handed over in x2APIC mode (APIC_BASE
  bit 10 set) we MUST use x2APIC; we cannot go back. Otherwise use xAPIC.
- AP trampoline: 4 KiB of 16-bit -> 32-bit -> 64-bit code copied to a free page below 1 MiB (0x8000 by
  default, checked against the Multiboot memory map; pmm already reserves the first MiB). The page is mapped
  identity + executable in kernel_pml4 only while APs start, then unmapped. The trampoline's data block carries
  CR3 (kernel_pml4), the 64-bit entry address, the AP's stack top and its cpu index.
- Startup per AP: INIT IPI, wait 10 ms, STARTUP IPI (vector = page >> 12), wait 200 us, second STARTUP if
  the AP has not checked in, then wait up to 100 ms for the AP's "online" flag. Delays via the TSC.
  Start APs one at a time.
- AP 64-bit path (`ap_main`): load its GDT/TSS, the shared IDT, set GS base, run the same per-CPU CPU setup
  as the BSP (factor it out of cpu.c): CR0/CR4 bits (OSFXSR, OSXMMEXCPT, WP), EFER (SCE, NXE), STAR/LSTAR/
  SFMASK, PAT (same layout as the BSP, needed for the WC framebuffer from WP-242), MXCSR default, FPU init.
  Enable the LAPIC (SVR, spurious vector 0xFF), start its LAPIC timer, mark online, then enter the idle loop.
- Boot options: `nosmp` (BSP only), `maxcpus=N`. The Linux layer must report the real online CPU count
  (sysconf, sched_getaffinity, /proc/cpuinfo, /sys/devices/system/cpu/online), since Firefox and Java size
  their thread pools from it.

## 4. Interrupts and timers

- Stage 1/2 keep the 8259 PIC + PIT on the BSP exactly as today (BIOS leaves LINT0 in ExtINT virtual-wire
  mode, so the BSP's LAPIC passes PIC interrupts through). All device IRQs and the whole tick workload
  (GUI, USB, net, audio, sleepers, timers) stay on the BSP and keep using `ticks` as the global clock.
  The BSP must set LINT0 = ExtINT and LINT1 = NMI explicitly when it enables its LAPIC (some firmware leaves
  them masked).
- APs get only: their LAPIC timer (periodic, 250 Hz, calibrated once against the PIT on the BSP; same
  divisor and count used on every AP) for time slices, and IPIs.
- Vectors: 0xF0 reschedule IPI, 0xF1 TLB shootdown, 0xF2 call-function (later), 0xFE LAPIC timer,
  0xFF spurious. NMI via LAPIC for panic stop.
- Stage 3: switch to IOAPIC routing (MADT overrides, mask the 8259), move the PIT to HPET or the LAPIC timer,
  and spread device IRQs; move the compositor out of the tick into its own kernel thread.

## 5. TLB shootdown

- Each `struct mm` gets an atomic `cpu_mask` of CPUs currently running a task with that mm (set/cleared in
  schedule when CR3 changes).
- Any unmap or permission downgrade (munmap, mprotect, mremap, brk shrink, the fork COW downgrade, COW fault
  remap, exit) performed by the BKL holder on an mm whose cpu_mask has other CPUs: set those CPUs'
  `flush_pending`, send IPI 0xF1, and wait until each has cleared its flag, then free the pages. Page frames
  must never be freed before the acks.
- The IPI handler (no BKL): reload CR3 (full flush; range flushes are an optimisation for later), clear the
  flag, EOI. A CPU spinning on the BKL checks its own flag in the spin loop and flushes there, so the holder
  never deadlocks waiting for it.

## 6. Scheduler

- Keep the global task list for now (protected by the BKL). Add `task->on_cpu` (-1 when not running);
  pick_next skips tasks running on another CPU and prefers the task's last CPU (cache warmth).
- Each CPU has its own idle task. When a task becomes runnable and some CPU is idle, send it the reschedule
  IPI (otherwise it would wait for its next 4 ms LAPIC tick).
- Kernel-only work stays on the BSP: the tick workload, `persist_tick`, `usb_deferred`. APs never call them.
- sleep_ms/wake_tick keep using the BSP `ticks`.

## 7. Panic and safety

- panic(): atomically claim `in_panic`; send NMI to all other CPUs; their NMI handler sees in_panic and
  halts forever (cli; hlt loop). Then draw the panic screen as today.
- A watchdog for bring-up: if an AP has not checked in after its STARTUP IPIs, log it and continue without it.
  Never block boot on a CPU.
- Lock debugging (debug builds or a boot option): BKL acquire records the caller; spinning longer than
  ~2 s prints the owner CPU and its caller, then panics with a clear reason.

## 8. Stages and acceptance

| Stage | Content | Done when |
|---|---|---|
| S1 | MADT, LAPIC (xAPIC + x2APIC), per-CPU struct + GS + swapgs + per-CPU GDT/TSS/IST, AP trampoline, APs online and idling in hlt with their LAPIC timer running, `nosmp`/`maxcpus=`, CPU count in Settings > About and /proc/cpuinfo. APs run NO tasks yet. | QEMU -smp 1/2/4/12 boots and passes make test; both laptops boot and show the right CPU count; `nosmp` works |
| S2 | BKL, per-task depth, APs run user tasks, TLB shootdown, reschedule IPI, Linux layer reports N CPUs, panic NMI stop | selftest SMP stress (parallel CPU-bound processes scale, threads + futex, pipes across CPUs, mmap/munmap storm from threads, fork/exec storm) passes 20x in a row on -smp 4 with -accel tcg,thread=multi; Firefox launch time measured on both laptops |
| S3 | Split the BKL (pmm, heap, vmm/mm, run queues, futex/pipes, VFS, net, GUI thread, audio, USB), IOAPIC routing, device IRQs off the PIT tick | profiler shows < 10 % time spinning on locks during Firefox use; desktop stays smooth while Firefox loads |

### S2 as built (WP-246)

- BKL in `kernel/arch/bkl.c`: ticket lock, owner id, depth mirrored in `struct cpu` and saved per task
  (`task->bkl_depth`, swapped in schedule()). `isr_dispatch` is a wrapper: lock-free vectors first (NMI/#DF/#MC panic,
  0xF0 reschedule, 0xF1 TLB flush, spurious, idle-AP and user-mode AP ticks that do not end a slice), then
  `bkl_enter / isr_dispatch_locked / bkl_exit`. New tasks start in `task_first_run` (owes one release). The PIT tick
  counter and PIC EOI run before the BKL wait. Idle: `bkl_exit; sti; hlt; cli; bkl_enter`; APs re-take the lock only
  when kicked (`sched_kick`, IPI 0xF0) or flagged. Watchdog 2 s (`bklwatch=<ms>` overrides): raw serial line, then panic.
- Statistics in `/proc/perf` and `prof`: acquisitions, contended, spin, hold, top 5 waiters and holders by entry point.
- TLB: `tlb_note(pml4)` records the other CPUs running that address space; frees are deferred (`pmm_free` ->
  `tlb_defer_free`) and `tlb_sync()` (the last `bkl_exit`) sends IPI 0xF1 and waits for the acks before freeing.
  A fault another CPU already resolved (or a stale-TLB fault after a permission upgrade) just retries.
- NMI, #DF, #MC use `isr_common_paranoid` (GS chosen from the MSR, not the frame CS).
- Linux layer: `smp_cpus_for_tasks()` = online CPUs (affinity, /proc/cpuinfo, /sys/devices/system/cpu/*, getcpu).
- Limits: device IRQs and the tick workload stay on the BSP and wait while an AP holds the BKL (a long USB bulk read on
  an AP stalls the compositor); mprotect(PROT_NONE) does not revoke present pages (pre-existing).

Each stage: own branch/worktree, review of the actual diff by the brain, QEMU first, then one stick test per
laptop with a `dmesg | grep -i -e smp -e apic -e cpu` photo.

### WP-250 (stage 3a): allocator locks in, tick thread left out

- Built and kept: leaf spinlocks `pmm_lock` and `heap_lock` (`spinlock_t`, IRQ safe, TLB-flush aware spin loop in
  `smp.h`). Lock order BKL -> heap -> pmm. Holders never sleep, never call `bkl_*`, never print (kprintf and the
  profiler run after the unlock). `page_ref`/`page_unref` were already atomic; the refcount stores in the
  allocator are atomic now too. The allocators therefore no longer depend on the BKL for their own data.
- Tried and not merged: a BSP-pinned kernel thread `ktick` (gui_tick, usb_poll/usb_deferred, net_poll, persist_tick,
  tty status), woken by the PIT tick, run first on the BSP, preempted task resumes after it; audio_poll, sleepers,
  signal timers and the slice stay in the IRQ. It passes `make test` at SMP=1/4/12 and nosmp and runs Firefox, but a
  QEMU -smp 4 Firefox launch (one run each) showed no gain: BKL spin 72.4 s -> 88.0 s, exec-to-window 82 s -> 98 s,
  compositor frame 1.6 ms -> 5.2 ms (3 frames), `vector 0x20` hold 14.2 s -> 7.4 s but `idle wake` hold 12.5 s -> 17.6 s.
  The heavy work still runs under the BKL, only the label moves; the thread adds two context switches and two CR3
  loads per millisecond. The patch is kept in `docs/design/wp250-ktick.patch` (apply with `git apply`). It only pays
  off once the work it runs can drop the BKL (stage 3b and later).

### WP-300 (stage 3b): per-mm lock, page-cache leaf lock, lock-free user page faults, chunked pipe I/O

- Per-address-space nestable spinlock `mm->lock` (`mm_lock` / `mm_unlock` in `kernel/include/mm.h`) and page-cache leaf
  spinlock `pc_lock` (`pagecache_peek_ref` in `kernel/mm/pagecache.c`).
- Lock-free user page fault fast path `vmm_fault_fast()` (`kernel/mm/vma.c`) and `vmm_resolve_cow_fast()` (`kernel/mm/vmm.c`)
  wired into `isr_dispatch()` (`kernel/arch/idt.c`) before `bkl_enter()`. Resolves anonymous demand-zero faults, stack growth,
  unshared COW faults, stale-TLB retries, and cached file-backed RO/COW page faults in parallel across CPUs without taking the BKL.
- Chunked ring-buffer `memcpy` pipe reads/writes in `kernel/fs/pipe.c`.

### WP-303 (stage 3c): futex leaf lock, per-pipe spinlock, lock-free fast syscalls, scheduler load spread & IOAPIC inspection

- Leaf spinlock `futex_lock` in `kernel/proc/futex.c` (lock order `BKL -> mm->lock -> futex_lock -> heap_lock -> pmm_lock`)
  plus `futex_fast_try()` for lock-free uncontended `FUTEX_WAIT` (`-EAGAIN`) and `FUTEX_WAKE` (`0` when bucket empty) without the BKL.
- Per-pipe `spinlock_t lock` in `struct pipe` (`kernel/fs/pipe.c`) protecting ring-buffer state.
- Expanded `vdso_fast_syscall()` (`kernel/arch/vdso.c`) to handle `getpid`, `gettid`, `getppid`, `getuid`, `getgid`, `geteuid`,
  `getegid`, `brk(0)`, `futex_fast_try`, and native LumOS `SYS_GETPID`, `SYS_GETPPID`, `SYS_UPTIME` without acquiring the BKL.
- `sched_kick()` (`kernel/arch/bkl.c`) binds newly spawned tasks (`t->last_cpu < 0`) to the kicked idle CPU so the parent's CPU
  does not immediately steal freshly forked children before the kicked AP wakes.
- MADT IOAPIC hardware inspection and Interrupt Source Override reporting in `kernel/arch/smp.c` (`/proc/smp`).

### WP-310 (stage 3d): IOAPIC redirection routing, call-function IPI (0xF2), single-page invlpg shootdown, lock-free pipe I/O & work stealing

- Active IOAPIC redirection table programming in `kernel/arch/smp.c` (`ioapic_set_gsi`, `ioapic_route_isa_irq`, `smp_ioapic_active`),
  honoring MADT Interrupt Source Overrides (e.g., IRQ 0 -> GSI 2) with a 5 ms PIT timer verification window and automatic 8259
  Virtual Wire fallback, integrated with `pic_eoi`/`pic_unmask`/`pic_mask` (`kernel/arch/pic.c`).
- Cross-CPU Call-Function IPI (`CALLFUNC_VECTOR = 0xF2`) via `smp_call_on_cpu()` and `smp_call_all_others()` in `kernel/arch/bkl.c`
  and `kernel/arch/idt.c`, serviced both in the lock-free IPI handler and inside `bkl_enter()` / `spin_lock_irqsave()` spin loops.
- Single-page `invlpg` cross-CPU TLB shootdown (`tlb_note_page()` in `kernel/arch/bkl.c`, wired into `vmm_map`, `vmm_unmap`, and
  `vmm_resolve_cow` in `kernel/mm/vmm.c`), automatically coalescing to a full `CR3` reload when multiple pages are unmapped.
- Lock-free buffered pipe read/write fast path (`pipe_rw_fast()` in `kernel/fs/pipe.c` under `mm->lock -> files->lock -> pipe->lock`),
  plus `brk(0)` and `futex_fast_try()` wired into `vdso_fast_syscall()` (`kernel/arch/vdso.c`).
- Per-CPU scheduler context-switch and work-stealing telemetry (`sched_switches`, `tasks_stolen`, `st_work_steals`) and proactive
  idle-AP wakeup balancing in `kernel/proc/sched.c`.
