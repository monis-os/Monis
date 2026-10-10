#!/bin/bash
# WP-290: fetch the Turkish Firefox language pack for the exact Firefox version in third_party/firefox-esr
# from the official ftp.mozilla.org, verify its SHA-512 against the release's SHA512SUMS, and place it where
# the Makefile picks it up (shipped in the payload; the launcher enables Turkish when the system language is Turkish).
set -e
cd "$(dirname "$0")/.."
VER=$(sed -n 's/^Version=//p' third_party/firefox-esr/application.ini)
BASE=https://ftp.mozilla.org/pub/firefox/releases/${VER}esr
OUT=third_party/firefox-langpack
mkdir -p $OUT
curl -fsSL -o $OUT/SHA512SUMS $BASE/SHA512SUMS
curl -fsSL -o $OUT/tr.xpi $BASE/linux-x86_64/xpi/tr.xpi
want=$(grep " linux-x86_64/xpi/tr.xpi\$" $OUT/SHA512SUMS | cut -d' ' -f1)
got=$(sha512sum $OUT/tr.xpi | cut -d' ' -f1)
[ -n "$want" ] && [ "$want" = "$got" ] || { echo "checksum mismatch"; rm -f $OUT/tr.xpi; exit 1; }
mv $OUT/tr.xpi "$OUT/langpack-tr@firefox.mozilla.org.xpi"
echo "ok: $VER tr langpack, sha512 $got"
