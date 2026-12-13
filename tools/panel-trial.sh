#!/usr/bin/env bash
# Use the lock screen only. No credentials, pixel reads or Settings writes.
set -euo pipefail
umask 077
: "${ANDROID_SERIAL:?select one device}"
dest=$1
tools=$(dirname "$0")
phone() { timeout 8 adb -s "$ANDROID_SERIAL" shell -T "$@"; }
grep -qx NEXT_B_VERIFIED "$dest/fallback.log"
[[ $(phone getprop ro.product.device) == chopin && $(phone getprop ro.boot.slot_suffix) == _a ]]
[[ $(phone uname -r) == 6.18.67-android17-6-* && $(phone getprop init.svc.watchdogd) == running ]]
read -r now _ < <(phone cat /proc/uptime)
if [[ ${2:-} == --awake-host ]]; then
  grep -qx HOST_ACTIVE_NEXT_B "$dest/activation"
  [[ $(phone cat /sys/firmware/chopin_session) == 'active=1 stopping=0 '* ]]
  [[ ${now%.*} -gt 500 ]]
else
  test -s "$dest/cycle-2/complete"
  [[ $(phone cat /sys/power/suspend_stats/success) == 2 ]]
  [[ ${now%.*} -ge 210 && ${now%.*} -lt 246 ]]
fi
snapshot(){
  phone 'cat /proc/uptime
    dumpsys power | grep "^  mWakefulness="
    dumpsys display | grep -E "mScreenState=|mScreenBrightness=" | head -2
    cat /sys/class/graphics/fb0/blank
    dumpsys input | grep "Touch Input Mapper (mode" | head -1
    pidof surfaceflinger;pidof system_server
    d=/sys/class/leds/lcd-backlight
    if [ -r "$d/brightness" ];then
      echo "max=$(cat "$d/max_brightness")"
      echo "led=$(cat "$d/brightness")"
      ls -lZ "$d/brightness" |grep -o "u:object_r:sysfs_leds:s0"
    fi' >"$dest/panel-$1.txt"
}
snapshot before
grep -q mScreenState=OFF "$dest/panel-before.txt"
phone input keyevent KEYCODE_WAKEUP
sleep 3
snapshot awake
bash "$tools/scanout-check.sh" >"$dest/scan-6aw.log"
if grep -q mScreenState=ON "$dest/panel-awake.txt";then
  phone input keyevent KEYCODE_SLEEP
fi
sleep 3
snapshot sleep
bash "$tools/scanout-check.sh" >"$dest/scan-6sl.log"
sleep 9
snapshot after
phone 'dmesg | grep -E "chopin brightness requested=|chopin.*I2C6 display telemetry failed" |tail -18' >"$dest/panel-levels.log"
grep -hE 'mScreenState=|led=|Touch Input Mapper' "$dest"/panel-*.txt
