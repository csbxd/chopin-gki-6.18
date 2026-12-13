#!/bin/bash
# Use only a freshly formatted throwaway regular image. No disk passthrough.
set -euo pipefail
kernel=$(realpath -e "${1:?uncompressed Image}")
fs=$(realpath -e "${2:?fresh F2FS regular test file}")
log=$(realpath -m "${3:?private log}")
[[ -f $fs && $(stat -c%s "$fs") -le 268435456 ]] || exit 2
cd "$(dirname "$0")/.."
tmp=$(mktemp -d)
trap 'rm -rf "$tmp"' EXIT
mkdir -p "$tmp"/root/{proc,sys,dev,scratch}
ln -s "$fs" "$tmp/root/loop.img"
if [[ -z ${CC:-} && $(uname -m) == aarch64 ]]; then CC=gcc; fi
"${CC:-aarch64-linux-gnu-gcc}" -static -Os -s -Wall -Werror test/f2fs-shutdown.c -o "$tmp/root/init"
(cd "$tmp/root"; printf '%s\n' proc sys dev scratch init loop.img | cpio --quiet -oL -H newc -R 0:0 | gzip -1n >../rd.gz)
timeout 80 qemu-system-aarch64 -M virt,gic-version=3,virtualization=on -accel tcg \
 -cpu cortex-a76 -smp 1 -m 1536 -nodefaults -display none -serial stdio -no-reboot \
 -kernel "$kernel" -initrd "$tmp/rd.gz" -append 'console=ttyAMA0 panic=2' >"$log" 2>&1
grep -E 'F2FS_(AT_RETURN|AFTER_WAIT|FULLSYNC_)' "$log"
grep -q F2FS_FULLSYNC_PASS "$log"
