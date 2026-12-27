#!/bin/bash
# Build the recovery-only policy with the same tools and policy version as PixelOS.
# Arguments: Android product recovery_sepolicy.cil, original ramdisk sepolicy, output.
set -euo pipefail
if [ "$#" -ne 3 ]; then
    echo "usage: $0 RECOVERY_CIL ORIGINAL_POLICY OUTPUT" >&2
    exit 2
fi
dir=$(cd "$(dirname "$0")" && pwd)
tmp=$(mktemp -d)
trap 'rm -rf "$tmp"' EXIT
original='(fsuse trans devtmpfs (u object_r device ((s0) (s0))))'
test "$(grep -Fxc "$original" "$1")" = 1
secilc -m -M true -G -c 30 "$1" -o "$tmp/base" -f /dev/null
cmp "$tmp/base" "$2"
grep -vFx "$original" "$1" >"$tmp/remaining.cil"
# VolumeManager writes "add" to the uevent attribute of each virtual disk.
# Label only those attributes with the existing block-uevent access policy.
for prefix in loop dm-; do
    for index in {0..31}; do
        printf '(genfscon sysfs /devices/virtual/block/%s%s/uevent (u object_r sysfs_devices_block ((s0) (s0))))\n' "$prefix" "$index"
    done
done >>"$tmp/remaining.cil"
secilc -m -M true -G -c 30 "$tmp/remaining.cil" "$dir/chopin-recovery.cil" -o "$tmp/new" -f /dev/null
sepolicy-analyze "$tmp/new" permissive >"$tmp/permissive"
test ! -s "$tmp/permissive"
install -m 0644 "$tmp/new" "$3"
