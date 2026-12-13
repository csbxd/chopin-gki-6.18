#!/bin/bash
set -euo pipefail
kernel=$(realpath -e "${1:?specify uncompressed Image}")
cd "$(dirname "$0")/.."
log=${LOG:-local/qemu.log}
host_cpus=${HOST_CPUS:-2}
[[ $host_cpus =~ ^[1-8]$ ]] || { echo 'HOST_CPUS must be between 1 and 8' >&2; exit 2; }
timeout 100 qemu-system-aarch64 -M virt,gic-version=3,virtualization=on -accel tcg \
 -cpu cortex-a76 -smp "$host_cpus" -m 1536 -nodefaults -display none -serial stdio -no-reboot \
 -kernel "$kernel" -initrd "${INITRD:-local/probe.cpio.gz}" \
 -append "console=ttyAMA0 earlycon=pl011,0x9000000 loglevel=8 printk.devkmsg=on panic=2 kvm-arm.mode=${MODE:-nvhe}" >"$log" 2>&1 || {
 tail -30 "$log"; exit 1;
}
grep -E 'chopin |kvm \[|Kernel panic' "$log"
grep -q 'chopin diagnostic complete' "$log"
grep -q 'KVM guest exit=6 result=42 PASS' "$log"
if [[ ${REQUIRE_PMU:-0} == 1 ]]; then
  grep -q "chopin /kvm-pmu PMU_PASS cpus=$host_cpus" "$log"
  python3 tools/proof.py "$log" "$kernel" --expect pmu_cycle_counter >/dev/null
fi
if [[ ${REQUIRE_IO:-0} == 1 ]]; then
  python3 tools/proof.py "$log" "$kernel" --expect io_pass >/dev/null
fi
if [[ ${KVM_LEVEL_TEST:-0} == 1 ]]; then
  python3 tools/proof.py "$log" "$kernel" --expect io_pass irqfd_level_resample >/dev/null
fi
if [[ ${REQUIRE_DS:-0} == 1 ]]; then
  grep -q 'chopin namespaces exit=0 signal=0' "$log"
  grep -q '"requirements_met":1' "$log"
fi
if [[ ${REQUIRE_ALPINE:-0} == 1 ]]; then
  grep -q 'chopin ds-run ALPINE_IO_42_PASS' "$log"
  for op in start run stop; do grep -q "chopin ds-$op status=0" "$log"; done
fi
if [[ ${REQUIRE_KSU:-0} == 1 ]]; then
  grep -q 'chopin /ksud Kernel Version: 35308' "$log"
  grep -q 'chopin /ksud exit=0 signal=0' "$log"
fi
if [[ ${REQUIRE_GUEST:-0} == 1 ]]; then
  cpus=${GUEST_VCPUS:-1}
  [[ "$cpus" =~ ^[1-8]$ ]] || exit 2
  mask=$(printf '%02x' "$(((1 << cpus) - 1))")
  grep -q "chopin /vm/linux GUEST_CPU_TIMER_MASK=$mask" "$log"
  grep -q "chopin /vm/linux GUEST_AFFINITY_PASS cpus=$cpus parent=0 child=$((cpus-1))" "$log"
  grep -q 'chopin /vm/linux GUEST_TIMER_FORK_42_PASS' "$log"
  grep -q 'chopin /vm/linux guest PSCI shutdown' "$log"
  grep -q 'chopin /vm/linux exit=0 signal=0' "$log"
fi

if [[ ${ANDROID_CGROUPS:-0} == 1 ]]; then
  python3 tools/proof.py "$log" "$kernel" --expect hybrid_pass droidspaces >/dev/null
fi
