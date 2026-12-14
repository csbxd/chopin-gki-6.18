#!/usr/bin/env bash
# Transient per-user service on the connected Linux computer. No login startup.
set -euo pipefail
umask 077
here=$(cd "$(dirname "$0")" && pwd)
mode=guest
args=()
check="ip -4 rule show |grep -c 'lookup 6195' || :"
needed=2
if [[ ${1:-} == android ]];then
  shift
  mode=android
  args=(--android)
  check="ip -4 route show table all |grep -c '^default via 10[.]231[.]97[.]1 dev eth98 ' || :"
  needed=1
fi
unit=chopin-$mode-uplink.service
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
      exec python3 "$here/guest-uplink.py" "$tmp/guest-tap" "${args[@]}"
    else
      python3 "$here/guest-uplink.py" "$tmp/guest-tap" "${args[@]}"
    fi
    ;;
  start)
    : "${ANDROID_SERIAL:?choose the connected chopin host}"
    [[ $EUID -ne 0 ]]
    command -v passt >/dev/null
    command -v adb >/dev/null
    if systemctl --user is-active --quiet "$unit";then
      echo "A $mode uplink is already running" >&2
      exit 1
    fi
    systemd-run --user --quiet --collect --unit="$unit" --service-type=exec \
      --property=RuntimeDirectory=chopin-$mode-net --property=RuntimeDirectoryMode=0700 \
      --property=TimeoutStopSec=40s --property=KillMode=mixed \
      --setenv=ANDROID_SERIAL --setenv=PATH --setenv="CC=${CC:-}" \
      "$here/usb-network.sh" "${args[@]#--}" service
    for _ in {1..45};do
      systemctl --user is-active --quiet "$unit" || break
      if [[ $(timeout 3 adb -s "$ANDROID_SERIAL" shell -T "$check" 2>/dev/null || :) == "$needed" ]];then
        echo "USB_${mode^^}_UPLINK_ACTIVE"
        exit 0
      fi
      sleep .4
    done
    systemctl --user stop "$unit" 2>/dev/null || :
    echo "Could not start $mode link. Check journalctl --user -u $unit" >&2
    exit 1
    ;;
  stop) systemctl --user stop "$unit";;
  status) systemctl --user show "$unit" --property=ActiveState --property=SubState;;
  test)
    if [[ $mode == android ]];then
      exec adb -s "${ANDROID_SERIAL:?}" shell -T 'curl -q -4 --fail --max-time 20 -sS -o /dev/null -w "http=%{http_code} tls=%{ssl_verify_result} bytes=%{size_download}\n" https://dl-cdn.alpinelinux.org/alpine/v3.21/main/aarch64/APKINDEX.tar.gz'
    fi
    exec python3 "$here/uplink-test.py";;
  *) echo 'Usage: usb-network.sh [android] start|status|test|stop|foreground' >&2;exit 2;;
esac
