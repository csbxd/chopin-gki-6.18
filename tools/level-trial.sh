#!/usr/bin/env bash
# VMs here are disposable, memory-only and have no assigned host devices.
set -euo pipefail
umask 077
: "${ANDROID_SERIAL:?select chopin}"
dest=$1
phase=$2
[[ $phase == control || $phase == before || $phase == after || $phase == sustained ]]
mkdir -p "$dest"
dest=$(realpath "$dest")
log="$dest/level-$phase.log"
[[ ! -e "$log" ]]
phone() { timeout 18 adb -s "$ANDROID_SERIAL" shell -T "$@"; }
[[ $(phone getprop ro.product.device) == chopin && $(phone getenforce) == Enforcing ]]
[[ $(phone cat /sys/devices/system/cpu/online) == 0-7 ]]
if [[ $phase == control ]]; then
  [[ $(phone getprop ro.boot.slot_suffix) == _b && $(phone uname -r) == 4.14.* ]]
else
  grep -qx NEXT_B_VERIFIED "$dest/fallback.log"
  [[ $(phone getprop ro.boot.slot_suffix) == _a && $(phone uname -r) == 6.18.67-android17-6-* ]]
  [[ $(phone getprop init.svc.watchdogd) == running ]]
  if [[ $phase == sustained ]];then
    [[ $(phone cat /sys/firmware/chopin_session) == "active=1 stopping=0 "* ]]
    [[ $(phone 'cut -d. -f1 /proc/uptime') -gt 500 ]]
    cycles=0
  elif [[ $phase == before ]];then cycles=0;else cycles=3;fi
  [[ $(phone cat /sys/power/suspend_stats/success) == "$cycles" ]]
fi
cd "$(dirname "$0")/.."
tmp=$(mktemp -d)
d=$(phone 'mktemp -d /data/local/tmp/chopin-level.XXXXXXXX')
[[ $d =~ ^/data/local/tmp/chopin-level\.[a-zA-Z0-9]{8}$ ]]
cleanup(){
  phone "rm -f $d/direct $d/split;rmdir $d"
  rm -f "$tmp/direct" "$tmp/split"
  rmdir "$tmp"
}
trap cleanup EXIT
for variant in direct split;do
  defs=(-DKVM_IO_LEVEL -DKVM_LEVEL_AFFINITY)
  if [[ ${KVM_IO_READBACK_SYNC:-0} == 1 ]];then defs+=(-DKVM_IO_READBACK_SYNC);fi
  if [[ $variant == direct ]];then defs+=(-DKVM_IO_DIRECT_EOI);fi
  "${CC:-aarch64-linux-gnu-gcc}" -march=armv8-a -static -Os -Wall -Wextra -Werror -s \
    "${defs[@]}" test/kvm-io.c -o "$tmp/$variant"
  adb -s "$ANDROID_SERIAL" push "$tmp/$variant" "$d/$variant" >/dev/null
  hash=$(sha256sum "$tmp/$variant"|cut -d' ' -f1)
  [[ $(phone "sha256sum $d/$variant" |cut -d' ' -f1) == "$hash" ]]
  echo "$variant $hash" >>"$log"
done
phone "cd $d || exit 2;chmod 700 direct split;uname -r;getprop ro.boot.slot_suffix;getenforce
cat /proc/uptime;cat /sys/power/suspend_stats/success 2>/dev/null || echo unknown
for variant in direct split;do
  for mask in 1 2 4 8 10 20 40 80;do
    echo test \$variant \$mask
    taskset \$mask timeout -k 1 4 ./\$variant 2>&1
    echo rc=\$?
  done
done
cat /proc/uptime" >>"$log"
grep -c '^IRQFD_LEVEL_RESAMPLE_DEASSIGN_PASS$' "$log"
