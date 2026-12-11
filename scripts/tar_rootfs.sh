#!/bin/bash
# tar_rootfs.sh OUT.tar ROOTFS_DIR
# Packs the staged initrd tree (WP-216: factored out of the Makefile so the full test initrd and
# the slimmed production initrd are produced by the same commands).
set -e
OUT="$1"
ROOT="$2"
T="tar --format=ustar --owner=0 --group=0 --numeric-owner --sort=name"
$T --mode=0644 --exclude=./bin --exclude=./linux/bin --exclude=./linux/usr/libexec --exclude=./linux/usr/bin -cf "$OUT" -C "$ROOT" .
$T --mode=0755 -rf "$OUT" -C "$ROOT" ./bin
$T --mode=0755 -rf "$OUT" -C "$ROOT" ./linux/bin ./linux/usr/libexec
chmod 755 "$ROOT/linux/usr/bin/firefox" 2>/dev/null || true
chmod 755 "$ROOT/linux/usr/bin/prism" 2>/dev/null || true
$T --mode=0755 -rf "$OUT" -C "$ROOT" ./linux/usr/bin
