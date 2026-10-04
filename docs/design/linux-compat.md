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

## M4: Wayland bridge (WP-204)

Linux GUI apps open windows on the Monis desktop through a Wayland server that is itself a Linux
process owning Monis windows.

### Window bridge syscalls
Private Linux syscall numbers (far above any real one) map 1:1 to the Monis window syscalls
(`kernel/linux/linux_ext.c`, no `kernel/gui` change):

| Linux nr | Monis call |
|---|---|
| 0x4D00 | `win_create(struct win_desc *)` (SYS_WIN_CREATE) |
| 0x4D01 | `win_present(id, struct win_blit *)` |
| 0x4D02 | `win_event(id, struct win_event *, timeout_ms)` |
| 0x4D03 | `win_ctl(id, op, arg)` (title, close, `WINCTL_SCREEN` = screen size) |

Only a process whose `task.exe` is `/linux/usr/libexec/monis-wayland` (or `/usr/libexec/...`) may use
them; anything else gets `-EPERM`, so a random Linux program cannot open Monis windows behind the
compositor. The Linux default environment now carries `WAYLAND_DISPLAY=wayland-0`,
`XDG_RUNTIME_DIR=/tmp/xdg`, `GDK_BACKEND=wayland`, `GTK_CSD=0` (the Monis Rail chrome frames the windows),
`NO_AT_BRIDGE=1`, `GSETTINGS_BACKEND=memory`, `GTK_A11Y=none`, `LANG=C.UTF-8`, `XDG_DATA_DIRS`.
`/bin/init` starts the server when the desktop is up (and restarts it up to 5 times if it dies).

### monis-wayland (`third_party/linux-bin/monis-wayland-src/`)
libwayland-server on a `wl_event_loop`; a 4 ms timer polls `WIN_EVENT(timeout 0)` for every window and
every 16 ms fires frame callbacks. Globals: wl_compositor (v4), wl_shm (libwayland's own, ARGB/XRGB8888),
wl_subcompositor (roles accepted, not composited), wl_output (screen size, 60 Hz), wl_seat v7 (pointer
enter/leave/motion/button/axis with surface-local coordinates; keyboard with an embedded "us" XKB keymap
sent as a regular file because Monis can only mmap MAP_PRIVATE files; repeat disabled because Monis
delivers press events only and the server synthesizes press+release), xdg_wm_base v4 (toplevel = one
`WIN_RESIZABLE` Monis window; title -> `WINCTL_SET_TITLE`; `WEV_RESIZE` -> configure; `WEV_CLOSE` ->
`xdg_toplevel.close`, forced after 1.5 s), xdg_popup (menus are composited into the parent's Monis window
because the window API has no positioned borderless windows; a click outside sends `popup_done`),
zxdg_decoration_manager_v1 (always server-side), wl_data_device_manager (stub). Commit copies the damaged
rect of the shm buffer into a persistent per-surface copy, presents it with `WIN_PRESENT`, and releases
the buffer at once. Keys: Monis ASCII/WK_* -> evdev codes (+ shift/ctrl/alt modifiers).
A `-DHOST_FAKE` build runs the same server on the WSL host with PPM dumps and scripted input; foot was
debugged that way before the first QEMU boot.

### Kernel pieces that apps needed
`linux_pty.c`: /dev/ptmx + /dev/pts/N with a small line discipline (needed by foot); flock stub;
chmod/chown family accepted; link -> EPERM (fontconfig falls back to mkdir locks); shm objects up to 1 GiB
(sparse); `LANG=C.UTF-8` with the Debian C.utf8 locale in the sysroot.

### Gaps
No subsurface compositing, no xdg-output / viewporter / fractional scale / cursor-shape (clients use
client-side cursors drawn into their own surface, not the Monis cursor), no clipboard (data device is a
stub), keyboard layout is "us" only, no key release/repeat timing, no GL (shm only), no icon theme.

### Client status
wl-demo, foot (bash, ls) and `gtk-hello` (GTK3: menu bar with a popup menu, entry, button) run framed by the
Monis chrome with rail entries; verified in QEMU (button click, typing, menu popup) and on the WSL host with
the fake bridge (clipboard copy/paste inside GTK goes through the server's wl_data_device).

GTK3 root cause (found with `mmapcheck` and `pixtest`, see `monis-wayland-src/`): kernel file mappings were
fine (byte-exact against pread for 8 MB libgtk). gdk-pixbuf 2.42 (Debian build, GDK_PIXBUF_USE_GIO_MIME)
sniffs image types with `g_content_type_guess`, which needs the shared-mime-info database; without
`/usr/share/mime/mime.cache` every PNG (all of GTK's icons) was "Unrecognized image file format". The sysroot
now carries `usr/share/mime/mime.cache`, the gdk-pixbuf loaders + cache, glib schemas (org.gtk.Settings.*),
an xkb-data subset, hicolor index.theme. Sysroot size: 52 MB (was 8.4 MB before WP-204).

Window geometry: GTK3 always draws client-side decorations and shadows on Wayland. The server honours
`xdg_surface.set_window_geometry`: the Monis window is the geometry rectangle, input coordinates are shifted
by the geometry origin, popups are positioned relative to it and alpha-blended into the parent. GTK's own
title bar is still drawn inside the Monis chrome (GTK3 has no xdg-decoration support).

### Gaps
No subsurface compositing, no viewporter / xdg-output / fractional scale / cursor-shape (set_cursor is
accepted and ignored; clients keep the Monis cursor), clipboard is selection-only (no drag and drop, no
primary selection), keyboard layout is "us" only, no key release / repeat timing (Monis delivers presses only),
no GL (shm only), no icon theme beyond the icons compiled into libgtk. Linux execve ignores the caller's
environment (fixed default env in proc.c), so per-process variables cannot be set yet.

## M5: Firefox (WP-209)

Firefox ESR 153.4.0 runs under the Linux personality with software WebRender, single content process,
no sandbox. Installed at `/linux/opt/firefox` (staged at build time from the git-ignored
`third_party/firefox-esr/`, an extracted `firefox-153.4.0esr.tar.xz` minus updater, crashreporter,
pingsender, vaapitest, vulkantest, signatures, gmp-clearkey, libonnxruntime, libmozinference: -18 MB).
Launcher `/linux/usr/bin/firefox` (a `#!/linux/bin/bash` script) sets the Wayland/no-sandbox/software
environment and a throw-away profile in `/tmp/.mozilla-monis` (not `/home`, which is snapshotted to the
64 MiB data partition); `user.js` is `/linux/usr/share/monis/firefox-user.js`.

What it needed from the kernel / compositor:

- execve passes the caller's envp (previously a fixed list); `#!` interpreter support in `load_image`.
- Memory: the initrd module pages are returned to the PMM while unpacking (payload costs 1x RAM, not 2x).
  The test ISO (`initrd-test.tar`) omits the Firefox payload so `make test` still runs in 512 MiB;
  `QEMU_COMMON` is 3 GiB.
- `FIONREAD`/`FIONBIO` on AF_UNIX sockets (Firefox's Wayland proxy), `RLIMIT_NOFILE` = 256 (a forked child
  looped over 2^63 descriptors), `ARCH_SET_GS`/`ARCH_GET_GS` with a per-thread `gs_base` (RLBox wasm),
  getrandom with persistent TSC-stirred state (mojo port-name collisions), real CLOCK_REALTIME (RTC epoch;
  it used to be uptime), absolute futex / clock_nanosleep deadlines, stubs for readahead, getresuid,
  getpriority/setpriority, sched_get_priority_*, clock_getres, fsync/fdatasync.
- monis-wayland: `org_kde_kwin_server_decoration_manager` (GTK3 stops drawing a title bar) and real
  `wl_subsurface` compositing (position, z-order, nesting, XRGB) onto the toplevel's buffer.
- Debug aids: `ps` also dumps the last syscall of every sleeping Linux thread to the serial log
  (`lxdbg:`), execs of Linux programs are logged (`lxexec:`), Linux process exits are logged.

Known gaps: bookmarks/history disabled (places.sqlite lock), CJK/emoji fonts, no audio, title bar font
shows UTF-8 punctuation as mojibake, the first start takes minutes under TCG (no KVM).
