#!/bin/bash
# fetch-iwlwifi-fw.sh: download Debian's firmware-iwlwifi package from deb.debian.org (the
# non-free-firmware component), verify its sha256 against the Debian Packages index, and extract
# ONLY the Intel AX200/AX201 ("Qu"/"QuZ" family) firmware candidates into third_party/iwlwifi-fw/.
# Also fetches Intel's licence text (LICENCE.iwlwifi_firmware) from kernel.org's linux-firmware
# repository, falling back to the licence text inside Debian's copyright file.
#
#   scripts/fetch-iwlwifi-fw.sh            (run from anywhere; needs curl, xz, sha256sum, dpkg-deb or ar+tar)
#
# The result is not committed (see .gitignore); third_party/iwlwifi-fw/MANIFEST.sha256 is.
# The Makefile copies third_party/iwlwifi-fw/ into the initrd as /lib/firmware/ when present.
set -euo pipefail

SUITE=${SUITE:-trixie}
COMPONENT=non-free-firmware
MIRROR=https://deb.debian.org/debian
API=${IWL_API:-77}
# Linux 6.12 (cfg/22000.c): 06F0:0074 is "QuZ" silicon -> QuZ-a0-hr-b0; Qu C0/B0 steppings use Qu-c0/Qu-b0.
# WP-295: this list must equal qu_fw_names[] in kernel/net/iwlwifi/iwl.c, i.e. every file name stage A can request:
# the three Qu silicon steppings (QuZ-a0, Qu-c0, Qu-b0) with the Hr radio (AX201) and the Jf radio (9560 on a
# Qu CNVi). The jf files are optional (a Debian release may not carry them: the script only warns).
# Names the driver does NOT request yet because stage A leaves those families alone (iwl_ids.h FAM_CC/FAM_9000/
# FAM_AX210/FAM_BZ): AX200 iwlwifi-cc-a0-77; 9260/9560 iwlwifi-9260-th-b0-jf-b0-46 and iwlwifi-9000-pu-b0-jf-b0-46;
# AX210/AX211 iwlwifi-{ty-a0-gf-a0,so-a0-gf-a0,so-a0-hr-b0,ma-a0-gf-a0,ma-b0-gf-a0,ma-a0-hr-b0,ma-b0-hr-b0}-89
# plus the .pnvm files (Linux pcie/drv.c, cfg/*.c, mainline October 2026). Add them with the family support.
WANT=(
    "iwlwifi-QuZ-a0-hr-b0-$API.ucode"
    "iwlwifi-Qu-c0-hr-b0-$API.ucode"
    "iwlwifi-Qu-b0-hr-b0-$API.ucode"
    "iwlwifi-QuZ-a0-jf-b0-$API.ucode"
    "iwlwifi-Qu-c0-jf-b0-$API.ucode"
    "iwlwifi-Qu-b0-jf-b0-$API.ucode"
    "iwlwifi-cc-a0-$API.ucode"
    "iwlwifi-9260-th-b0-jf-b0-46.ucode"
    "iwlwifi-9000-pu-b0-jf-b0-46.ucode"
)
# the first three are required for the "already present" shortcut; the jf files are best effort
REQUIRED=3

HERE=$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)
ROOT=$(cd "$HERE/.." && pwd)
OUT=$ROOT/third_party/iwlwifi-fw
WORK=$(mktemp -d)
trap 'rm -rf "$WORK"' EXIT
mkdir -p "$OUT"

if [ -z "${FORCE:-}" ]; then
    missing=0
    for f in "${WANT[@]:0:$REQUIRED}"; do [ -s "$OUT/$f" ] || missing=1; done
    [ -s "$OUT/LICENCE.iwlwifi_firmware" ] || missing=1
    if [ $missing = 0 ]; then echo "iwlwifi firmware already present in $OUT (FORCE=1 to refetch)"; exit 0; fi
fi

echo "fetching the Packages index ($SUITE/$COMPONENT)"
curl -fsSL "$MIRROR/dists/$SUITE/$COMPONENT/binary-amd64/Packages.xz" | xz -dc > "$WORK/Packages"
# one stanza: Package: firmware-iwlwifi ... Filename / SHA256
read -r FILENAME SHA < <(awk -v RS= -v pkg="firmware-iwlwifi" '
    $0 ~ "(^|\n)Package: " pkg "(\n|$)" {
        n = split($0, l, "\n"); f = ""; s = ""
        for (i = 1; i <= n; i++) {
            if (l[i] ~ /^Filename: /) f = substr(l[i], 11)
            if (l[i] ~ /^SHA256: /)   s = substr(l[i], 9)
        }
        print f, s; exit
    }' "$WORK/Packages")
[ -n "$FILENAME" ] && [ -n "$SHA" ] || { echo "firmware-iwlwifi not found in the index" >&2; exit 1; }
echo "package: $FILENAME"
echo "index sha256: $SHA"

curl -fsSL "$MIRROR/$FILENAME" -o "$WORK/pkg.deb"
GOT=$(sha256sum "$WORK/pkg.deb" | awk '{print $1}')
if [ "$GOT" != "$SHA" ]; then
    echo "SHA256 MISMATCH: index $SHA, downloaded $GOT" >&2
    exit 1
fi
echo "sha256 verified"

mkdir -p "$WORK/x"
if command -v dpkg-deb >/dev/null; then
    dpkg-deb -x "$WORK/pkg.deb" "$WORK/x"
else
    (cd "$WORK" && ar x pkg.deb && tar -xf data.tar.* -C x)
fi

FWDIR=$WORK/x/usr/lib/firmware
[ -d "$FWDIR" ] || FWDIR=$WORK/x/lib/firmware
for f in "${WANT[@]}"; do
    if [ -s "$FWDIR/$f" ]; then
        cp "$FWDIR/$f" "$OUT/$f"
        echo "extracted $f"
    else
        echo "warning: $f is not in this package version" >&2
    fi
done

if curl -fsSL "https://git.kernel.org/pub/scm/linux/kernel/git/firmware/linux-firmware.git/plain/LICENCE.iwlwifi_firmware?h=main" \
        -o "$OUT/LICENCE.iwlwifi_firmware" && [ -s "$OUT/LICENCE.iwlwifi_firmware" ]; then
    echo "licence: LICENCE.iwlwifi_firmware from kernel.org"
else
    echo "licence: not at kernel.org, using the Intel licence paragraphs of Debian's copyright file"
    awk -v RS= -v ORS="\n\n" '
        /^Files: intel\/ibt-\* iwlwifi-\*/ { print }
        /^License: binary-redist-Intel\n All rights reserved/ { print }' \
        "$WORK/x/usr/share/doc/firmware-iwlwifi/copyright" > "$OUT/LICENCE.iwlwifi_firmware"
    [ -s "$OUT/LICENCE.iwlwifi_firmware" ] || cp "$WORK/x/usr/share/doc/firmware-iwlwifi/copyright" "$OUT/LICENCE.iwlwifi_firmware"
fi

{
    echo "# source: $MIRROR/$FILENAME"
    echo "# package sha256 (from the Debian $SUITE/$COMPONENT Packages index): $SHA"
    (cd "$OUT" && sha256sum iwlwifi-*.ucode LICENCE.iwlwifi_firmware)
} > "$OUT/MANIFEST.sha256"
echo "wrote $OUT/MANIFEST.sha256"
cat "$OUT/MANIFEST.sha256"
