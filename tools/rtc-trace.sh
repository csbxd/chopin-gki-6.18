#!/usr/bin/env bash
# Scope collection to one named, non-global tracefs instance.
set -euo pipefail
umask 077
: "${ANDROID_SERIAL:?}"
dest=$1
index=$2
op=$3
[[ $index =~ ^[123]$ ]]
grep -qx NEXT_B_VERIFIED "$dest/fallback.log"
phone(){ timeout 5 adb -s "$ANDROID_SERIAL" shell -T "$@"; }
[[ $(phone getprop ro.product.device) == chopin && $(phone getprop ro.boot.slot_suffix) == _a ]]
[[ $(phone getprop init.svc.watchdogd) == running ]]
name=chopin_lab_rtc_$index
case $op in
start)
  [[ $(phone cat /sys/power/suspend_stats/success) == $((index-1)) ]]
  phone "set -e;cd /sys/kernel/tracing/instances;mkdir $name;cd $name
    echo 0 >tracing_on
    echo 0 >events/enable
    echo 16 >buffer_size_kb
    echo boot >trace_clock
    echo 1 >events/alarmtimer/alarmtimer_suspend/enable
    echo 1 >events/rtc/rtc_set_alarm/enable
    echo 1 >events/rtc/rtc_timer_fired/enable
    test \"\$(wc -l <set_event)\" = 3
    cat set_event
    echo 1 >tracing_on
    cat /proc/uptime" >"$dest/rtc-start-$index.txt"
  ;;
end)
  phone "set -e;cd /sys/kernel/tracing/instances/$name;echo 0 >tracing_on
    cat /proc/uptime
    grep -E 'alarmtimer_suspend:|rtc_set_alarm:|rtc_timer_fired:' trace | sed -E 's/RTC timer:[^ ]+ /RTC /' | sed -E 's/^.* ([0-9]+[.][0-9]+): /\\1 /'
    echo 0 >events/enable;echo >trace;cd ..;rmdir $name" >"$dest/rtc-end-$index.txt"
  ;;
*) exit 2;;
esac
