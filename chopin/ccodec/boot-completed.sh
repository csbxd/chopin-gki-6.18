#!/system/bin/sh
set -eu
cd "${0%/*}" || exit 1
[ "$(getprop ro.boot.slot_suffix)" = _a ] || exit 0
[ "$(getprop sys.boot_completed)" = 1 ] || exit 0
rm -f pending
