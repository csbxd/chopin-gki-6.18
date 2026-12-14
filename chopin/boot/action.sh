#!/system/bin/sh
# An explicit manager action. No change on a running Android 17 GKI session.
PATH=/system/bin
export PATH
cd /data/adb/modules/chopin_session || exit 1
[ ! -e disable ] && [ ! -e remove ] || exit 1
exec ./handset action
