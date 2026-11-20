#!/bin/bash
# mkstandalone_efi.sh OUT.EFI GRUB_CFG KERNEL_ELF INITRD_TAR GRUBDIR
#
# WP-199: builds a single self-contained UEFI bootloader with
# grub-mkstandalone -O x86_64-efi. The kernel, initrd and GRUB config are
# all embedded inside OUT.EFI's own memdisk (at /boot/monis.elf,
# /boot/initrd.tar and /boot/grub/grub.cfg respectively), so the EFI
# System Partition that ships this file needs to hold nothing else --
# see scripts/mkespimg.py. This replaces the earlier hybrid-BIOS+UEFI-ISO
# approach (scripts/mkrescue_hybrid.sh), which is not used here: that
# hybrid ISO failed to boot at all under SeaBIOS (see docs/design/tulpar.md).
set -euo pipefail

OUT="$1"
CFG="$2"
KERNEL="$3"
INITRD="$4"
GRUBDIR="$5"
PAYLOAD="${6:-}"
EXTRA=()
[ -n "$PAYLOAD" ] && EXTRA=("boot/payload.img=$PAYLOAD")

STRIPPED_KERNEL="$(mktemp "${OUT}.kernel.XXXXXX")"
trap 'rm -f "$STRIPPED_KERNEL"' EXIT
objcopy --strip-debug "$KERNEL" "$STRIPPED_KERNEL"

grub-mkstandalone \
  -O x86_64-efi \
  -d "$GRUBDIR/x86_64-efi" \
  --modules="part_gpt part_msdos fat multiboot2 efi_gop efi_uga all_video video video_fb gfxterm memdisk tar keystatus normal terminal configfile" \
  -o "$OUT" \
  "boot/grub/grub.cfg=$CFG" \
  "boot/monis.elf=$STRIPPED_KERNEL" \
  "boot/initrd.tar=$INITRD" "${EXTRA[@]}"
