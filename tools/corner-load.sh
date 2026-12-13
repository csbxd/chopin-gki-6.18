#!/usr/bin/env bash
set -euo pipefail
umask 077
: "${ANDROID_SERIAL:?}"
dest=$1
exe=$2
tools=$(dirname "$0")
phone(){ timeout 13 adb -s "$ANDROID_SERIAL" shell -T "$@"; }
grep -qx NEXT_B_VERIFIED "$dest/fallback.log"
grep -q 'guest PSCI shutdown' "$dest/concurrent-eight.log"
[[ $(phone getprop ro.product.device) == chopin && $(phone getprop ro.boot.slot_suffix) == _a ]]
[[ $(phone getprop init.svc.watchdogd) == running && $(phone cat /sys/power/suspend_stats/success) == 1 ]]
read -r now _ < <(phone cat /proc/uptime)
[[ ${now%.*} -ge 128 && ${now%.*} -lt 165 ]]
peak=$(phone 'cat /sys/class/thermal/thermal_zone*/temp |sort -nr|head -1')
[[ $peak =~ ^[0-9]+$ && $peak -gt 0 && $peak -lt 70000 ]]
d=$(phone 'mktemp -d /data/local/tmp/chopin-load.XXXXXXXX')
[[ $d =~ ^/data/local/tmp/chopin-load\.[a-zA-Z0-9]{8}$ ]]
trap 'phone "rm -f $d/load;rmdir $d"' EXIT
adb -s "$ANDROID_SERIAL" push "$exe" "$d/load" >/dev/null
[[ $(phone "sha256sum $d/load"|cut -d' ' -f1) == "$(sha256sum "$exe"|cut -d' ' -f1)" ]]
phone "cat /proc/uptime;chmod 700 $d/load;timeout 10 $d/load && cat /proc/uptime" >"$dest/buffer.log" &
pid=$!
for n in 1 2 3;do
  sleep .3
  bash "$tools/scanout-check.sh" >"$dest/scan-b$n.log"
done
wait "$pid"
cat "$dest/buffer.log"
