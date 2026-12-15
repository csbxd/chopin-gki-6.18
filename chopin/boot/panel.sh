#!/system/bin/sh
# Local manager panel. Accept only fixed actions for the tested K10A LED.
set -eu
export PATH=/system/bin
[ "$(getprop ro.product.device)" = chopin ]
[ "$(getprop ro.build.version.sdk)" = 37 ]
[ "$(id -u)" = 0 ]
slot=$(getprop ro.boot.slot_suffix)
kernel=$(uname -r)
lamp=/sys/class/leds/chopin:torch
session=/sys/firmware/chopin_session
case "$slot/$kernel" in
    _a/6.18.67-android17-6-*) board=A ;;
    _b/4.14.357-*) board=B ;;
    *) exit 3 ;;
esac
case "$1" in
    status) ;;
    off|low|normal)
        [ "$board" = A ] && [ -w "$lamp/brightness" ] || exit 1
        [ "$(cat "$lamp/max_brightness")" = 2 ]
        case "$1" in
            off) level=0 ;;
            low) level=1 ;;
            normal) level=2 ;;
        esac
        if [ "$level" != 0 ]; then
            [ "$(getenforce)" = Enforcing ]
            [ "$(getprop sys.boot_completed)" = 1 ]
            [ "$(getprop init.svc.watchdogd)" = running ]
            grep -q '^active=1 stopping=0 ' "$session"
        fi
        echo "$level" >"$lamp/brightness"
        sleep 0.15
        [ "$(cat "$lamp/brightness")" = "$level" ]
        ;;
    *) exit 2 ;;
esac
echo "slot=$board release=$kernel"
echo "level=$(cat /sys/class/power_supply/battery/capacity) cell=$(cat /sys/class/power_supply/battery/temp)"
echo "watchdog=$(getprop init.svc.watchdogd)"
if [ "$board" = A ]; then
    cat "$session"
    if [ -r "$lamp/max_brightness" ] && [ "$(cat "$lamp/max_brightness")" = 2 ]; then
        echo "torch=$(cat "$lamp/brightness")"
    fi
    node=/sys/bus/platform/devices/10500000.chopin-scp/streaming
    if [ -r "$node" ]; then
        head -n 1 "$node"
    fi
    freq=/sys/devices/system/cpu/cpufreq/policy4
    if [ -r "$freq/scaling_cur_freq" ] && [ "$(cat "$freq/scaling_driver")" = chopin ]; then
        echo "big_now=$(cat "$freq/scaling_cur_freq")"
        echo "big_cap=$(cat "$freq/scaling_max_freq")"
        echo "big_governor=$(cat "$freq/scaling_governor")"
    fi
    timing=/sys/bus/platform/devices/chopin-present/stats
    if [ -r "$timing" ]; then
        awk '{
            for (i=1; i<=NF; ++i) {
                split($i,v,"=")
                if (v[1] ~ /^(timing_ready|active_hz|measured_ns|owner|completed|cancelled)$/ &&
                    v[2] ~ /^[0-9]+$/) print "display_" v[1] "=" v[2]
            }
        }' "$timing"
    fi
fi
echo complete=1
