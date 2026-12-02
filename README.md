<p align="center">
  <img src="monis_logo.png" alt="Monis" width="140">
</p>

# Monis

Monis is a 64-bit (`x86_64`) Unix-like operating system written from scratch in C and assembly. It boots via UEFI (GRUB / Multiboot2) into a custom 60 FPS compositing desktop (**The Rail**), includes a Linux binary compatibility subsystem (`LinuxKPI`, Wayland compositor, DRM/KMS/PRIME, Mesa 25 OpenGL/EGL), and persists `/home` directly to its boot medium.

> [!IMPORTANT]
> **Safe to Try — Zero Risk to Your PC**
> - **Never writes to your internal SSD/HDD** — Monis runs from RAM and saves `/home` exclusively to the USB stick. Your Windows/Linux installation is 100% untouched.
> - **Disable Secure Boot** before booting on real hardware (`F12` / `F11` / `F8` / `Esc` boot menu, **UEFI mode**).
> - **Broad PC & VM support** — Universal framebuffer works on Intel, AMD, and NVIDIA GPUs at any resolution; USB 2.0/3.0 (`xHCI`/`EHCI`), PS/2, I2C HID, Intel HDA audio, Ethernet (`e1000` / Realtek `r8169` / JMicron), and Intel Wi-Fi (`iwlwifi`).

## Screenshots

| The Rail Desktop | Terminal (`fetch` & `uname -a`) |
| :---: | :---: |
| ![Monis Desktop](screenshots/01_desktop.png) | ![Monis Terminal](screenshots/02_terminal.png) |

| Files | System Settings |
| :---: | :---: |
| ![Monis Files](screenshots/03_files.png) | ![Monis Settings](screenshots/04_settings.png) |

## Evolution of Monis

From a bare text-mode kernel to a Wayland desktop running Firefox and real-hardware Wi-Fi:

| Day 1 — Text Terminal (Sep 24) | First Desktop GUI (Sep 24) | First Custom Browser (Sep 25) |
| :---: | :---: | :---: |
| ![Day 1 Terminal](screenshots/evolution/evo_01_terminal.png) | ![First GUI](screenshots/evolution/evo_02_first_gui.png) | ![First Browser](screenshots/evolution/evo_03_first_browser.png) |

| First Wayland Client (Oct 1) | First Firefox ESR Boot (Oct 4) | The Rail Desktop (Today) |
| :---: | :---: | :---: |
| ![First Wayland](screenshots/evolution/evo_04_first_wayland.png) | ![First Firefox](screenshots/evolution/evo_05_first_firefox.jpg) | ![The Rail Today](screenshots/04_settings.png) |

## Prebuilt Bootable Image (`monis-usb.img`)

The complete bootable UEFI disk image (`monis-usb.img`, ~982 MiB, pure English, US keyboard default) is available on the [GitHub Releases](https://github.com/monis-os/Monis/releases/latest) page:

- **Download directly** from [Releases](https://github.com/monis-os/Monis/releases/latest), extract `monis-usb.img`, and verify the SHA-256 checksum.
- **Or build from source** with `make PUBLIC_BETA=1 -j$(nproc) build/monis-usb.img`.

---

## Running in a Virtual Machine (QEMU / OVMF)

`monis-usb.img` boots via **UEFI**, so pass OVMF firmware (`sudo apt install ovmf` on Debian/Ubuntu/WSL):

### Linux / WSL (with KVM acceleration)
```sh
qemu-system-x86_64 \
  -enable-kvm -cpu host -smp 4 -m 4096M \
  -bios /usr/share/OVMF/OVMF_CODE.fd \
  -drive file=build/monis-usb.img,format=raw,if=none,id=stick \
  -device qemu-xhci,id=xhci \
  -device usb-storage,bus=xhci.0,drive=stick \
  -device usb-kbd,bus=xhci.0 -device usb-tablet,bus=xhci.0 \
  -device intel-hda -device hda-duplex \
  -netdev user,id=net0 -device e1000,netdev=net0 \
  -vga std
```
*(Without KVM, replace `-enable-kvm -cpu host` with `-accel tcg,thread=multi`.)*

### Windows (QEMU with OVMF)
```powershell
qemu-system-x86_64.exe -smp 4 -m 4096M `
  -bios OVMF_CODE.fd `
  -drive file=build\monis-usb.img,format=raw,if=none,id=stick `
  -device qemu-xhci,id=xhci `
  -device usb-storage,bus=xhci.0,drive=stick `
  -device usb-kbd,bus=xhci.0 -device usb-tablet,bus=xhci.0 `
  -device intel-hda -device hda-duplex `
  -netdev user,id=net0 -device e1000,netdev=net0 `
  -vga std
```

---

## Running on Real Hardware (USB Flash Drive)

`monis-usb.img` is a UEFI disk image containing:
1. **EFI System Partition (ESP)** — UEFI (`BOOTX64.EFI`) + GRUB kernel & initrd
2. **MonisFS Data Partition (`0x7F`)** — transactional `/home` snapshot storage
3. **Payload Partition (`0x7E`)** — Linux sysroot, Wayland, Mesa 25, OpenJDK 21, and Firefox ESR

### Flashing to a USB Drive
1. **Windows (Rufus or balenaEtcher):**
   - Open **Rufus**, select your USB drive, pick `monis-usb.img`, and click **START** (if prompted, choose **DD Image mode**).
   - If Windows prompts *"You need to format the disk"*, click **Cancel** (those partitions belong to Monis).
2. **Linux / macOS (`dd`):**
   ```sh
   sudo dd if=monis-usb.img of=/dev/sdX bs=4M status=progress conv=fsync
   ```
   *(Replace `/dev/sdX` with your USB block device.)*
3. **Booting:**
   - Make sure **Secure Boot is disabled** in your PC's UEFI/BIOS settings.
   - Insert the USB drive into any 64-bit `x86_64` UEFI PC (at least 4 GiB RAM recommended), open your firmware boot menu (`F12`, `F11`, `F8`, or `Esc`), and select the USB stick.

---

## Desktop & Shortcuts

- **The Rail (left dock):** Launch Terminal, Files, Firefox, Minecraft Launcher, Notes, Calculator, System Monitor, Settings, and built-in games.
- **Command Bar:** Press **Super (Windows key)** or **Ctrl+Esc** to search apps, run shell commands (`> cmd`), or search the web (`? query`).
- **Workspaces & Windows:** **Alt+Tab** switches windows, **Alt+F4** closes the focused window, **Super+D** toggles show desktop, and the workspace indicator on the Rail switches across 4 workspaces.
- **Persistent `/home`:** Everything in `/home` is automatically snapshotted to the USB data partition (`0x7F`) every 30 seconds on change, on `sync`, and on clean Shutdown / Restart. Monis never writes to internal hard drives unless explicitly mounted.

---

## Building from Source (Debian / Ubuntu / WSL)

```sh
sh scripts/setup-toolchain.sh     # installs gcc, nasm, grub, xorriso, mtools, qemu
make -j$(nproc)                   # builds build/monis.iso and build/monis-usb.img
make run                          # boots build/monis-usb.img in QEMU
make test                         # runs automated headless self-test suite
```

## Repository Layout

```text
boot/          GRUB configuration
include/monis/ shared kernel/userland ABI headers
kernel/        arch/x86_64, mm, proc, fs, drivers, linuxkpi, gui, usb, net, core
shared/        2D anti-aliased vector graphics and font engine
user/libc/     Monis C library
user/libgui/   userland GUI toolkit
user/bin/      native userland applications & utilities
rootfs/        base files packed into the initial RAM disk (/etc, /home)
scripts/       build, packaging, and automated QEMU verification scripts
```
