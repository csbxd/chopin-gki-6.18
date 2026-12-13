#!/usr/bin/env bash
# Compare two private test programs on a single CPU. Both use KVM_RUN.
set -euo pipefail
umask 077
: "${ANDROID_SERIAL:?}"
dest=$1
original=$2
sync_read=$3
[[ -s "$dest/stack/net.json" && ! -e "$dest/cache-pair.log" ]]
grep -qx NEXT_B_VERIFIED "$dest/fallback.log"
phone() { timeout 22 adb -s "$ANDROID_SERIAL" shell -T "$@"; }
[[ $(phone getprop ro.product.device) == chopin && $(phone getprop ro.boot.slot_suffix) == _a ]]
[[ $(phone uname -r) == 6.18.67-android17-6-* && $(phone getprop init.svc.watchdogd) == running ]]
[[ $(phone cat /sys/power/suspend_stats/success) == 1 ]]
read -r now _ < <(phone cat /proc/uptime)
[[ ${now%.*} -ge 128 && ${now%.*} -lt 157 ]]
d=$(phone 'mktemp -d /data/local/tmp/chopin-pair.XXXXXXXX')
[[ $d =~ ^/data/local/tmp/chopin-pair\.[a-zA-Z0-9]{8}$ ]]
trap 'phone "rm -f $d/original $d/sync_read;rmdir $d"' EXIT
for file in original sync_read;do
  adb -s "$ANDROID_SERIAL" push "${!file}" "$d/$file" >/dev/null
  hash=$(sha256sum "${!file}"|cut -d' ' -f1)
  [[ $(phone "sha256sum $d/$file"|cut -d' ' -f1) == "$hash" ]]
  echo "$file $hash" >>"$dest/cache-pair.log"
done
phone "cd $d || exit 1;chmod 700 original sync_read;cat /proc/uptime
for i in 1 2 3 4 5 6;do
  for t in original sync_read sync_read original;do
    read cell </sys/class/power_supply/battery/temp || exit 2
    [ \"\$cell\" -gt 0 ] && [ \"\$cell\" -lt 440 ] || exit 2
    echo case \$t
    taskset 80 timeout -k 1 3 ./\$t 2>&1
    echo rc=\$?
  done
done
cat /proc/uptime" >>"$dest/cache-pair.log"
grep '^rc=' "$dest/cache-pair.log" | sort | uniq -c
