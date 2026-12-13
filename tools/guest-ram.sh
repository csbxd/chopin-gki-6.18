#!/bin/bash
set -euo pipefail
cd "$(dirname "$0")/.."
if [[ -z "${CC:-}" && "$(uname -m)" == aarch64 ]]; then CC=gcc; fi
cpus=${GUEST_VCPUS:-1}
[[ "$cpus" =~ ^[1-8]$ ]] || { echo 'GUEST_VCPUS must be 1 through 8' >&2; exit 2; }
dir=${GUEST_OUT:-local/vm}
mkdir -p "$dir/ram"
cc=${CC:-aarch64-linux-gnu-gcc}
"$cc" -DVCPUS="$cpus" -Os -static -s -Wall -Werror -march=armv8-a test/guest/init.c -o "$dir/ram/init"
"$cc" -DVCPUS="$cpus" -Os -static -s -Wall -Werror -march=armv8-a -pthread test/guest/linux.c -o "$dir/linux"
(cd "$dir/ram"; touch -d @0 init; echo init | cpio -o -H newc -R 0:0 --reproducible | gzip -n > ../ram.gz)
dtc -I dts -O dtb -o "$dir/virt.dtb" test/guest/virt.dts
fdtput -t x "$dir/virt.dtb" /chosen linux,initrd-end "$(printf '%x' "$((0x4a000000 + $(stat -c%s "$dir/ram.gz")))")"

for ((id=1; id<cpus; id++)); do
  node=/cpus/cpu@$id
  fdtput -c "$dir/virt.dtb" "$node"
  fdtput -t s "$dir/virt.dtb" "$node" device_type cpu
  fdtput -t s "$dir/virt.dtb" "$node" compatible arm,arm-v8
  fdtput -t s "$dir/virt.dtb" "$node" enable-method psci
  fdtput -t x "$dir/virt.dtb" "$node" reg "$id"
done
# Each GICv3 redistributor occupies one 128 KiB pair of frames.
fdtput -t x "$dir/virt.dtb" /interrupt-controller@8000000 reg 0 8000000 0 10000 0 80a0000 0 "$(printf '%x' "$((cpus * 0x20000))")"
