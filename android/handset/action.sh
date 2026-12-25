#!/system/bin/sh
set -eu
MODDIR=${0%/*}
BIN="$MODDIR/bin/chopin-handset"
if [ ! -x "$BIN" ]; then
    echo "chopin-handset binary not found at $BIN" >&2
    exit 1
fi
exec "$BIN" "${@:-status}"
