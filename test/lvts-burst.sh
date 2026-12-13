#!/system/bin/sh
# Only between the second transfer and the third sleep on the guarded A-slot.
[ "$(getprop ro.product.device)" = chopin ] && grep -qw chopin-lab /sys/power/wake_lock || exit 2
case "$(uname -r)" in 6.18.67-android17-6-*) ;; *) exit 2 ;; esac
set -eu
[ "$(getprop ro.boot.slot_suffix)" = _a ]
[ "$(getprop init.svc.watchdogd)" = running ]
[ "$(cat /sys/power/suspend_stats/success)" = 2 ]
[ "$(cat /sys/devices/system/cpu/online)" = 0-7 ]
read up rest </proc/uptime
[ "${up%.*}" -ge 209 ] && [ "${up%.*}" -lt 246 ] || exit 2
echo "begin $up"
temps(){
 peak=0
 count=0
 for z in /sys/class/thermal/thermal_zone*;do
  read typ <"$z/type" || return 1
  case "$typ" in lvts-*) read v <"$z/temp" || return 1
    [ "$v" -gt 0 ] || return 1
    if [ "$v" -gt "$peak" ]; then peak=$v;fi
    count=$((count+1));;
  esac
 done
 read cell </sys/class/power_supply/battery/temp
 echo "$count $peak $cell"
 [ "$count" = 17 ] && [ "$peak" -lt "$1" ] && [ "$cell" -lt 410 ] && [ "$cell" -gt 0 ]
}
temps 66000 || exit 2
pids=""
for mask in 1 2 4 8 10 20 40 80;do
  dd if=/dev/zero bs=65536 count=32768 2>/dev/null | taskset "$mask" timeout -k 1 6 sha256sum &
  pids="$pids $!"
done
for i in $(seq 1 24);do
 if ! temps 75000; then
  kill -TERM $pids 2>/dev/null || :
  echo limited
  break
 fi
 sleep .25
done
for p in $pids;do wait "$p" || echo "exit $?";done
read up rest </proc/uptime;echo "end $up"
