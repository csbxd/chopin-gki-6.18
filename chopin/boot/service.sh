#!/system/bin/sh
# B is always inert. A may select only the verified B fallback.
PATH=/system/bin
export PATH
umask 077
cd /data/adb/modules/chopin_session || exit 1
[ ! -e disable ] && [ ! -e remove ] || exit 0
[ "$(getprop ro.boot.slot_suffix)" = _a ] || exit 0
exec >handoff.log 2>&1
./handset handoff || exit $?
# The handset helper has verified both boot images and the ten matching
# companion partitions and has already selected B for the next boot.
policy=/sys/bus/platform/devices/10027000.chopin-cpu/policy
[ -w "$policy" ] || exit 0
grep -q '^active=1 stopping=0 ' /sys/firmware/chopin_session || exit 1
if grep -q '^registered=0 ' "$policy"; then
    echo performance >"$policy" || { echo 'CPU policy not accepted'; exit 1; }
fi
cat "$policy"
grep -q '^registered=1 .*errors=0 fault=0 tested=1 tracked=1 ' "$policy"
if [ -w /sys/block/sdc/queue/scheduler ]; then
    echo none >/sys/block/sdc/queue/scheduler 2>/dev/null || true
    echo 256 >/sys/block/sdc/queue/read_ahead_kb 2>/dev/null || true
fi
echo 1 >/dev/cpuctl/top-app/cpu.uclamp.latency_sensitive 2>/dev/null || true
echo 1 >/dev/cpuctl/foreground/cpu.uclamp.latency_sensitive 2>/dev/null || true
[ -c /dev/vcu ] && setprop ctl.start vpud 2>/dev/null || true
sf_pid=$(pidof surfaceflinger 2>/dev/null)
if [ -n "$sf_pid" ] && [ -w /dev/cpuset/top-app/tasks ]; then
    for t in /proc/$sf_pid/task/*; do
        echo "${t##*/}" >/dev/cpuset/top-app/tasks 2>/dev/null || true
    done
fi
cam=/sys/devices/platform/chopin-camera-id
if [ -w "$cam/receiver" ] && grep -q '^armed=0 ' "$cam/receiver"; then
    for _ in 1 2 3 4 5 6 7 8 9 10 11 12 13 14 15; do
        [ "$(getprop sys.boot_completed 2>/dev/null)" = "1" ] && break
        sleep 1
    done
    bl=/sys/class/leds/lcd-backlight/brightness
    if [ -r "$bl" ] && [ "$(cat "$bl" 2>/dev/null)" = "0" ] && [ -w /dev/input/event0 ]; then
        sendevent /dev/input/event0 1 116 1 2>/dev/null || true
        sendevent /dev/input/event0 0 0 0 2>/dev/null || true
        sendevent /dev/input/event0 1 116 0 2>/dev/null || true
        sendevent /dev/input/event0 0 0 0 2>/dev/null || true
        sleep 1
    fi
    (
        echo power >"$cam/receiver" &&
        echo inspect >"$cam/memory" &&
        echo test >"$cam/memory" &&
        echo test >"$cam/raw" &&
        echo routes >"$cam/raw" &&
        for step in ispcheck imagecheck dipcheck rsccheck linkcheck ccumem ccuload ccuboot live; do
            echo "$step" >"$cam/receiver" || exit 1
        done &&
        setprop ctl.start camerahalserver &&
        sleep 2 &&
        setprop ctl.restart cameraserver &&
        echo 'camera live armed'
    ) || echo 'camera live init skipped'
fi
