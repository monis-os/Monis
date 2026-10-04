#!/bin/bash
# Stages NotoSansCJK-Regular.ttc (from Debian's fonts-noto-cjk) into third_party/cjk-font/ (git-ignored);
# `make` packs it at /linux/usr/share/fonts/opentype/noto/ when present.
set -e
cd "$(dirname "$0")"
mkdir -p cjk-font && cd cjk-font
B=https://deb.debian.org/debian/pool/main/f/fonts-noto-cjk
F=$(curl -s $B/ | grep -o 'fonts-noto-cjk_[^"]*_all\.deb' | sort -u | tail -1)
curl -s -o pkg.deb $B/$F
ar x pkg.deb data.tar.xz
tar xf data.tar.xz ./usr/share/fonts/opentype/noto/NotoSansCJK-Regular.ttc
mv usr/share/fonts/opentype/noto/NotoSansCJK-Regular.ttc .
rm -rf usr pkg.deb data.tar.xz
