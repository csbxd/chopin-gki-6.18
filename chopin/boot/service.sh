#!/system/bin/sh
# Minimal post-boot hook: CPUFreq and session now self-initialize in-kernel
# matching stock 4.14 without any 6.18-only boot guards or reboot deadlines.
PATH=/system/bin
export PATH
umask 077
cd /data/adb/modules/chopin_session || exit 1
[ ! -e disable ] && [ ! -e remove ] || exit 0
[ "$(getprop ro.boot.slot_suffix)" = _a ] || exit 0
exec >handoff.log 2>&1
echo chopin-lab >/sys/power/wake_unlock 2>/dev/null || true
echo "slot=_a stock-aligned boot ready"
cat /sys/bus/platform/devices/10027000.chopin-cpu/policy 2>/dev/null || true
