# Monis OS

Monis is a 64-bit (`x86_64`) Unix-like operating system written from scratch in C and assembly. It boots via UEFI or legacy BIOS (GRUB / Multiboot2) into a custom 60 FPS compositing desktop (**The Rail**), includes a Linux binary compatibility subsystem (`LinuxKPI`, Wayland compositor, DRM/KMS/PRIME, Mesa 25 OpenGL/EGL), and persists `/home` directly to its boot medium.

![Monis Logo](docs/monis_logo.png)

## Prebuilt Bootable Image (`monis-usb.img`)

The complete bootable hybrid UEFI/BIOS disk image (`monis-usb.img`) is included directly with this repository and in [GitHub Releases](https://github.com/monis-os/Monis/releases):

- **From a `git clone` of this repository (Linux / WSL / macOS):**
  ```sh
  sh scripts/unpack-usb-img.sh
  # Produces build/monis-usb.img
  ```
- **From a `git clone` of this repository (Windows PowerShell):**
  ```powershell
  powershell -ExecutionPolicy Bypass -File scripts\unpack-usb-img.ps1
  # Produces build\monis-usb.img
  ```
- **Or download directly** from the [Releases page](https://github.com/monis-os/Monis/releases/latest).

---

## Running in a Virtual Machine (QEMU / KVM)

Once `build/monis-usb.img` is unpacked (or built with `make`), boot it in QEMU:

### Linux / WSL (with KVM acceleration)
```sh
qemu-system-x86_64 \
  -enable-kvm -cpu host -smp 4 -m 4096M \
  -drive file=build/monis-usb.img,format=raw,if=none,id=stick \
  -device qemu-xhci,id=xhci \
  -device usb-storage,bus=xhci.0,drive=stick \
  -device usb-kbd,bus=xhci.0 -device usb-tablet,bus=xhci.0 \
  -device intel-hda -device hda-duplex \
  -netdev user,id=net0 -device e1000,netdev=net0 \
  -vga std
```
*(Or simply run `make run`.)*

### Windows (QEMU with WHPX or TCG)
```powershell
qemu-system-x86_64.exe -smp 4 -m 4096M `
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

`monis-usb.img` is a hybrid UEFI + Legacy BIOS disk image containing:
1. **EFI System Partition (ESP)** — UEFI (`BOOTX64.EFI`) + GRUB kernel & initrd
2. **MonisFS Data Partition (`0x7F`)** — transactional `/home` snapshot storage
3. **Payload Partition (`0x7E`)** — Linux sysroot, Wayland, Mesa 25, OpenJDK 21, and Firefox ESR

### Flashing to a USB Drive
1. **Windows (Rufus or balenaEtcher):**
   - Open **Rufus**, select your USB drive, pick `build/monis-usb.img`, and click **START** (if prompted, choose **DD Image mode**).
   - If Windows prompts *"You need to format the disk"*, click **Cancel** (those partitions belong to Monis).
2. **Linux / macOS (`dd`):**
   ```sh
   sudo dd if=build/monis-usb.img of=/dev/sdX bs=4M status=progress conv=fsync
   ```
   *(Replace `/dev/sdX` with your USB block device.)*
3. **Booting:**
   - Insert the USB drive into any 64-bit x86_64 PC (at least 4 GiB RAM recommended), open your firmware boot menu (`F12`, `F11`, `F8`, or `Esc`), and boot the USB stick in either **UEFI** or **Legacy/CSM** mode.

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
