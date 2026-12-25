#!/system/bin/sh
set -eu
cd "${0%/*}" || exit 1
[ "$(getprop sys.boot_completed)" = 1 ] || exit 0
rm -f pending
