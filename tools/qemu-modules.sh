#!/usr/bin/env bash
# Test common kernel features and module insertion, not hardware binding.
set -euo pipefail
umask 077
dist=$(realpath -e "$1")
ram=$(realpath -e "$2")
dest=$(realpath -m "$3")
tools=$(cd "$(dirname "$0")" && pwd)
mkdir "$dest"
cd "$dest"
mkdir -p dev proc sys
gzip -dc "$ram" | cpio -id --quiet --no-absolute-filenames 'lib/modules' 'lib/modules/*'
cp "$dist/dummy_hcd.ko" .
cc=${CC:-aarch64-linux-gnu-gcc}
if [[ -z ${CC:-} && $(uname -m) == aarch64 ]]; then cc=gcc; fi
compile() {
    "$cc" -std=gnu11 -Wall -Wextra -Werror -static -Os -s -march=armv8-a "$tools/../test/$1.c" -o "$2" -lrt
}
compile ipc-scope ipc-scope
compile gki-init init
files=(init ipc-scope dev proc sys lib dummy_hcd.ko)
if [[ ${4:-} == --storage-only ]]; then
    touch storage-only
    files+=(storage-only)
fi
find "${files[@]}" -print0 |
    cpio --null -o --quiet --format=newc --owner=0:0 |gzip -n >test.cpio.gz
timeout 90 qemu-system-aarch64 -M virt,gic-version=3,virtualization=on -accel tcg \
    -cpu cortex-a76 -smp 4 -m 1024 -nodefaults -display none -serial stdio -no-reboot \
    -kernel "$dist/Image" -initrd test.cpio.gz \
    -append 'console=ttyAMA0 panic=3 loglevel=7 kvm-arm.mode=nvhe' >boot.log 2>&1
grep -E 'MODULE_OK|IPC_PASS|ZRAM_PASS|GKI_TEST_' boot.log
grep -q 'GKI_TEST_PASSED' boot.log
grep -q 'ZRAM_PASS written=4194304' boot.log
if [[ -f storage-only ]]; then
    [[ $(grep -c MODULE_OK boot.log) -eq 2 ]]
else
    grep -q 'IPC_PASS rounds=32 segments=224 forced=1 sem_undo=1 msg=1 posix_mq=1' boot.log
    [[ $(grep -c MODULE_OK boot.log) -eq 10 ]]
fi
if grep -Ei 'BUG: |warning: CPU:|kernel panic|signature verification failed|module verification failed|UBSAN:|GKI_TEST_FAILED' boot.log; then exit 1; fi
