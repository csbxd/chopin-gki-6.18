#!/usr/bin/env bash
# Transient per-user service on the connected Linux computer. No login startup.
set -euo pipefail
umask 077
here=$(cd "$(dirname "$0")" && pwd)
unit=chopin-guest-uplink.service
case ${1:-status} in
  foreground|service)
    : "${ANDROID_SERIAL:?choose the connected chopin host}"
    [[ $EUID -ne 0 ]]
    if [[ $1 == service ]];then
      tmp=${RUNTIME_DIRECTORY:?}
    else
      tmp=$(mktemp -d)
      trap 'rm -f "$tmp/guest-tap";rmdir "$tmp"' EXIT
    fi
    cc=${CC:-aarch64-linux-gnu-gcc}
    if [[ -z ${CC:-} ]] && command -v aarch64-unknown-linux-gnu-gcc >/dev/null;then
      cc=aarch64-unknown-linux-gnu-gcc
    fi
    "$cc" -march=armv8-a -static -O2 -Wall -Wextra -Werror -s "$here/guest-tap.c" -o "$tmp/guest-tap"
    if [[ $1 == service ]];then
      exec python3 "$here/guest-uplink.py" "$tmp/guest-tap"
    else
      python3 "$here/guest-uplink.py" "$tmp/guest-tap"
    fi
    ;;
  start)
    : "${ANDROID_SERIAL:?choose the connected chopin host}"
    [[ $EUID -ne 0 ]]
    command -v passt >/dev/null
    command -v adb >/dev/null
    if systemctl --user is-active --quiet "$unit";then
      echo "A guest uplink is already running" >&2
      exit 1
    fi
    systemd-run --user --quiet --collect --unit="$unit" --service-type=exec \
      --property=RuntimeDirectory=chopin-guest-net --property=RuntimeDirectoryMode=0700 \
      --property=TimeoutStopSec=40s --property=KillMode=mixed \
      --setenv=ANDROID_SERIAL --setenv=PATH --setenv="CC=${CC:-}" \
      "$here/usb-network.sh" service
    for _ in {1..45};do
      systemctl --user is-active --quiet "$unit" || break
      if [[ $(timeout 3 adb -s "$ANDROID_SERIAL" shell -T "ip -4 rule show |grep -c 'lookup 6195' || :" 2>/dev/null || :) == 2 ]];then
        echo USB_GUEST_UPLINK_ACTIVE
        exit 0
      fi
      sleep .4
    done
    systemctl --user stop "$unit" 2>/dev/null || :
    echo "Could not start guest link. Check journalctl --user -u $unit" >&2
    exit 1
    ;;
  stop) systemctl --user stop "$unit";;
  status) systemctl --user show "$unit" --property=ActiveState --property=SubState;;
  test) exec python3 "$here/uplink-test.py";;
  *) echo 'Usage: usb-network.sh start|status|test|stop|foreground' >&2;exit 2;;
esac
