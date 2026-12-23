#!/system/bin/sh
# Capture only this test's SurfaceView. Sample faster than the 63-entry
# frame history wraps at 60 Hz. media-present.py also checks the overlap.
set -eu
for i in $(seq 1 24); do
    layer=$(timeout 3 dumpsys SurfaceFlinger --list |
        grep -F 'SurfaceView[org.chopinlab.mediaprobe/org.chopinlab.mediaprobe.Preview](BLAST)' |
        head -1 | sed -e 's/^RequestedLayerState{//' -e 's/ parentId=.*$//')
    [ -z "$layer" ] || break
    sleep 0.35
done
[ -n "$layer" ] || exit 2
echo "LAYER $layer"
for i in $(seq 1 675); do
    read -r up idle </proc/uptime
    echo "sample $up"
    data=$(timeout 3 dumpsys SurfaceFlinger --latency "$layer" |
        grep -E '^[0-9]' | grep -v '^0[[:space:]]')
    printf '%s\n' "$data"
    if [ "$i" -gt 7 ] && [ "$(echo "$data" | wc -l)" -lt 3 ]; then
        break
    fi
    sleep 0.45
done
