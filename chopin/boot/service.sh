#!/system/bin/sh
# B is always inert. A may select only the verified B fallback.
PATH=/system/bin
export PATH
umask 077
cd /data/adb/modules/chopin_session || exit 1
[ ! -e disable ] && [ ! -e remove ] || exit 0
[ "$(getprop ro.boot.slot_suffix)" = _a ] || exit 0
exec ./handset handoff >handoff.log 2>&1
