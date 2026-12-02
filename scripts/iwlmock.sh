#!/bin/bash
# Build and run the Intel Wi-Fi driver against the software NIC model (scripts/iwlmock.c) under
# ASan/UBSan, in every failure mode too. Needs the firmware from scripts/fetch-iwlwifi-fw.sh.
# Run from the repository root:  bash scripts/iwlmock.sh
set -e
cd "$(dirname "$0")/.."
mkdir -p build
gcc -g -O1 -fsanitize=address,undefined -fno-sanitize-recover=undefined -Wall -Wextra -Wno-unused-parameter \
    -DIWL_MOCK -Iscripts/iwlmock -Iinclude -Ikernel/net/iwlwifi \
    scripts/iwlmock.c kernel/net/iwlwifi/iwl.c kernel/net/iwlwifi/iwl_fw.c -o build/iwlmock
rc=0
for m in ok noalive deadhw nofw noinit badalive hwerr badid; do
    echo "=================== mode $m"
    if [ "$m" = ok ] || [ -z "${QUIET:-}" ]; then
        ./build/iwlmock "$m" third_party/iwlwifi-fw > "build/iwlmock-$m.log" 2>&1 || rc=1
    fi
    tail -3 "build/iwlmock-$m.log"
done
exit $rc
