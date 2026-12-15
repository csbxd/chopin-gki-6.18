#!/system/bin/sh
# Run with the local motion probe installed and no camera service active.
set -eu
test "$(getprop ro.boot.slot_suffix)" = _a
test "$(getprop sys.boot_completed)" = 1
test "$(getprop init.svc.camerahalserver)" != running
cd /sys/bus/platform/devices/chopin-camera-id
grep -q '^active=1 stopping=0 ' /sys/firmware/chopin_session
grep -q '^power=0 checked=1 .*stage=0 status=0 ' receiver
grep -q '^inspected=1 bound=1 verified=1 live=0 refs=0 .*result=0' memory
grep -q '^armed=0 .*active=0,0 ' receiver
grep -q '^progress=0 result=0 cycles=0 checked=0 mask=0 islands=0 blocked=0$' raw
test "$(grep -c '^raw=[012] spm=1112 ' raw)" = 3
trial=${1:-power}
case "$trial" in
    power) ;;
    routes) grep -qx 'routes=0 ports=0 refs=0 stage=0 error=0' raw ;;
    *) exit 2 ;;
esac
sample() {
    printf '\n[%s] ' "$1"
    cat /proc/uptime
    cat ../chopin-present/stats raw memory receiver
    cat /sys/firmware/chopin_session /proc/sys/kernel/tainted
    grep -q '^available=1 stopped=0 .*failures=0' ../chopin-present/stats
    grep -q 'fault=0' identify
}
am start -W -n org.chopinlab.scroll/.Pattern --ez sweep true >/dev/null
sleep .5
sample started
sleep .7
sample before
if echo test >raw; then rc=0; else rc=$?; fi
if [ "$trial" = routes ] && [ "$rc" = 0 ]; then
    sample ready
    grep -qx 'progress=0 result=0 cycles=2 checked=1 mask=7 islands=0 blocked=3f' raw
    if echo routes >raw; then rc=0; else rc=$?; fi
fi
sample complete
sleep .7
sample after
sleep 1
sample end
exit "$rc"
