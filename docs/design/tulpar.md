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
