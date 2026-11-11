# Monis roadmap (living document)

Owner direction: own kernel (not Linux-based), Rail design language (docs/design/rail.md, the rail
itself is final), "Familiar & finished" polish (rail.md §8), real browser (Firefox) via the Linux
compatibility layer (docs/design/linux-compat.md), main laptop = Monster Tulpar T5 V19.2
(docs/design/tulpar.md), second = ASUS K52JC (BIOS boot, AR9285 Wi-Fi).

## Now (in progress)
1. Firefox ESR 153 on Monis (WP-209, main): execve env, GTK3 server-side decorations, initrd memory,
   /linux/opt/firefox + launcher + profile, iterate on failures, rail/command-bar entry.
2. Rail desktop + UEFI merged onto current main (WP-210) — main still shows the old desktop until then.
3. K52JC Wi-Fi diagnostics (WP-212): the card IS an AR9285 (168c:002b, BAR0 0xd4c00000) per Linux
   Mint; Monis silently fails → instrument every exit, then debug with a real boot log.

## Next (in order)
4. R3 "Familiar & finished" polish on the merged tree (WIP exists on branch
   worktree-agent-aeaad7addec513b1b, commit 11e9b0f): cursors, context menus, Alt+Tab, Files explorer,
   card Settings, dialogs, richer wallpaper + clock widget.
5. Performance:
   a. File-backed, demand-paged ELF segments + a shared page cache for read-only file pages
      (libxul 177 MB loaded once, shared by all Firefox processes).
   b. Free the initrd tar after unpacking; long-term read big payloads (Firefox) from the boot medium
      instead of RAM (read-only FS image on the USB/ISO).
   c. SMP: bring up all cores (APIC/IOAPIC, per-CPU data, scheduler locks) — big kernel project.
6. Rail stage 2 leftovers: boot screen (Rail-styled, seamless loader→kernel→lock), browser chrome
   restyle for the native browser, Firefox theme matching Rail (userChrome.css: graphite + amber).
7. Linux-layer gaps: TCP listen/accept (passive open) + loopback, AF_UNIX DGRAM/abstract,
   /proc/self/fd listing, dirfd-relative *at() calls, keyboard key-release + repeat events,
   xdg-decoration for GTK, subsurfaces, wp_viewporter, Turkish keyboard layout for Wayland apps.
8. Tulpar bring-up: xHCI (USB 3) + USB storage/HID, RTL8168 Ethernet, Intel HDA + ALC274 sound,
   I2C-HID touchpad, NVMe; Secure Boot via signed Monis loader + Debian shim + MOK; NVIDIA open
   kernel module port much later.
9. Sound: Intel HDA driver (both laptops), Monis sound server, ALSA/PulseAudio compatibility.
10. Kernel keyboard: deliver Unicode (Turkish ğ ş ı İ) instead of CP437 bytes.
11. Setup screen / installer (owner request 2026-10-05, later, not now): a Rail-styled setup app on the boot
    stick that installs Monis onto the internal HDD/SSD for everyday use and publishing. Needs a SATA (AHCI)
    and later NVMe driver first. Must be very careful with existing systems (the K52JC HDD has Linux Mint):
    dual-boot by default, a clear partition preview, and an explicit confirmation before anything is
    written or erased. Until the owner asks for it, Monis never writes to internal disks. The first-boot
    "Monis Welcome" ideas (wallpaper, keyboard layout, Wi-Fi, user name) can be part of the same flow.
12. Windows compatibility layer (WCL): Wine on the Linux layer, stages W0-W5, see docs/design/wcl.md.

## V1 goal (owner, 2026-10-08): Minecraft Java Edition, latest version, playable and stable on the Tulpar

Replaces God of War as the V1 target (God of War stays a long-term WCL goal). Path: SMP -> Linux layer
hardening for the JVM (threads, signals/safepoints, mmap) -> Mesa (llvmpipe first, NVIDIA later) with
OpenGL/EGL on monis-wayland -> pointer lock/relative pointer for camera control -> Linux app audio (ALSA,
OpenAL) -> RTL8168 Ethernet on the Tulpar -> launcher (official or Prism) with Microsoft login.

## Owner milestones (2026-10-08, long term, in build order)

Name is now **Monis** (branding spec: owner-approved logo and boot chime, see memory/branding notes).

| Phase | Milestone | Notes |
|---|---|---|
| 1 | Branding pass | Monis name in all visible text, logo on rail/boot/lock/About, exact boot sequence (chime WAV rendered from the approved prototype), real app logos (Firefox's own icon, etc.) |
| 1 | Tulpar input: USB 3 (xHCI 8086:06ED) + USB HID keyboard/mouse/storage | fixes "only the built-in keyboard works on the Tulpar" |
| 1 | Tulpar touchpad: Intel LPSS I2C (8086:06E8) + I2C-HID (UNIW0001) | not USB, needs its own I2C driver |
| 1 | Tulpar sound: ALC274 codec (10EC:0274, subsys 1D05:1088) on HDA 8086:06C8 | K52JC sound confirmed working on real hardware 2026-10-07 |
| 1 | Tulpar wired network: RTL8168 (10EC:8168) | gives the Tulpar internet long before AX201 |
| 1 | Turkish: Unicode keyboard path (ğ ş ı İ ç ö ü), Turkish Q layout (+ F), Turkish UI language (translation catalog, Settings > Language), also for Linux apps (XKB layout tr, LANG=tr_TR.UTF-8) | detection: keyboards do not report their layout, so suggest from the detected country (time zone / geolocation TR) with a toast, offer it in the setup screen, and a "press the key left of Enter" test to tell Q from F; UEFI PlatformLang when available |
| 2 | SMP: all CPU cores (LAPIC/IOAPIC, AP startup, per-CPU data, scheduler and kernel locks) | biggest speed-up; WCL stage W0 |
| 3 | Storage: AHCI (K52JC HDD) and NVMe (Tulpar SSD), read-only first | |
| 3 | Live mode + setup screen (installer) | boot from stick without installing; install only with explicit confirmation; dual-boot safe |
| 4 | Better Linux compatibility layer (LCL) | gaps found by Wine and the app store |
| 4 | App store for Linux apps (Debian packages into the sysroot) | |
| 4 | Wine/Proton shipped next to Firefox; WCL stages W1-W3 | docs/design/wcl.md |
| 5 | Intel AX201 Wi-Fi (iwlwifi-style, firmware based) | much bigger than AR9285 |
| 6 | NVIDIA open kernel module port + Mesa/Vulkan bridge | hardest item |
| 6 | WCL beta: DXVK/VKD3D games on the Tulpar | target God of War 2018 |

## Autonomous run (started 2026-10-09, owner at school, cannot reply)

Rules: main stays buildable, every merge needs make test PASS (SMP=1 and SMP=4); work in worktrees, one or two
agents at a time (usage limit); never write to internal disks; downloads only from official sources (Debian,
upstream project releases); nothing pushed to any remote; do not change the approved boot sequence or logo; only
work that can be fully tested in QEMU (no blind hardware drivers); one final image for the owner at the end of
the batch; if something fails three times, stop that item and record why here.

Queue, in order (mark each line DONE with the commit when finished):
Owner narrowed the scope the same day to exactly three jobs: SMP, Firefox sound, and the Intel AX201 Wi-Fi.
American keyboard and English are fine for now (Turkish dropped, Java/Mesa dropped).

0. WP-231 Firefox and Linux-app audio, running alongside the others (ALSA path, QEMU WAV capture proves it)
1. WP-250 SMP 3a: tick workload off the IRQ path (kernel thread), allocator spinlocks  (running)
2. WP-251 SMP 3b: page fault path and scheduler run-queue locks; stop when BKL spin is under 10% in a Firefox
   launch or Firefox at -smp 4 is 25% faster than -smp 1 in QEMU
3. WP-252 hardware-profile tests: make test-k52jc (Westmere 2c/4t, 3G, pc + EHCI, 1366x768) and make
   test-tulpar (Skylake-class 6c/12t, 16G, q35 + xHCI + OVMF, 1920x1080), plus a 30 minute soak
4. WP-260 Intel AX201 Wi-Fi (8086:06F0), stage A: firmware fetch + TLV parser, PCIe gen2 transport bring-up with
   exhaustive logging (cannot be emulated; tested later on the Tulpar from dmesg photos)
5. One final USB image for the owner, then a short report in this file

Log (newest first):
- 2026-10-09: scope is SMP + Firefox sound + AX201 (WP-231 resumed), Turkish and Java/Mesa dropped for now.
- 2026-10-09: queue created.

## Ideas (to evaluate)
- "Monis Store"-style app catalog that installs Debian packages into the Linux sysroot.
- Command bar plugins: unit/currency conversion, file search across /home, recent files, settings
  search, "open with Firefox".
- Workspaces overview (Super+Tab): all 4 workspaces side by side with live thumbnails.
- Notification center history in the status sheet; Do-Not-Disturb toggle.
- Screenshot tool (Print Screen → region select → saves to Pictures + toast).
- Night light (warm tint) and per-app volume once sound exists.
- Native "Monis Welcome" app on first boot: pick wallpaper, keyboard layout, Wi-Fi, user name.
