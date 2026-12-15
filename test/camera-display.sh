#!/system/bin/sh
# Run in a verified A session with the temporary scroll probe installed.
# No camera client or image capture. Use only the existing vendor service.
set -eu
mode=$1
case "$mode" in pair|main|front|discovery) ;; *) exit 2 ;; esac
cam=/sys/bus/platform/devices/chopin-camera-id
stats=/sys/bus/platform/devices/chopin-present/stats
service=camerahalserver
test "$(getprop ro.boot.slot_suffix)" = _a
test "$(getprop sys.boot_completed)" = 1
grep -q '^active=1 stopping=0 ' /sys/firmware/chopin_session
grep -q '^    disabled' /vendor/etc/init/camerahalserver.rc
test "$(getprop init.svc.$service)" != running
grep -q '^armed=0 .* active=0,0 ' "$cam/receiver"
grep -q '^power=0 .* stage=0 status=0 ' "$cam/receiver"
grep -q '^available=1 stopped=0 .* failures=0$' "$stats"
grep -q ' fault=0$' "$cam/identify"
sample() {
    printf '\n[%s] ' "$1"
    cat /proc/uptime
    cat "$stats" "$cam/receiver" "$cam/identify"
    cat /sys/firmware/chopin_session /proc/sys/kernel/tainted
    grep -q '^available=1 stopped=0 .* failures=0$' "$stats"
}
stop_test() {
    setprop ctl.stop "$service"
    for wait in 1 2 3 4 5 6 7 8 9 10; do
        if [ "$(getprop init.svc.$service)" = stopped ] &&
           grep -q ' active=0,0 ' "$cam/receiver"; then
            echo off >"$cam/receiver"
            return
        fi
        sleep .2
    done
    return 1
}
am start -W -n org.chopinlab.scroll/.Pattern --ez sweep true >/dev/null
sleep .5
sample motion
sleep .7
sample before
if grep -q '^power=0 checked=0 ' "$cam/receiver"; then
    echo power >"$cam/receiver"
fi
grep -q '^power=0 checked=1 .* stage=0 status=0 ' "$cam/receiver"
sleep .8
sample cycle
echo "$mode" >"$cam/receiver"
trap 'stop_test' EXIT
setprop ctl.start "$service"
sleep 1
sample during
getprop init.svc.$service
getprop init.svc_debug_pid.$service
sleep 2
sample probe
getprop init.svc.$service
getprop init.svc_debug_pid.$service
timeout 3 dumpsys media.camera | grep -E 'Number of (normal )?camera devices|^== Camera Provider HAL' | head -6
stop_test
trap - EXIT
sleep .5
sample after
sleep 1
sample end
