#!/system/bin/sh
# Only read the known NT36672C reset state. No input frames or contacts.
set -eu
test "$(getprop ro.product.device)" = chopin || exit 1
test "$(getprop ro.boot.slot_suffix)" = _a || exit 1
test "$(getprop sys.boot_completed)" = 1 || exit 1
grep -q '^active=1 stopping=0 ' /sys/firmware/chopin_session
dev=/sys/bus/spi/devices/spi0.0
test -r "$dev/reset_state"
test -r "$dev/bus_stats"
cat "$dev/bus_stats"
read -r up ignored < /proc/uptime
echo "start=$up"
i=0
while [ "$i" -lt 4096 ]; do
    read -r state < "$dev/reset_state" || exit 2
    case "$state" in a[1-9a-f]) ;; *) exit 3 ;; esac
    i=$((i+1))
    if [ "$((i % 256))" = 0 ]; then
        grep -q '^active=1 stopping=0 ' /sys/firmware/chopin_session
        grep -q ' errors=0$' "$dev/bus_stats" || exit 4
        sleep .06
    fi
done
read -r up ignored < /proc/uptime
echo "end=$up checks=$i"
cat "$dev/bus_stats"
