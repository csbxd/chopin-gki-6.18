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
mode=--activate
sha=$(sha256sum "$image" | cut -d' ' -f1)
installed=$(phone 'cd /data/adb/modules/chopin_session && test -x handset &&
          test -x service.sh && test ! -e disable && test ! -e remove &&
          if [ -f boot.sha256 ]; then cat boot.sha256; else cat module.prop; fi' 2>/dev/null || :)
# The original version 4 module predates the machine-readable pairing file.
if [[ "$installed" == "$sha" ]] ||
   { grep -qx 'versionCode=4' <<<"$installed" && grep -Fq "本机镜像 ${sha:0:12}。" <<<"$installed"; }; then
  # Never race the matching in-device service for BootControl or activation.
  # A subsequent independent check covers both full boot hashes and the HAL.
  mode=--observed
  grep -Eq '^active=[01] stopping=0 ' "$dest/online"
else
  grep -q '^active=0 stopping=0 ' "$dest/online"
  python3 "$tools/next-boot-b.py" --trial "$image" --control "$control" --select-b >"$dest/fallback.log" 2>&1
  grep -qx NEXT_B_VERIFIED "$dest/fallback.log"
fi
bash "$tools/scan-series.sh" >"$dest/scan-series.txt" 2>"$dest/scan-series.err" &
for attempt in {1..72};do
  [[ $(phone getprop sys.boot_completed) == 1 ]] && break
  sleep 1
done
[[ $(phone getprop sys.boot_completed) == 1 ]]
if [[ $mode == --observed ]]; then
  for attempt in {1..62};do
    phone 'grep -q "^active=1 stopping=0 " /sys/firmware/chopin_session' && break
    sleep 1
  done
  phone 'cat /data/adb/modules/chopin_session/handoff.log' >"$dest/fallback.log"
  grep -q 'Android active, watchdog present, next B' "$dest/fallback.log"
fi
phone 'cat /proc/uptime;getprop sys.boot_completed;cat /sys/firmware/chopin_session;cat /sys/firmware/chopin_scanout;cat /sys/class/power_supply/battery/temp' >"$dest/handoff"
python3 "$tools/activate-host.py" "$image" "$control" "$mode" |tee "$dest/activation"
