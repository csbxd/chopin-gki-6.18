#!/system/bin/sh
# Read-only survey of the hottest LVTS sensor, PP domain and session guard.
set -eu
test "$(getprop ro.product.device)" = chopin && test "$(getprop ro.boot.slot_suffix)" = _a || exit 1
set --
for z in /sys/class/thermal/thermal_zone*; do
    read -r name < "$z/type"
    case "$name" in lvts-*) set -- "$@" "$z" ;; esac
done
test "$#" = 17
i=0
policy=/sys/bus/platform/devices/10027000.chopin-cpu/policy
while [ "$i" -lt 340 ]; do
    read -r up unused < /proc/uptime
    peak=0
    name=unknown
    for z in "$@"; do
        if read -r t < "$z/temp" && [ "$t" -gt "$peak" ]; then
            peak=$t
            read -r name < "$z/type"
        fi
    done
    read -r status < "$policy"
    read -r guard < /sys/firmware/chopin_session
    echo "$up top=$name hot=$peak $status $guard"
    case "$guard" in *stopping=1*) exit 2 ;; esac
    sleep .5
    i=$((i+1))
done
