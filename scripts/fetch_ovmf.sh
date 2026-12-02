#!/bin/bash
# fetch_ovmf.sh OUTDIR CACHEDIR
#
# Ensures OUTDIR/OVMF_CODE.fd and OUTDIR/OVMF_VARS.fd exist for `make
# run-uefi` / `make test-uefi` (WP-197). Prefers the host's installed OVMF
# package (/usr/share/OVMF or /usr/share/ovmf); if neither is present and
# there is no sudo/apt, downloads the official Debian ovmf .deb from
# deb.debian.org and extracts it locally with dpkg-deb -x.
set -euo pipefail

OUT="$1"
CACHE="$2"
mkdir -p "$OUT" "$CACHE"

find_host_ovmf() {
  for d in /usr/share/OVMF /usr/share/ovmf; do
    if [ -f "$d/OVMF_CODE_4M.fd" ] && [ -f "$d/OVMF_VARS_4M.fd" ]; then
      echo "$d/OVMF_CODE_4M.fd" "$d/OVMF_VARS_4M.fd"
      return 0
    fi
    if [ -f "$d/OVMF_CODE.fd" ] && [ -f "$d/OVMF_VARS.fd" ]; then
      echo "$d/OVMF_CODE.fd" "$d/OVMF_VARS.fd"
      return 0
    fi
  done
  return 1
}

if HOST_FILES="$(find_host_ovmf)"; then
  set -- $HOST_FILES
  ln -sfn "$1" "$OUT/OVMF_CODE.fd"
  ln -sfn "$2" "$OUT/OVMF_VARS.fd"
  exit 0
fi

PKG_VER="2025.02-8+deb13u1"
DEB="$CACHE/ovmf_${PKG_VER}_all.deb"
URL="http://deb.debian.org/debian/pool/main/e/edk2/ovmf_${PKG_VER}_all.deb"

if [ ! -f "$DEB" ]; then
  echo "  FETCH   $URL"
  curl -fsSL -o "$DEB" "$URL"
fi
rm -rf "$CACHE/ovmf-extract"
dpkg-deb -x "$DEB" "$CACHE/ovmf-extract"
CODE="$(find "$CACHE/ovmf-extract" -name 'OVMF_CODE_4M.fd' | head -1)"
VARS="$(find "$CACHE/ovmf-extract" -name 'OVMF_VARS_4M.fd' | head -1)"
ln -sfn "$CODE" "$OUT/OVMF_CODE.fd"
ln -sfn "$VARS" "$OUT/OVMF_VARS.fd"
