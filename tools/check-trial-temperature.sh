#!/usr/bin/env bash
# Check battery temperature on the control system before a short trial.
set -euo pipefail
: "${ANDROID_SERIAL:?select one chopin device}"
phone() { timeout 6 adb -s "$ANDROID_SERIAL" shell -T "$@"; }
[[ $(phone getprop ro.product.device) == chopin && $(phone getprop ro.boot.slot_suffix) == _b ]]
[[ $(phone getprop sys.boot_completed) == 1 ]]
cell=$(phone cat /sys/class/power_supply/battery/temp)
[[ $cell =~ ^[0-9]+$ && $cell -gt 0 && $cell -le 405 ]]
echo "Control battery preflight passed ($cell tenths C)"
