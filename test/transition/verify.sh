#!/usr/bin/env bash
# Run on a single idle USB handset with the transition probe installed.
# Codec2 can deliver every frame even while the converter loses block IDs.
set -euo pipefail
umask 077
out=${1:?new output directory}
mkdir "$out"
service=android.hardware.media.c2@1.2-mediatek
pid=$(adb -d shell pidof "$service")
[[ $pid =~ ^[0-9]+$ ]]
capture=
finish() {
    if [[ -n $capture ]]; then
        kill "$capture" 2>/dev/null || true
        wait "$capture" 2>/dev/null || true
        capture=
    fi
}
trap finish EXIT

run() {
    local label=$1 clip=$2 loops=$3 hold=$4 same=$5 changes=$((2*$3-1))
    local log="$out/$label.log" result="$out/$label.txt"
    if [[ $same == 1 ]]; then changes=0; fi
    adb -d logcat -T 1 -b main -b system --pid="$pid" -s C2MtkVdec C2MtkBufferManager >"$log" &
    capture=$!
    sleep 0.3
    timeout 60 adb -d shell am instrument -w -e clip "$clip" -e loops "$loops" \
        -e hold "$hold" -e same "$same" org.chopinlab.transition/.Switch | tee "$result"
    sleep 0.5
    kill -0 "$capture"
    finish
    [[ $(adb -d shell pidof "$service") == "$pid" ]]
    grep -qx 'INSTRUMENTATION_CODE: -1' "$result"
    grep -qx "INSTRUMENTATION_RESULT: changes=$changes" "$result"
    grep -qx "INSTRUMENTATION_RESULT: frames=$((120*loops))" "$result"
    grep -qx 'INSTRUMENTATION_RESULT: eos=true' "$result"
    [[ $(grep -c 'FormatChange: width' "$log") == $((changes+1)) ]]
    [[ $(grep -c 'EOS frame produced' "$log") == $((changes+1)) ]]
    if grep -E 'Release block id .* not found|BM not Ready' "$log"; then
        echo "buffer manager error during $label" >&2
        exit 1
    fi
}

run straight switch 4 5 0
run b4 b4 4 5 0
run b8 b8 4 5 0
run retained b4 10 14 0
run unchanged b8 4 12 1
