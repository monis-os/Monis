#!/bin/bash
# mkrescue_hybrid.sh OUT.iso SRC_DIR GRUBDIR
#
# Builds a hybrid BIOS+UEFI bootable ISO with grub-mkrescue (WP-197).
#
# grub-mkrescue only auto-detects and builds BOTH the i386-pc (BIOS) and
# x86_64-efi (UEFI) platform images when it finds them BOTH as
# subdirectories of its single, compile-time-fixed pkglibdir (normally
# /usr/lib/grub); its own -d/--directory flag overrides that whole
# pkglibdir to one fixed directory, so it cannot be pointed at two
# separate directories for the two platforms.
#
# This host has i386-pc (from grub-pc-bin) but not x86_64-efi, and there is
# no sudo/apt available to install grub-efi-amd64-bin system-wide (see
# docs/design/tulpar.md). scripts/fetch_grub_efi.sh instead assembles both
# platform directories as symlinks under GRUBDIR (i386-pc taken from the
# host install, x86_64-efi downloaded+extracted locally). To make
# grub-mkrescue see GRUBDIR as if it *were* /usr/lib/grub, this script
# bind-mounts GRUBDIR over /usr/lib/grub inside a throwaway, unprivileged
# user+mount namespace (`unshare --map-root-user --mount`): no real root or
# sudo is used, nothing on the host filesystem changes, and the bind mount
# disappears with the namespace as soon as grub-mkrescue exits.
set -euo pipefail

OUT="$1"
SRC="$2"
GRUBDIR="$3"

if [ -d /usr/lib/grub/x86_64-efi ]; then
  # Already installed system-wide (e.g. a CI image with grub-efi-amd64-bin) --
  # no namespace trick needed.
  exec grub-mkrescue -o "$OUT" "$SRC"
fi

exec unshare --map-root-user --mount bash -c "
  set -e
  mount --bind '$GRUBDIR' /usr/lib/grub
  grub-mkrescue -o '$OUT' '$SRC'
"
