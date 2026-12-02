#!/bin/bash
# fetch-intel-bt-fw.sh: download Intel AX201/AX200 Bluetooth firmware (.sfi + .ddc)
# from kernel.org's linux-firmware repository into third_party/iwlwifi-fw/intel/.
set -euo pipefail

HERE=$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)
ROOT=$(cd "$HERE/.." && pwd)
OUT="$ROOT/third_party/iwlwifi-fw/intel"
mkdir -p "$OUT"

BASE="https://git.kernel.org/pub/scm/linux/kernel/git/firmware/linux-firmware.git/plain/intel"
FILES=(
    ibt-19-0-4.sfi
    ibt-19-0-4.ddc
    ibt-19-16-4.sfi
    ibt-19-16-4.ddc
    ibt-19-32-4.sfi
    ibt-19-32-4.ddc
    ibt-20-1-3.sfi
    ibt-20-1-3.ddc
)

for f in "${FILES[@]}"; do
    if [ -s "$OUT/$f" ] && [ -z "${FORCE:-}" ]; then
        echo "cached $f ($(stat -c%s "$OUT/$f") bytes)"
        continue
    fi
    if curl -fsSL "$BASE/$f" -o "$OUT/$f"; then
        echo "fetched $f ($(stat -c%s "$OUT/$f") bytes)"
    else
        rm -f "$OUT/$f"
        echo "warn: failed to fetch $f" >&2
    fi
done
