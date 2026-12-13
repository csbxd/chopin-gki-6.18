#!/usr/bin/env bash
# One-second observations during Android startup, before launching the app guests.
set -euo pipefail
: "${ANDROID_SERIAL:?select one chopin device}"
timeout 90 adb -s "$ANDROID_SERIAL" shell -T '
[ "$(getprop ro.product.device)" = chopin ] &&
[ "$(getprop ro.boot.slot_suffix)" = _a ] &&
[ -r /sys/firmware/chopin_scanout ] || exit 2
while read -r now rest </proc/uptime; do
  [ "${now%.*}" -lt 83 ] || exit 0
  read -r blank </sys/class/graphics/fb0/blank || exit 3
  set -- $(cat /proc/stat | head -1)
  printf "sample up=%s blank=%s boot=%s cpu=%s,%s,%s,%s\n" "$now" "$blank" "$(getprop sys.boot_completed)" "$2" "$3" "$4" "$5"
  cat /sys/firmware/chopin_scanout || exit 4
  printf "camera state=%s\n" "$(getprop init.svc.camerahalserver)"
  if [ -e /proc/device-tree/xiaomi,chopin-display-bus ]; then
    dmesg | grep -E "chopin (fetch pipe=|bus initial=0 |stream initial=0 |pipe=|ovl initial=0 |rdma initial=0 )" | tail -8
  else
    dmesg | grep -E "chopin stream initial=0 |chopin pipe=|chopin ovl initial=0 |chopin rdma initial=0 " | tail -5
  fi
  sleep .9
done'
