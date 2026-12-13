#!/bin/bash
set -euo pipefail
dest=$(realpath -m "${1:?output directory}")
cd "$(dirname "$0")/.."
mkdir -p "$dest/ram"
if [[ -z ${CC:-} && $(uname -m) == aarch64 ]]; then CC=gcc; fi
"${CC:-aarch64-linux-gnu-gcc}" -march=armv8-a -static -Os -Wall -Wextra -Werror -s test/vsock.c -o "$dest/vsock"
for variant in io-check dsb; do
  defines=()
  if [[ $variant == dsb ]]; then defines=(-DKVM_IO_BARRIER_ONLY); fi
  "${CC:-aarch64-linux-gnu-gcc}" -march=armv8-a -static -Os -Wall -Wextra -Werror -s "${defines[@]}" test/kvm-io.c -o "$dest/$variant"
done
cp "$dest/vsock" "$dest/ram/init"
(cd "$dest/ram"; touch -d @0 init; echo init | cpio --quiet -o -H newc -R 0:0 --reproducible | gzip -n >../ram.gz)
if [[ -s $dest/Image ]]; then
  (cd "$dest"; sha256sum Image ram.gz vsock io-check dsb >sums)
fi
