# WCL: Windows Compatibility Layer (plan)

Goal (owner, 2026-10-05): run real Windows applications on Monis. That means full compatibility, not only
"simple 32-bit apps": desktop apps such as Notepad++, 7-Zip, Office and Photoshop, and later DirectX games
without kernel anti-cheat (target: God of War 2018). Reason: people want to leave Windows but need their apps.

## 1. Strategy: Wine on the Linux layer, not a Win32 rewrite

- Monis already runs unmodified Linux x86_64 programs (docs/design/linux-compat.md: glibc, GTK3, Wayland,
  Firefox ESR 153). Wine is ~30 years of Win32 re-implementation for Linux, and Valve's Proton (Steam Deck)
  builds on it. **WCL = upstream Wine (Linux build) running on the Monis Linux personality.**
- Writing our own Win32 (the ReactOS approach, since 1996) is ruled out: decades of work, still behind Wine.
- Consequence: Monis can reach what Wine/Proton reaches on Linux. Our job is to make the Linux layer, the
  graphics stack and the desktop integration good enough. Upstream Wine fixes then arrive for free.
- Binaries come from official sources only: Debian packages (deb.debian.org), or WineHQ / Valve
  releases on their official sites or GitHub. They are staged into the sysroot, not committed to git
  when they are large (same rule as Firefox).

## 2. Stages

| Stage | Goal | Done when | Estimate |
|---|---|---|---|
| W0 | Prerequisites | SMP (all cores), TCP listen/loopback, AF_UNIX DGRAM/abstract, `/proc/self/fd`, robust signals; done or confirmed not needed by W1 | 2-4 weeks (SMP is the big part) |
| W1 | Wine starts | `wine64 cmd /c echo hello` and `wine64 winecfg` (no GUI) run; wineserver stays up; prefix created in `/home/.wine` | days to 2 weeks |
| W2 | Windows apps in Monis windows | winewayland.drv on monis-wayland: Notepad, winecfg, regedit, winemine open as Rail-framed windows; keyboard, mouse, clipboard | 1-2 weeks |
| W3 | Feels native | double-click `.exe`/`.msi` in Files; installers run; Start/command-bar entries for installed apps; icons from the PE resources; Windows drive `C:` shown in Files | 2-4 weeks |
| W4 | Real apps, one by one | Notepad++, 7-Zip, Paint.NET (needs .NET via wine-mono), LibreOffice-free test of Office 2010/2016, Photoshop CS6 / CC 2015-2019, Steam client | months, app by app |
| W5 | 3D and games | Vulkan on real GPUs (needs the NVIDIA port, docs/design/tulpar.md), DXVK (D3D9-11) and VKD3D-Proton (D3D12); target God of War 2018 playable on the Tulpar | 6-12 months, mostly the GPU driver |

Order of work: W0 SMP can run in parallel with W1/W2, because W1/W2 mostly stress the Linux layer.

## 3. Technical notes

### Linux layer pressure points (expect these to break first)
- **WoW64**: use Wine's new WoW64 mode (32-bit Windows code inside 64-bit Unix processes), so no 32-bit
  Linux userland is needed. Requires `modify_ldt`/LDT or 32-bit code segments in our GDT for 32-bit Windows
  code, and a correct `arch_prctl`/`%gs`/`%fs` per thread (partly done for Firefox).
- **wineserver**: AF_UNIX + SCM_RIGHTS fd passing (done), many threads, `poll`/`epoll`, `ptrace` NOT needed in
  normal operation.
- **Synchronisation**: futex performance matters (fsync/ntsync path). Linux 6.14+ `ntsync` (/dev/ntsync) is the
  modern route; implementing a Monis `/dev/ntsync` is a good later speed-up.
- **Memory**: Windows apps reserve huge address ranges (`MAP_NORESERVE`, `PROT_NONE`, top-down placement,
  fixed low addresses for PE images at 0x400000/0x10000000, guard pages, `mremap`). Our VMA code must handle
  thousands of mappings efficiently.
- **Signals**: SIGSEGV/SIGILL handlers with full ucontext editing (Windows SEH is built on this), `sigaltstack`,
  SIGUSR1 for thread suspend.
- **Files**: case-insensitive lookups are done by Wine in user space, but it hammers `getdents64`, `stat`,
  `openat` relative to dirfds, `fstatat`, `statx`, `inotify` (stub ok), `flock`. Fast VFS paths matter.
- **Time**: `clock_gettime` via vDSO would help a lot (Wine calls it constantly).

### Graphics
- W2/W3 use winewayland.drv with shm buffers on monis-wayland (same path as GTK/Firefox). Needed protocol
  additions: subsurfaces (done), xdg-output, cursor-shape or wl_pointer.set_cursor with a real cursor surface,
  viewporter, and pointer constraints/relative pointer for games.
- OpenGL/Vulkan before real drivers: Mesa llvmpipe / lavapipe (software rendering) for correctness testing.
  It is slow but proves the stack.
- Real GPU: NVIDIA open kernel module port (RTX 2060 = Turing, supported by open-gpu-kernel-modules with GSP
  firmware) plus NVIDIA's Linux user-space libraries running through the Linux layer. This is the single
  biggest risk of the whole plan. Intel iGPU (K52JC Ironlake, Tulpar UHD 630 disabled in firmware) is not a
  game target.

### Desktop integration (Rail, docs/design/rail.md)
- Windows apps get normal Rail windows, rail entries and Alt+Tab thumbnails, so they don't look foreign.
- Files: `.exe` opens with "Run with Windows compatibility"; the context menu has "Install" for `.msi`.
- Settings > Apps lists installed Windows programs (from the Wine prefix) with Uninstall.
- No em dashes or en dashes in any visible text.

## 4. Limits (say these honestly to users)
- Kernel-level anti-cheat (Valorant, Fortnite, many online shooters) will not work. It does not work on Linux
  either.
- Newest Adobe Creative Cloud apps (Photoshop 2023+) do not run well even on Linux/Wine today (installer,
  sign-in, GPU features). Monis inherits Wine's status here; no date promised.
- Drivers for Windows hardware (printers with Windows-only drivers, etc.) cannot be used.
- Performance before SMP and real GPU drivers will be poor; that's expected in W1-W4.

## 5. Milestone checks
Each stage ends with: make rc=0, make test PASS, a QEMU screenshot of the result, an entry in the app
compatibility table below, and a commit on main. Real-hardware checks on the K52JC (apps) and the Tulpar
(games, GPU) when the stage needs it.

## 6. App compatibility table (to be filled in)

| App | Version | Status | Notes |
|---|---|---|---|
| cmd / notepad / winecfg | Wine built-in | planned W1/W2 | |
| Notepad++ | 8.x | planned W4 | |
| 7-Zip | 24.x | planned W4 | |
| Paint.NET | 3.5 (.NET 3.5) | planned W4 | wine-mono |
| Photoshop | CS6 | planned W4 | |
| God of War | 2018 | planned W5 | no anti-cheat; needs DXVK + NVIDIA |
