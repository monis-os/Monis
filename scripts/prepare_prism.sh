#!/bin/sh
# Recreates third_party/prismlauncher/tree from the official Prism Launcher 12.0.0
# portable Linux (Qt6) release. The tree is not kept in git (it is about 140 MB).
#
#   sh scripts/prepare_prism.sh
#
# Steps: download, check the sha256, extract, drop portable.txt, and delete
# Prism's updater. Prism only enables its updater when the updater binary
# exists, and images are updated by reflashing, so without it the launcher
# has no update check, no update popups and no Update button.
set -eu

ROOT="$(cd "$(dirname "$0")/.." && pwd)"
DST="$ROOT/third_party/prismlauncher"
VER=12.0.0
FILE="PrismLauncher-Linux-Qt6-Portable-$VER.tar.gz"
URL="https://github.com/PrismLauncher/PrismLauncher/releases/download/$VER/$FILE"
SHA256=2a3e849fa41c1b19721c13d8b9a4058eb883ba75bcd8986982811fbb5b4390bb

mkdir -p "$DST/dl"
if [ ! -f "$DST/dl/$FILE" ]; then
    curl -fL -o "$DST/dl/$FILE" "$URL"
fi
echo "$SHA256  $DST/dl/$FILE" | sha256sum -c -

rm -rf "$DST/tree"
mkdir -p "$DST/tree"
tar -xzf "$DST/dl/$FILE" -C "$DST/tree"
rm -f "$DST/tree/portable.txt"

rm -f "$DST/tree/bin/prismlauncher_updater" "$DST/tree/shared/bin/prismlauncher_updater"

# tar keeps old mtimes; make sure make notices the payload changed
touch "$DST/tree/PrismLauncher"
echo "Prism $VER tree ready in $DST/tree"
