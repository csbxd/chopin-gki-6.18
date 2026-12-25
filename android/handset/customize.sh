#!/system/bin/sh
set -eu
chmod 0755 "$MODPATH/bin/chopin-handset" 2>/dev/null || true
chmod 0755 "$MODPATH/action.sh"
