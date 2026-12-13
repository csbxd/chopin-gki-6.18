#!/usr/bin/env bash
# Read numeric alarm deadlines without retaining the Android queue or any app data.
set -euo pipefail
umask 077
: "${ANDROID_SERIAL:?select one device}"
dest=$1
phase=$2
[[ $phase =~ ^(before|after)$ && ! -e "$dest/alarm-$phase.log" ]]
grep -qx NEXT_B_VERIFIED "$dest/fallback.log"
timeout 6 adb -s "$ANDROID_SERIAL" shell -T '
  [ "$(getprop ro.product.device)" = chopin ] &&
  [ "$(getprop ro.boot.slot_suffix)" = _a ] &&
  [ "$(getprop init.svc.watchdogd)" = running ] || exit 2
  cat /proc/uptime
  cat /sys/power/suspend_stats/success
  timeout 3 dumpsys alarm |grep -E "^  (nowRTC=|Next wakeup alarm:|Next kernel wakeup alarm:|Last wakeup:|Last trigger:)"
  cat /proc/uptime' >"$dest/alarm-$phase.log"
grep -q '^  nowRTC=.*nowELAPSED=' "$dest/alarm-$phase.log"
