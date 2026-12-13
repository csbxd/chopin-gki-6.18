#!/usr/bin/env bash
# Aggregate status only. Never copy framebuffer pixels or touch coordinates.
set -euo pipefail
: "${ANDROID_SERIAL:?select one chopin device}"
timeout 6 adb -s "$ANDROID_SERIAL" shell -T '
[ "$(getprop ro.product.device)" = chopin ] &&
[ "$(getprop ro.boot.slot_suffix)" = _a ] &&
[ -r /sys/firmware/chopin_scanout ] || exit 2
uname -r
getprop ro.boot.slot_suffix
getprop sys.boot_completed
cat /proc/uptime
cat /sys/power/suspend_stats/success
cat /sys/bus/spi/devices/spi0.0/reset_state
cat /sys/firmware/chopin_scanout || exit 3
if [ -e /proc/device-tree/xiaomi,chopin-display-bus ]; then
  dmesg | grep -E "chopin (fetch pipe=|bus initial=0 |stream initial=0 |pipe=|ovl initial=0 |rdma initial=0 )" | tail -8
else
  dmesg | grep -E "chopin stream initial=0 |chopin eint19 input=|chopin pipe=|chopin ovl initial=0 |chopin rdma initial=0 " | tail -6
fi
'
