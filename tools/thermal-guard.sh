#!/system/bin/sh
# Ephemeral guard for a supervised A slot. No init config or persistent daemon.
[ "$(getprop ro.product.device)" = chopin ] &&
[ "$(getprop ro.boot.slot_suffix)" = _a ] &&
[ "$(getprop init.svc.watchdogd)" = running ] || exit 2
case "$(uname -r)" in 6.18.67-android17-6-*) ;; *) exit 2 ;; esac
grep -qw chopin-lab /sys/power/wake_lock || exit 2
limit=132
if [ "$1" = "--extended-trial" ]; then
  grep -q '^[[:space:]]*timeout_period 420$' /system/etc/init/bootanim.rc || exit 2
  limit=390
fi
stop_trial() {
  echo "stop $1"
  sync
  reboot
  exit 1
}
echo "guard started"
echo "limits lvts_mC=84000 battery_dC=500 powered_dC=450"
while read -r up rest </proc/uptime; do
  [ "${up%.*}" -lt "$limit" ] || stop_trial timeout
  read -r cell </sys/class/power_supply/battery/temp || stop_trial battery
  [ "$cell" -gt 0 ] && [ "$cell" -lt 500 ] || stop_trial battery
  # The gauge reports net current. A negative value alone does not
  # exclude a connected charger. Use the lower stop on any ambiguity.
  cap=450
  if read -r online </sys/class/power_supply/usb/online &&
     read -r present </sys/class/power_supply/usb/present &&
     read -r status </sys/class/power_supply/battery/status &&
     [ "$online/$present/$status" = "0/0/Discharging" ]; then
    cap=500
  fi
  [ "$cell" -lt "$cap" ] || stop_trial powered
  n=0
  peak=0
  for z in /sys/class/thermal/thermal_zone*; do
    read -r typ <"$z/type" || continue
    case "$typ" in lvts-*)
      read -r t <"$z/temp" || stop_trial sensor
      [ "$t" -gt 0 ] || stop_trial sensor
      [ "$t" -lt 84000 ] || stop_trial hot
      n=$((n+1))
      if [ "$t" -gt "$peak" ]; then peak=$t; fi
    esac
  done
  [ "$n" = 17 ] || stop_trial missing
  echo "$up $peak $cell $cap"
  sleep 1
done
