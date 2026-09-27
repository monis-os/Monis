# Bringing Monis up on the Monster Tulpar T5 V19.2 (Track E)
The user's main laptop (games happen here, not on the K52JC). Tongfang GK5CN6Z-family chassis.
| part | chip | ID | Monis today |
|---|---|---|---|
| CPU | i7-10750H (Comet Lake-H, 6C/12T) | — | runs (single core) |
| firmware | AMI Aptio UEFI, BIOS N.1.08 | — | BIOS/multiboot2 only; CSM option unknown |
| iGPU | UHD 630 CML-H GT2 | 8086:9BC4 | none (hidden in Windows: BIOS/MUX setting?) |
| dGPU | RTX 2060 Mobile TU106 | 10DE:1F15 | none (open-gpu-kernel-modules supports Turing) |
| USB | Comet Lake xHCI (+ NVIDIA USB-C xHCI) | 8086:06ED, 10DE:1ADA | no xHCI driver: can't see the boot stick |
| storage | NVMe WD 15B7:5003, SATA AHCI 8086:06D3 | | no NVMe/AHCI (not needed to boot from USB) |
| Ethernet | Realtek RTL8111/8168 | 10EC:8168 | none |
| Wi-Fi/BT | Intel AX201 CNVi / BT 8087:0026 | 8086:06F0 | none (needs an iwlwifi-class driver + firmware) |
| audio | Intel HDA 8086:06C8 + Realtek ALC274; NVIDIA HDMI audio 10DE:10F9 | | none (same HDA core as the K52JC) |
| keyboard | PS/2 via EC | — | works (existing PS/2 driver) |
| touchpad | I2C-HID "UNIW0001" on Intel LPSS I2C 8086:06E8 | | none (needs LPSS I2C + ACPI + HID) |
| display | 15.6" 1920x1080 144 Hz | | UEFI GOP framebuffer once booted via UEFI |
## Order (each step: QEMU/OVMF first, then a real-hardware photo test by the user)
1. UEFI boot: a GRUB EFI image + multiboot2 with the GOP framebuffer tag; the ACPI RSDP from the multiboot2 tags; the memory map from the multiboot2 tags; a USB stick image with an ESP. Test in QEMU with OVMF.
2. The xHCI driver + USB mass storage (BOT) + USB HID keyboard/mouse.
3. The RTL8168 driver (wired internet).
4. Intel HD Audio + a codec driver (ALC274 here, ALC269-family on the K52JC) + a Monis sound server; later ALSA/PulseAudio compatibility.
5. Touchpad: the LPSS I2C controller + ACPI _CRS + HID over I2C.
6. NVMe + AHCI, SMP, S3 sleep.
7. Wi-Fi AX201 (firmware loading + the MVM firmware API).
8. NVIDIA: a Monis OS-interface layer for NVIDIA's open kernel module (Turing needs GSP firmware) + NVIDIA's userspace libraries on the Linux layer → Vulkan → Proton/DXVK. Needs Linux-layer M3-M5, MSI/MSI-X, large BARs, DMA mapping.
Open questions for the physical machine: the CSM/Legacy toggle, a MUX / "dGPU only" option, the exact Tongfang sub-code, the EC model.

## Build tools (step 1 WIP)
- OVMF: already installed on the reference WSL/Debian host (`ovmf` 2025.02-8+deb13u1, `/usr/share/OVMF/OVMF_CODE_4M.fd` + `OVMF_VARS_4M.fd`). No download needed.
- grub-efi-amd64-bin: NOT installed on the host and there is no sudo/apt available. Downloaded the official Debian package directly:
  - URL: `http://deb.debian.org/debian/pool/main/g/grub2/grub-efi-amd64-bin_2.12-9+deb13u2_amd64.deb` (matches the installed grub-pc-bin's version exactly)
  - sha256: `d486d62c83aa197f83c1dd0560ffd96d91c896f4d58485164eb7e1623e7bfde2`
  - Extracted with `dpkg-deb -x` into `build/_deb-cache/grub-efi-extract` (see `scripts/fetch_grub_efi.sh`); nothing installed system-wide.
  - `scripts/fetch_ovmf.sh` has an analogous fallback (untested here since the host already has OVMF) pinned to `ovmf_2025.02-8+deb13u1_all.deb` from the same `deb.debian.org` pool.
- **Status (WP-199): UEFI boot now works, without a hybrid ISO.** The earlier hybrid-BIOS+UEFI-ISO approach (`scripts/mkrescue_hybrid.sh`, an unprivileged `unshare --map-root-user --mount` bind-mount of both GRUB platform module sets over `/usr/lib/grub`) did make `grub-mkrescue` emit a genuine hybrid ISO, but that ISO failed to boot at all under SeaBIOS -- root cause never found, and abandoned. `mkrescue_hybrid.sh` and the old `run-uefi`/`test-uefi` wiring are left in the tree, unused, as a record of that dead end.
  - `mtools` (`mformat`/`mcopy`, no root/loopback needed) was already installed on the reference host, so no dosfstools/mkfs.fat fallback was needed for the FAT32 ESP.

### How UEFI boot works
Instead of one ISO bootable by both firmwares, UEFI gets its own, completely separate boot medium:
1. **`build/BOOTX64.EFI`** is a single self-contained GRUB EFI executable built by `grub-mkstandalone -O x86_64-efi -d build/grubdir/x86_64-efi` (`scripts/mkstandalone_efi.sh`), using the x86_64-efi GRUB modules `scripts/fetch_grub_efi.sh` already fetches. `grub-mkstandalone` embeds every file given as a `SOURCE` argument into the binary's own memdisk (a `tar`, mounted internally by the `memdisk`+`tar` modules): `boot/grub-efi.cfg` (as `boot/grub/grub.cfg`, GRUB's normal config path), `build/monis.elf` and `build/initrd.tar`. So the whole kernel + initrd + boot config lives inside this one .EFI file -- nothing else needs to be readable from the ESP.
2. **`build/monis-efi.img`** (`scripts/mkespimg.py`) is a small raw disk: an MBR with one partition (type `0xEF`, EFI System Partition), formatted FAT32 via `mtools` directly at a byte offset in the image file (`mformat -i img@@offset`, no loopback mount), holding just `EFI/BOOT/BOOTX64.EFI` -- the fixed path UEFI firmware's removable-media boot searches for when there's no NVRAM boot entry yet.
3. `make run-uefi`/`make test-uefi` boot `build/monis-efi.img` (or the `-test` variant, whose embedded grub.cfg defaults to the self-test entry, same trick `$(TEST_ISO)` uses) in QEMU with OVMF: `-drive if=pflash,...,file=OVMF_CODE.fd,readonly=on` + `-drive if=pflash,...,file=<a VARS copy>` (OVMF needs a writable VARS store even for a stateless boot) + `-drive file=build/monis-efi.img,format=raw`. `-machine pc` is kept (not `q35`) so legacy PIC/PIT/PS-2 keep behaving exactly as under BIOS boot; OVMF supports UEFI on `pc` too.
4. `scripts/mkusbimg.py` (the same tool that adds the MonisFS data partition, `--efi build/BOOTX64.EFI`) now also appends a second MBR partition -- another FAT32 ESP holding `EFI/BOOT/BOOTX64.EFI` -- built with the identical `mformat`/`mcopy` byte-offset technique, entirely after and independent of the MonisFS data partition's own LBA range. `monis-usb.img` keeps its BIOS El Torito boot completely untouched, so the same stick boots both ways.
- **Kernel-side fix needed:** the multiboot2 header in `kernel/arch/boot.asm` hardcoded an *optional* framebuffer request tag of `1024x768x32`. GRUB's multiboot2 loader turned out to negotiate video resolution from **this OS-image tag**, not from `grub.cfg`'s `gfxpayload` variable (that variable is for the Linux boot protocol) -- so no amount of `set gfxpayload=...`/`gfxmode=...`/`terminal_output gfxterm` in `boot/grub-efi.cfg` changed the resulting framebuffer size; only changing the kernel's own header tag did. Changed the request to `1920x1080x32` (Tulpar's native panel, and OVMF/GOP's EDID-preferred mode under QEMU's `-device VGA,edid=on,xres=1920,yres=1080`); this is the actual resolution used both under UEFI and BIOS now (a plain multiboot2 tag change, `kernel/arch/boot.asm`, not `kernel/gui`). No other kernel changes were needed: PIC/PIT/PS-2/e1000/ACPI/mmap all worked first try under OVMF with `-machine pc`, and the existing `bootinfo.boot_efi` BDA-skip from the WP-197 groundwork was already correct.
- Known gap: `test-usb-uefi`'s first attempt used `-drive file=$(USB_IMG),format=raw,if=virtio`; OVMF's BDS didn't recognize the virtio-blk disk as bootable media (fell through to the EFI shell instead of finding the ESP) and there was no boot budget left in this pass to re-verify after switching to plain `format=raw` (the same `if=ide` config `monis-efi.img` boots successfully with) -- fixed in the Makefile but not re-run; SeaBIOS boot of `monis-usb.img` (with its ESP) was independently verified and passed.
