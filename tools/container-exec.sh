#!/usr/bin/env bash
set -euo pipefail
: "${ANDROID_SERIAL:?select the lab phone}"
[[ $# == 1 && $(adb -s "$ANDROID_SERIAL" shell getprop ro.product.device) == chopin ]]
exec adb -s "$ANDROID_SERIAL" shell -T /data/local/Droidspaces/bin/droidspaces --name=alpine-ds run -- /bin/sh -c "'$(printf '%s' "$1" |sed "s/'/'\\\\''/g")'"
