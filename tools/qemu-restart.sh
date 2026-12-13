#!/bin/bash
# Confirm that a trial kernel restarts even when PID 1 never requests it.
set -euo pipefail
kernel=$(realpath -e "${1:?pass a trial Image}")
cd "$(dirname "$0")/.."
grep -aq 'chopin: Android lab trial finished' "$kernel" || {
    echo "This kernel lacks the lab timer" >&2
    exit 1
}
mkdir -p local
d=$(mktemp -d "$PWD/local/idle.XXXXXXXX")
log=${LOG:-"$d/console.log"}
if [[ -z "${CC:-}" && "$(uname -m)" == aarch64 ]]; then CC=gcc; fi
"${CC:-aarch64-linux-gnu-gcc}" -march=armv8-a -static -Os -s -Wall -Werror test/idle.c -o "$d/init"
(cd "$d"; echo init | cpio -o -H newc -R 0:0 --reproducible | gzip -n > ramdisk.gz)
timeout 110 qemu-system-aarch64 -M virt,gic-version=3,virtualization=on -accel tcg \
  -cpu cortex-a76 -smp 2 -m 1536 -nodefaults -display none -serial stdio -no-reboot \
  -kernel "$kernel" -initrd "$d/ramdisk.gz" \
  -append "console=ttyAMA0 earlycon=pl011,0x9000000 loglevel=8 kvm-arm.mode=nvhe" >"$log" 2>&1
python3 - "$log" <<'PY'
import re
import sys
from pathlib import Path

text = Path(sys.argv[1]).read_text(errors="replace")
if "Kernel panic" in text or "Oops:" in text:
    sys.exit("kernel error")
stamps = []
pos = 0
for event in ("chopin: single Android lab boot", "chopin: idle userspace reached",
              "chopin: Android lab trial finished", "reboot: Restarting system"):
    i = text.find(event, pos)
    if i < 0:
        sys.exit("missing: " + event)
    pos = i + len(event)
    if "idle userspace" not in event:
        line = text[text.rfind("\n", 0, i)+1:i]
        stamps.append(float(re.search(r'\[\s*(\d+\.\d+)\]', line)[1]))
    print(event)
delay = stamps[1] - stamps[0]
if not 59 <= delay <= 64 or not 0 <= stamps[2] - stamps[1] <= 5:
    sys.exit("unexpected timing")
print(f"trial timer {delay:.3f}s, shutdown {stamps[2]-stamps[1]:.3f}s")
PY
