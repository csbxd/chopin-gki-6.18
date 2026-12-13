#!/bin/bash
set -euo pipefail
cd "$(dirname "$0")/.."
if [[ -z "${CC:-}" && "$(uname -m)" == aarch64 ]]; then CC=gcc; fi
dir=local/vm
mkdir -p "$dir/ram"
cc=${CC:-aarch64-linux-gnu-gcc}
"$cc" -Os -static -s -Wall -Werror -march=armv8-a test/guest/init.c -o "$dir/ram/init"
"$cc" -Os -static -s -Wall -Werror -march=armv8-a test/guest/linux.c -o "$dir/linux"
(cd "$dir/ram"; touch -d @0 init; echo init | cpio -o -H newc -R 0:0 --reproducible | gzip -n > ../ram.gz)
dtc -I dts -O dtb -o "$dir/virt.dtb" test/guest/virt.dts
fdtput -t x "$dir/virt.dtb" /chosen linux,initrd-end "$(printf '%x' "$((0x4a000000 + $(stat -c%s "$dir/ram.gz")))")"
