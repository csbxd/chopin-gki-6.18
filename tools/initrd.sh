#!/bin/bash
set -euo pipefail
cd "$(dirname "$0")/.."
dir=local/initrd
if [[ -z "${CC:-}" && "$(uname -m)" == aarch64 ]]; then CC=gcc; fi
mkdir -p "$dir"
profile=()
if [[ ${ANDROID_CGROUPS:-0} == 1 ]]; then
  : "${DS_BIN:?}" "${ALPINE_TAR:?}"
  profile=(-DANDROID_CGROUPS)
fi
case "${SLEEP_TRIAL:-}" in
  '') ;;
  alarm) profile+=(-DSLEEP_TRIAL=1) ;;
  devices) profile+=(-DSLEEP_TRIAL=2) ;;
  freeze) profile+=(-DSLEEP_TRIAL=3) ;;
  usb-freeze) profile+=(-DSLEEP_TRIAL=4) ;;
  *) echo 'Unknown SLEEP_TRIAL' >&2; exit 2 ;;
esac
files=(init kvm kvm-io)
if [[ ${KVM_LEVEL_TEST:-0} == 1 ]]; then profile+=(-DKVM_IO_LEVEL); fi
if [[ ${KVM_PMU_TEST:-0} == 1 ]]; then files+=(kvm-pmu); fi
if [[ ${TOUCH_REPROBE:-0} == 1 && ${SLEEP_TRIAL:-} == usb-freeze ]]; then
  profile+=(-DTOUCH_REPROBE)
fi
if [[ ${SCAN_DWELL:-0} == 1 && ${SLEEP_TRIAL:-} == usb-freeze ]]; then profile+=(-DSCAN_DWELL); fi
if [[ ${SCAN_COPY_LOAD:-0} == 1 && ${SCAN_DWELL:-0} == 1 && ${SLEEP_TRIAL:-} == usb-freeze ]]; then profile+=(-DSCAN_COPY_LOAD); fi
for name in "${files[@]}"; do
  "${CC:-aarch64-linux-gnu-gcc}" -static -Os -s -Wall -Werror "${profile[@]}" -march=armv8-a "test/$name.c" -o "$dir/$name"
  readelf -h "$dir/$name" | grep -q AArch64
done
if [[ -n "${DS_BIN:-}" ]]; then
  file "$DS_BIN" | grep -Eq 'aarch64.*statically linked'
  install -m 700 "$DS_BIN" "$dir/droidspaces"
  files+=(droidspaces)
fi
if [[ -n "${ALPINE_TAR:-}" ]]; then
  : "${DS_BIN:?set DS_BIN to a static aarch64 DroidSpaces binary}"
  root=$dir/alpine
  mkdir -p "$root"/{bin,sbin,lib,dev,etc,proc,sys,run,tmp,root,usr/bin,var/lib}
  tar -xzf "$ALPINE_TAR" -C "$root" ./bin/busybox ./etc/passwd ./etc/group \
    ./etc/alpine-release ./lib/ld-musl-aarch64.so.1 ./lib/libc.musl-aarch64.so.1
  ln -sfn busybox "$root/bin/sh"
  ln -sfn ../bin/busybox "$root/sbin/init"
  ln -sfn busybox "$root/bin/sleep"
  printf '::respawn:/bin/sleep 3600\n' >"$root/etc/inittab"
  printf 'NAME=Alpine\nID=alpine\n' >"$root/etc/os-release"
  chmod 1777 "$root/tmp"
  mapfile -t alpine < <(cd "$dir"; find alpine -print | LC_ALL=C sort)
  files+=("${alpine[@]}")
fi
if [[ -n "${KSUD_BIN:-}" ]]; then
  : "${RECOVERY_ABI:?provide extracted recovery system directory in RECOVERY_ABI/system}"
  install -m 700 "$KSUD_BIN" "$dir/ksud"
  mkdir -p "$dir/system/bin" "$dir/system/lib64"
  files+=(ksud system system/bin system/lib64)
  for i in system/bin/linker64 system/lib64/{libc,libdl,libm,liblog,libc++}.so; do
    cp "$RECOVERY_ABI/$i" "$dir/$i"; files+=("$i")
  done
fi
if [[ -n "${GUEST_IMAGE:-}" ]]; then
  GUEST_OUT=local/vm tools/guest-ram.sh
  mkdir -p "$dir/vm"
  cp local/vm/{linux,ram.gz,virt.dtb} "$dir/vm/"
  cp "$GUEST_IMAGE" "$dir/vm/Image"
  files+=(vm vm/linux vm/ram.gz vm/virt.dtb vm/Image)
fi
cd "$dir"
touch -h -d @0 "${files[@]}"
printf '%s\n' "${files[@]}" | cpio -o -H newc -R 0:0 --reproducible |gzip -n >../probe.cpio.gz
