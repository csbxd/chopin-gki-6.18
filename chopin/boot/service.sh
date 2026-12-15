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
