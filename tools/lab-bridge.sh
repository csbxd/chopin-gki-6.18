#!/bin/bash
# Probe only the supervised chopin guest copy. The daemon/network are
# started by the caller. No configuration or firewall changes here.
set -euo pipefail
: "${ANDROID_SERIAL:?select the lab handset}"
runtime=${1:?isolated DroidVM data directory}
[[ "$runtime" =~ ^/data/local/tmp/chopin618\.[a-zA-Z0-9]{8}$ ]] || exit 2
phone() { timeout 6 adb -s "$ANDROID_SERIAL" shell -T "$@"; }
[[ $(phone getprop ro.product.device) == chopin &&
   $(phone getprop ro.boot.slot_suffix) == _a &&
   $(phone uname -r) == 6.18.* &&
   $(phone getprop sys.boot_completed) == 1 ]] || exit 2
ready=0
for attempt in {1..28}; do
    if phone "$runtime/bin/droidvm ping >/dev/null && ip -4 -o address show dev br-lab | grep -q ' inet ' && pidof bridgedhcp >/dev/null && pidof netbox >/dev/null"; then
        ready=$((ready+1))
        if (( ready >= 2 )); then
            echo "Bridge and DHCP ready after $attempt probes"
            exit 0
        fi
    else
        ready=0
    fi
    sleep .5
done
echo "Network readiness not confirmed" >&2
exit 1
