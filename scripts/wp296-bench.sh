#!/bin/bash
# WP-296: TCP receive throughput in QEMU (user networking) against a local HTTP server.
# usage: scripts/wp296-bench.sh CONNS BYTES [DELAY_US] [NETLOSS_N]
#   DELAY_US  filter-buffer interval (adds up to that much one-way delay), 0 = none
#   NETLOSS_N kernel cmdline netloss=N (drop every Nth received TCP data segment), 0 = none
cd "$(dirname "$0")/.." || exit 1
CONNS=${1:-1}; BYTES=${2:-16777216}; DELAY=${3:-0}; LOSS=${4:-0}
PORT=$((18000 + RANDOM % 1000))
D=/tmp/wp296srv; mkdir -p $D
[ -f $D/big ] || head -c 67108864 /dev/urandom > $D/big
(cd $D && exec python3 -m http.server $PORT --bind 127.0.0.1 >/dev/null 2>&1) &
SRV=$!
CMD="nettp=$PORT:$CONNS:$BYTES"
[ "$LOSS" != 0 ] && CMD="$CMD netloss=$LOSS"
rm -f build/monis-test.iso
make TEST_CMDLINE="$CMD" build/monis-test.iso >/dev/null 2>&1 || { echo build failed; kill $SRV; exit 1; }
NIC="-nic user,model=e1000"
if [ "$DELAY" != 0 ]; then
    NIC="-netdev user,id=n0 -device e1000,netdev=n0 -object filter-buffer,id=fb0,netdev=n0,interval=$DELAY"
fi
rm -f build/wp296.log
timeout ${WP296_TIMEOUT:-300} qemu-system-x86_64 -m 512M -machine pc -vga std -no-reboot $NIC -smp 4 \
    -cdrom build/monis-test.iso -display none -serial file:build/wp296.log
kill $SRV 2>/dev/null
sed 's/\x1b\[[0-9;?]*[A-Za-z]//g' build/wp296.log | grep NETTP
