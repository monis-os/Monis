#!/bin/bash
# fetch_grub_efi.sh OUTDIR CACHEDIR
#
# Populates OUTDIR with i386-pc/ and x86_64-efi/ symlinks so that
# `grub-mkrescue -d OUTDIR ...` can build a hybrid BIOS+UEFI image
# (WP-197). Only grub-pc-bin (i386-pc) is assumed to be installed already;
# if grub-efi-amd64-bin (x86_64-efi) is missing and there is no sudo/apt
# available in this environment, the matching official Debian package is
# downloaded directly from deb.debian.org and extracted locally with
# `dpkg-deb -x` -- nothing is installed system-wide.
set -euo pipefail

OUT="$1"
CACHE="$2"
mkdir -p "$OUT" "$CACHE"

if [ -d /usr/lib/grub/i386-pc ]; then
  ln -sfn /usr/lib/grub/i386-pc "$OUT/i386-pc"
else
  echo "fetch_grub_efi.sh: /usr/lib/grub/i386-pc not found (install grub-pc-bin)" >&2
  exit 1
fi

if [ -d /usr/lib/grub/x86_64-efi ]; then
  ln -sfn /usr/lib/grub/x86_64-efi "$OUT/x86_64-efi"
  exit 0
fi

# Pinned to the grub-pc-bin version installed on the reference WSL/Debian
# host (2.12-9+deb13u2 / trixie) so the BIOS and EFI GRUB module sets match.
PKG_VER="2.12-9+deb13u2"
DEB="$CACHE/grub-efi-amd64-bin_${PKG_VER}_amd64.deb"
URL="http://deb.debian.org/debian/pool/main/g/grub2/grub-efi-amd64-bin_${PKG_VER}_amd64.deb"
SHA256="d486d62c83aa197f83c1dd0560ffd96d91c896f4d58485164eb7e1623e7bfde2"

if [ ! -f "$DEB" ]; then
  echo "  FETCH   $URL"
  curl -fsSL -o "$DEB" "$URL"
fi
echo "$SHA256  $DEB" | sha256sum -c -

rm -rf "$CACHE/grub-efi-extract"
dpkg-deb -x "$DEB" "$CACHE/grub-efi-extract"
ln -sfn "$(cd "$CACHE/grub-efi-extract/usr/lib/grub/x86_64-efi" && pwd)" "$OUT/x86_64-efi"
