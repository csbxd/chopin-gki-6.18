"""Test a trusted locally compiled guest on a separate ARM KVM build host."""
import hashlib
import json
import os
from pathlib import Path
import platform
import subprocess
import sys
import tempfile

image = Path(sys.argv[1]).resolve(strict=True)
if platform.machine() != 'aarch64' or not os.access('/dev/kvm', os.R_OK | os.W_OK):
    raise SystemExit('Requires local ARM64 KVM')
script = Path(__file__).resolve().with_name('guest-ram.sh')
report = dict(platform='Separate ARM64 development host, native /dev/kvm',
              host_release=platform.release().split('-')[0],
              guest_sha256=hashlib.sha256(image.read_bytes()).hexdigest(), runs=[])
with tempfile.TemporaryDirectory(prefix='chopin-kvm-') as tmp:
    vm = Path(tmp)
    (vm/'Image').symlink_to(image)
    for n in range(1, 9):
        env = dict(os.environ, GUEST_VCPUS=str(n), GUEST_OUT=str(vm))
        subprocess.run([script], env=env, check=True)
        result = subprocess.run([vm/'linux'], cwd=vm, capture_output=True,
                                text=True, check=True, timeout=25)
        mask = format((1 << n) - 1, '02x')
        markers = [f'GUEST_CPU_TIMER_MASK={mask}',
                   f'GUEST_AFFINITY_PASS cpus={n} parent=0 child={n-1}',
                   'GUEST_TIMER_FORK_42_PASS 6.18.67+', 'guest PSCI shutdown']
        if not all(x in result.stdout.splitlines() for x in markers):
            raise SystemExit(f'Incomplete evidence for {n} vCPUs')
        report['runs'].append(dict(vcpus=n, timer_mask=mask, affinity=True,
                                   fork_exit=42, psci_shutdown=True))
print(json.dumps(report, indent=2))
