"""Check all guest sizes and both KVM modes against the QEMU console records."""
from pathlib import Path
import json
import subprocess
import sys

image = Path(sys.argv[1])
base = Path(sys.argv[2])
proof = Path(__file__).with_name('proof.py')
report = dict(platform='QEMU virt, Cortex-A76, TCG, 2 host CPUs', physical_device=False)
rows = []
for size in range(1, 9):
    for key, mode in [('nvhe', 'Hyp nVHE'), ('protected', 'Protected hVHE')]:
        log = base / f'guest-{size}-{key}.log'
        r = json.loads(subprocess.check_output([
            sys.executable, proof, log, image, '--expect', 'every_vcpu', 'kvm', 'io_pass',
            'namespaces', 'droidspaces', 'alpine', 'alpine_stopped', 'ksud']))
        if (r['mode'] != mode or r['requested_vcpus'] != size or r['native_chopin'] or
                r['ds_checks'] != 35 or r['ksud'] != '35308' or r['warnings'] or
                'chopin /ksud exit=0 signal=0' not in log.read_text(errors='replace')):
            raise SystemExit(f'Verification failed for {log.name}')
        for field in ('release', 'kernel_sha256', 'ds_checks', 'ksud'):
            if report.setdefault(field, r[field]) != r[field]:
                raise SystemExit('Inconsistent runs')
        rows.append({field:r[field] for field in (
            'mode', 'requested_vcpus', 'timer_mask', 'every_vcpu', 'guest_shutdown', 'io_pass',
            'pkvm_iommu_error', 'alpine', 'alpine_stopped')})
report['runs'] = rows
print(json.dumps(report, indent=2))
