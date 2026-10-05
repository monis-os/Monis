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

## Ideas (to evaluate)
- "Monis Store"-style app catalog that installs Debian packages into the Linux sysroot.
- Command bar plugins: unit/currency conversion, file search across /home, recent files, settings
  search, "open with Firefox".
- Workspaces overview (Super+Tab): all 4 workspaces side by side with live thumbnails.
- Notification center history in the status sheet; Do-Not-Disturb toggle.
- Screenshot tool (Print Screen → region select → saves to Pictures + toast).
- Night light (warm tint) and per-app volume once sound exists.
- Native "Monis Welcome" app on first boot: pick wallpaper, keyboard layout, Wi-Fi, user name.
