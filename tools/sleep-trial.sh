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
guest_snapshot() {
  local pid
  pid=$(phone 'pidof crosvm')
  [[ $pid =~ ^[0-9]+$ ]]
  phone "readlink /proc/$pid/exe" | grep -Fqx "$runtime/usr/bin/crosvm"
  phone "ls -l /proc/$pid/fd | grep -q 'anon_inode:kvm-vm'"
  phone "$runtime/bin/droidvm status Alpine-KVM" |
    python3 -c 'import json,sys; v=json.load(sys.stdin); sys.exit(0 if v.get("success") and v.get("state")=="running" else 1)'
  local container
  container=$(phone '/data/local/Droidspaces/bin/droidspaces show --json' |
    python3 -c 'import json,sys; v,=json.load(sys.stdin)["running"]; assert v["name"]=="alpine-ds" and int(v["pid"])>0; print(int(v["pid"]))')
  [[ $container =~ ^[1-9][0-9]*$ ]]
  phone "cat /proc/uptime; for p in $pid $container;do awk '{print \$1, \$22}' /proc/\$p/stat; done"
}
grep -qx NEXT_B_VERIFIED "$dest/fallback.log"
runtime=''
if [[ ${3:-} == --lab-guests ]]; then
  runtime=$4
  [[ $runtime =~ ^/data/local/tmp/chopin618\.[[:alnum:]]{8}$ ]]
  grep -q 'kvm-check.bin: OK' "$dest/stack/vm-test.log"
  grep -q 'ds-check.bin: OK' "$dest/stack/ds-concurrent.log"
  guest_snapshot >"$dest/stack/pm-ident-before.log"
elif [[ ${3:-} == --before-guests ]]; then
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
[[ -n $runtime || -z $(phone 'pidof crosvm || true') ]]
phone 'cat /sys/power/wake_lock | tr " " "\n"' | grep -Fx chopin-lab
phone 'for f in /sys/class/thermal/thermal_zone*; do read t <"$f/type";case "$t" in lvts-*) cat "$f/temp";;esac;done' |
  awk 'NR==1 {ok=1} $1<=0 || $1>=80000 {ok=0} END {exit !(NR==17 && ok)}'
temp=$(phone cat /sys/class/power_supply/battery/temp)
[[ $temp =~ ^[0-9]+$ && $temp -lt 440 && $temp -gt 0 ]]
d=$(phone 'mktemp -d /data/local/tmp/chopin-pm.XXXXXXXX')
[[ $d =~ ^/data/local/tmp/chopin-pm\.[[:alnum:]]{8}$ ]]
printf '%s\n' "$d" >"$dest/pm-private-dir"
adb -s "$ANDROID_SERIAL" push "$exe" "$d/check" >/dev/null
hash=$(sha256sum "$exe" | cut -d' ' -f1)
[[ $(phone "sha256sum $d/check" | cut -d' ' -f1) == "$hash" ]]
if [[ -n $runtime ]]; then
  "$(dirname "$0")/alarm-snapshot.sh" "$dest" before || echo "alarm snapshot unavailable"
fi
snapshot >"$dest/pm-before.log"
# Save PM messages on the phone before waiting for USB re-enumeration.
phone "chmod 700 $d/check; sync; cd $d || exit 2; setsid sh -c '
  ./check --short-chopin-trial
  rc=\$?
  dmesg | grep -E \"PM: (suspend entry|suspend exit|pm_system_irq_wakeup)|Freezing user space|Restarting tasks|[Mm]issing wakeup|chopin s2idle USB2|ip sleep failed|failed to suspend\" | tail -20 >kernel
  echo rc=\$rc
' </dev/null >report 2>&1 &"
sleep 9
for i in {1..8}; do
  if [[ $(phone getprop ro.boot.slot_suffix 2>/dev/null || :) == _a ]]; then
    phone "cat $d/report" >"$dest/pm-return.log"
    grep -q '^rc=' "$dest/pm-return.log" || { sleep 1; continue; }
    snapshot >"$dest/pm-after.log"
    if [[ -n $runtime ]]; then
      guest_snapshot >"$dest/stack/pm-ident-after.log"
    fi
    phone "cat $d/kernel" >"$dest/pm-kernel.log"
    if [[ -n $runtime ]]; then
      "$(dirname "$0")/alarm-snapshot.sh" "$dest" after || echo "alarm snapshot unavailable"
    fi
    phone 'for f in last_failed_dev last_failed_errno last_failed_step;do echo "$f $(cat /sys/power/suspend_stats/$f)";done' >"$dest/pm-fail.log"
    phone "rm -f $d/check $d/report $d/kernel; rmdir $d"
    exit 0
  fi
  sleep 1
done
exit 1
