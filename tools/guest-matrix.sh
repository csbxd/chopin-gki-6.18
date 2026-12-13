#!/bin/bash
# Exercise all supported guest sizes on the same host image.
set -euo pipefail
kernel=$(realpath -e "${1:?chopin Image}")
dest=$(realpath -m "${2:?local output directory}")
cd "$(dirname "$0")/.."
: "${GUEST_IMAGE:?}" "${DS_BIN:?}" "${ALPINE_TAR:?}" "${KSUD_BIN:?}" "${RECOVERY_ABI:?}"
mkdir -p "$dest"
export REQUIRE_ALPINE=1 REQUIRE_KSU=1 REQUIRE_DS=1 REQUIRE_GUEST=1 REQUIRE_IO=1
for n in 1 2 3 4 5 6 7 8; do
    export GUEST_VCPUS=$n
    tools/initrd.sh
    for mode in nvhe protected; do
        file="$dest/guest-$n-$mode"
        LOG="$file.log" MODE="$mode" tools/qemu.sh "$kernel" >"$file-report.log"
        grep 'GUEST_CPU_TIMER_MASK=' "$file-report.log"
    done
done
python3 tools/guest-matrix.py "$kernel" "$dest"
