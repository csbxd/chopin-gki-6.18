#!/bin/bash
set -euo pipefail
cd "$(dirname "$0")/.."
dir=local/initrd
if [[ -z "${CC:-}" && "$(uname -m)" == aarch64 ]]; then CC=gcc; fi
mkdir -p "$dir"
for name in init kvm; do
  "${CC:-aarch64-linux-gnu-gcc}" -static -Os -s -Wall -Werror -march=armv8-a "test/$name.c" -o "$dir/$name"
  readelf -h "$dir/$name" | grep -q AArch64
done
files=(init kvm)
if [[ -n "${DS_BIN:-}" ]]; then
  file "$DS_BIN" | grep -Eq 'aarch64.*statically linked'
  install -m 700 "$DS_BIN" "$dir/droidspaces"
  files+=(droidspaces)
fi
cd "$dir"
touch -d @0 "${files[@]}"
printf '%s\n' "${files[@]}" | cpio -o -H newc -R 0:0 --reproducible |gzip -n >../probe.cpio.gz
