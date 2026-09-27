# Linux compatibility layer — design (Track B)

Goal: run unmodified Linux x86_64 programs on the Monis kernel, up to GTK apps and Firefox.
Milestones: M1 static BusyBox (done) → M2 memory/threads/signals → M3 dynamic glibc programs →
M4 Wayland display server in Monis → M5 GTK apps, Firefox.

## Personality (M1, done)
- `task->personality` = PERS_MONIS / PERS_LINUX, chosen at exec: Monis binaries carry a
  `.note.monis` ELF note (crt0.asm + user/linker.ld), anything else is Linux.
- `syscall` instruction entry (kernel/arch/isr.asm `syscall_entry`) builds an int-0x80-shaped
  frame and shares isr_common/isr_return; MSRs set in cpu.c. FS base swapped per task in sched.c.
- Linux syscalls: kernel/linux/linux_syscall.c, ABI structs/numbers in kernel/linux/linux_abi.h.
  Monis errno values are already Linux-numbered.

## M2 — memory management, threads, signals

### Stage 1: page refcounts + copy-on-write fork
- `struct page_info { uint32_t refs; }` array indexed by PFN, sized from pmm_usable_top()
  (4 GiB RAM → 1 Mi entries, 4 MiB). pmm_alloc/pmm_alloc_zero set refs = 1.
  `page_ref(phys)`, `page_unref(phys)` (frees at 0). Kernel/DMA pages that are never shared keep
  working through pmm_free as before.
- PTE bit 9 (software-available) = PTE_COW.
- `vmm_clone_space` (fork): instead of copying, for every present user PTE: `page_ref(frame)`;
  if it is writable (or already COW), clear PTE_W and set PTE_COW in BOTH parent and child.
  Read-only pages are simply shared. Flush the parent's TLB (reload CR3) afterwards.
- `vmm_free_space` / munmap: `page_unref(frame)` instead of pmm_free.
- Page fault (vector 14), write fault on a present PTE with PTE_COW:
  refs == 1 → set PTE_W, clear PTE_COW; else allocate, copy 4 KiB, map the copy writable,
  `page_unref(old)`. invlpg the address. Anything else keeps today's behaviour (signal/kill).
- Faults taken in KERNEL mode on a user address (< USER_TOP) while serving a syscall
  (copy to/from user) must run the same resolution first; only unresolved ones are fatal.
  Check that uok()/user-copy helpers do not assume writable PTEs (they must accept COW pages and
  let the write fault resolve them).
- Benefit for Monis itself: fork becomes cheap (the browser/fetch helpers, shell pipelines).

### Stage 2: VMAs + demand paging + mmap/mprotect/munmap
- `struct vma { start, end, prot (R/W/X), flags (ANON/FILE/SHARED/STACK/GROWSDOWN), inode, off }`
  sorted list per address space. ELF segments, brk heap, stack and mmaps are all VMAs.
- Fault on a non-present page inside a VMA: anonymous → zero page; file-private → allocate and
  read the file bytes at the offset (rest zero). Stack VMA grows down to an 8 MiB limit.
  Access outside VMAs or against prot → SIGSEGV (Stage 4 delivers it; until then kill).
- Linux mmap: anonymous/file, MAP_PRIVATE/MAP_SHARED(read-only file for now)/MAP_FIXED/
  MAP_FIXED_NOREPLACE, hint, top-down placement below the stack gap. munmap/mprotect split VMAs
  and update PTEs. brk grows the heap VMA.
- Writable MAP_SHARED (memfd, /dev/shm — Wayland needs it in M4) requires a page cache: later.

### Stage 3: threads + futex
- `struct mm` (pml4, vmas, brk, mmap base, users) shared by threads; `task->mm`.
- clone with CLONE_VM|CLONE_FS|CLONE_FILES|CLONE_SIGHAND|CLONE_THREAD|CLONE_SYSVSEM|
  CLONE_SETTLS|CLONE_PARENT_SETTID|CLONE_CHILD_CLEARTID (the glibc/musl pthread_create set);
  tid/tgid, getpid returns tgid, gettid tid; exit vs exit_group; clear_child_tid + futex wake
  on thread exit. Shared fd table needs refcounted `struct files`.
- futex: FUTEX_WAIT/WAKE (+ _PRIVATE, _BITSET, timeouts) hashed by (mm, uaddr).

### Stage 4: signals
- Pending/blocked masks per thread, handlers per process; delivery on return to user mode with a
  Linux rt_sigframe (ucontext + siginfo, SA_RESTORER trampoline), rt_sigreturn, SA_RESTART,
  sigaltstack, SIGCHLD on child exit, SIGSEGV/SIGBUS/SIGFPE from faults, kill/tgkill/tkill.

### Stage 5: odds and ends
- execve envp, 6 syscall args (r8, r9), symlinks in VFS/MonisFS, /proc/self/{exe,maps,fd},
  /dev/{null,zero,urandom,tty}, eventfd, timerfd, epoll, AF_UNIX sockets (needed by M3/M4).

Every stage: make rc=0, make test PASS, QEMU check of Monis apps + BusyBox, commit on main.
