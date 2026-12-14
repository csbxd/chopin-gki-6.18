#!/system/bin/sh
# One low-current test. Requires a live K10A host; no charging controls.
set -eu
lamp=/sys/class/leds/chopin:torch
pmu=$(echo /sys/bus/i2c/devices/*-0034/power_snapshot)
[ "$(getprop ro.product.device)" = chopin ]
[ "$(getprop ro.boot.slot_suffix)" = _a ]
[ "$(getprop sys.boot_completed)" = 1 ]
[ "$(getenforce)" = Enforcing ]
grep '^active=1 stopping=0 ' /sys/firmware/chopin_session
[ "$(cat /sys/class/power_supply/battery/temp)" -lt 415 ]
[ "$(cat /sys/class/power_supply/battery/capacity)" -gt 20 ]
[ "$(cat "$lamp/max_brightness")" = 2 ]
[ "$(cat "$lamp/brightness")" = 0 ]
initial=$(cat "$pmu")
echo "$initial"
echo "$initial" | grep -q '^rev=3 .*fled_en=00 fled_status=00'
turn_off() {
    echo 0 > "$lamp/brightness"
}
trap turn_off EXIT
trap 'exit 1' HUP INT TERM
echo 1 > "$lamp/brightness"
sleep 0.15
active=$(cat "$pmu")
echo "$active"
[ "$(cat "$lamp/brightness")" = 1 ]
echo "$active" | grep -q '^rev=3 .*fled_en=0a fled_status=00'
sleep 0.85
turn_off
sleep 0.15
[ "$(cat "$lamp/brightness")" = 0 ]
final=$(cat "$pmu")
echo "$final"
echo "$final" | grep -q '^rev=3 .*fled_en=00 fled_status=00'
trap - EXIT HUP INT TERM
echo TORCH_PMU_RESTORED
