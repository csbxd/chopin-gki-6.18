#!/usr/bin/env bash
# Run after requesting the A-slot trial reboot. Does not install an image.
set -euo pipefail
umask 077
: "${ANDROID_SERIAL:?select the chopin host}"
dest=$1
image=$2
control=$3
tools=$(dirname "$0")
mkdir "$dest"
phone(){ timeout 8 adb -s "$ANDROID_SERIAL" shell -T "$@"; }
for attempt in {1..125};do
  [[ $(phone getprop ro.boot.slot_suffix 2>/dev/null || :) == _a ]] && break
  sleep 1
done
[[ $(phone getprop ro.product.device) == chopin && $(phone getprop ro.boot.slot_suffix) == _a ]]
[[ $(phone uname -r) == 6.18.67-android17-6-* && $(phone getenforce) == Enforcing ]]
phone 'cat /proc/uptime;uname -r;getenforce;id -u;getprop init.svc.watchdogd;cat /sys/firmware/chopin_session' >"$dest/online"
grep -q '^active=0 stopping=0 ' "$dest/online"
python3 "$tools/next-boot-b.py" --trial "$image" --control "$control" --select-b >"$dest/fallback.log" 2>&1
grep -qx NEXT_B_VERIFIED "$dest/fallback.log"
bash "$tools/scan-series.sh" >"$dest/scan-series.txt" 2>"$dest/scan-series.err" &
for attempt in {1..72};do
  [[ $(phone getprop sys.boot_completed) == 1 ]] && break
  sleep 1
done
[[ $(phone getprop sys.boot_completed) == 1 ]]
phone 'cat /proc/uptime;getprop sys.boot_completed;cat /sys/firmware/chopin_session;cat /sys/firmware/chopin_scanout;cat /sys/class/power_supply/battery/temp' >"$dest/handoff"
python3 "$tools/activate-host.py" "$image" "$control" --activate |tee "$dest/activation"
