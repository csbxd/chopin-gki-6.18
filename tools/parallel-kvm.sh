#!/usr/bin/env bash
# Boot the already verified local eight-vCPU guest on a second KVM VM.
set -euo pipefail
umask 077
: "${ANDROID_SERIAL:?select chopin}"
capture=$1
guest=$2
[[ $guest =~ ^/data/local/tmp/chopin-kvm\.[[:alnum:]]{8}$ ]]
grep -qx NEXT_B_VERIFIED "$capture/fallback.log"
grep -q 'kvm-check.bin: OK' "$capture/stack/vm-test.log"
test -s "$capture/stack/net.json"
phone() { timeout 12 adb -s "$ANDROID_SERIAL" shell -T "$@"; }
[[ $(phone getprop ro.boot.slot_suffix) == _a && $(phone getprop ro.product.device) == chopin ]]
[[ $(phone uname -r) == 6.18.67-android17-6-* && $(phone getenforce) == Enforcing ]]
[[ $(phone getprop init.svc.watchdogd) == running ]]
[[ $(phone cat /sys/power/suspend_stats/success) == 1 ]]
cell=$(phone cat /sys/class/power_supply/battery/temp)
[[ $cell =~ ^[0-9]+$ && $cell -lt 420 && $cell -gt 0 ]]
read -r vm birth < <(sed -n '2p' "$capture/stack/pm-ident-after.log")
read -r ds born < <(sed -n '3p' "$capture/stack/pm-ident-after.log")
for n in "$vm" "$ds" "$birth" "$born";do [[ $n =~ ^[1-9][0-9]*$ ]];done
snapshot(){
  [[ $(phone pidof crosvm) == "$vm" ]]
  phone "cat /proc/uptime;for p in $vm $ds;do awk '{print \$1, \$22}' /proc/\$p/stat;done
    ls -l /proc/$vm/fd |grep -o 'anon_inode:kvm-[a-z]*'|sort"
}
snapshot >"$capture/concurrent-before.log"
phone "cd $guest && sha256sum -c sums && uname -r && getenforce && timeout 7 ./linux" >"$capture/concurrent-eight.log" 2>&1
snapshot >"$capture/concurrent-after.log"
diff <(tail -n+2 "$capture/concurrent-before.log") <(tail -n+2 "$capture/concurrent-after.log")
grep -E 'requested=|^GUEST_|^guest PSCI shutdown' "$capture/concurrent-eight.log"
