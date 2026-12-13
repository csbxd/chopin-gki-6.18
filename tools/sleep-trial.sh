#!/usr/bin/env bash
# Run from the same supervised session that captured the B fallback and lab logs.
set -euo pipefail
umask 077
: "${ANDROID_SERIAL:?select one chopin device}"
dest=$1
exe=$2
phone() { timeout 7 adb -s "$ANDROID_SERIAL" shell -T "$@"; }
snapshot() {
  phone 'uname -r;getprop ro.boot.slot_suffix;getprop sys.boot_completed;cat /proc/uptime
    cat /sys/class/rtc/rtc0/since_epoch /sys/power/suspend_stats/success
    cat /sys/devices/system/cpu/cpuidle/current_driver
    cat /sys/bus/spi/devices/spi0.0/reset_state
    for i in 0 1 2 3 4 5 6 7; do
      printf "cpu%s " "$i"
      cat /sys/devices/system/cpu/cpu$i/cpuidle/state1/s2idle/usage
    done
    grep -E "mt6358-irq.*64 |mt-eint +222 " /proc/interrupts
    pidof system_server;pidof surfaceflinger;pidof watchdogd'
}
grep -qx NEXT_B_VERIFIED "$dest/fallback.log"
if [[ ${3:-} == --before-guests ]]; then
  phone '/data/local/Droidspaces/bin/droidspaces show --json' |
    python3 -c 'import json,sys; sys.exit(0 if not json.load(sys.stdin)["running"] else 1)'
  [[ ! -s $dest/stack/up.log ]]
else
  grep -Eqi '"state" *: *"stopped"' "$dest/stack/end.log"
  grep -q "Container 'alpine-ds' stopped" "$dest/stack/ds-stop.log"
fi
[[ $(phone getprop ro.product.device) == chopin && $(phone getprop ro.boot.slot_suffix) == _a ]]
[[ $(phone uname -r) == 6.18.67-android17-6-* && $(phone getenforce) == Enforcing ]]
[[ $(phone getprop sys.boot_completed) == 1 && $(phone getprop init.svc.watchdogd) == running ]]
[[ $(phone cat /sys/devices/system/cpu/cpuidle/current_driver) == chopin-wfi ]]
[[ -z $(phone 'pidof crosvm || true') ]]
phone 'cat /sys/power/wake_lock | tr " " "\n"' | grep -Fx chopin-lab
phone 'for f in /sys/class/thermal/thermal_zone*; do read t <"$f/type";case "$t" in lvts-*) cat "$f/temp";;esac;done' |
  awk 'NR==1 {ok=1} $1<=0 || $1>=70000 {ok=0} END {exit !(NR==17 && ok)}'
temp=$(phone cat /sys/class/power_supply/battery/temp)
[[ $temp =~ ^[0-9]+$ && $temp -lt 400 && $temp -gt 0 ]]
d=$(phone 'mktemp -d /data/local/tmp/chopin-pm.XXXXXXXX')
[[ $d =~ ^/data/local/tmp/chopin-pm\.[[:alnum:]]{8}$ ]]
printf '%s\n' "$d" >"$dest/pm-private-dir"
adb -s "$ANDROID_SERIAL" push "$exe" "$d/check" >/dev/null
hash=$(sha256sum "$exe" | cut -d' ' -f1)
[[ $(phone "sha256sum $d/check" | cut -d' ' -f1) == "$hash" ]]
snapshot >"$dest/pm-before.log"
phone "chmod 700 $d/check; sync; cd $d || exit 2; setsid sh -c './check --short-chopin-trial; echo rc=\$?' </dev/null >report 2>&1 &"
sleep 7
for i in {1..8}; do
  if [[ $(phone getprop ro.boot.slot_suffix 2>/dev/null || :) == _a ]]; then
    phone "cat $d/report" >"$dest/pm-return.log"
    snapshot >"$dest/pm-after.log"
    phone 'dmesg | grep -E "PM: (suspend entry|suspend exit|pm_system_irq_wakeup)|Freezing user space|Restarting tasks|[Mm]issing wakeup|chopin s2idle USB2|ip sleep failed|failed to suspend" | tail -20' >"$dest/pm-kernel.log"
    phone 'for f in last_failed_dev last_failed_errno last_failed_step;do echo "$f $(cat /sys/power/suspend_stats/$f)";done' >"$dest/pm-fail.log"
    phone "rm -f $d/check $d/report; rmdir $d"
    exit 0
  fi
  sleep 1
done
exit 1
