"""Cross-check the Android run, both vsock endpoints and repeated I/O samples."""
import argparse
import hashlib
import json
from pathlib import Path
import re

ap = argparse.ArgumentParser()
ap.add_argument('capture', type=Path)
ap.add_argument('guest', type=Path)
ap.add_argument('android_report', type=Path)
args = ap.parse_args()

def check(ok, text):
    if not ok:
        raise SystemExit(text)

def read(name):
    return (args.capture / name).read_text(errors='replace')

boot = json.loads(args.android_report.read_text())
check(boot['framework_boot_complete'] and boot['selinux']=='Enforcing', 'incomplete Android boot')
check(boot['control_boot_completed_observed'], 'no return to B')
check(boot['kernel'] in read('kvm-io.log').splitlines(), 'different Android release')
check(boot['kernel'] in read('android-check.log').splitlines(), 'missing Android identity')
check('ISOLATED_RUNTIME' in read('runtime.log').splitlines(), 'not a separate test runtime')
check('NEXT_B_VERIFIED' in read('fallback.log').splitlines(), 'trial guard not confirmed')
vsock = read('vsock.log')
check(all(x in vsock.splitlines() for x in [
    'Image: OK','ram.gz: OK','vsock: OK','VSOCK_READY','VSOCK_HOST_131072_PASS',
    'VSOCK_GUEST_131072_PASS','crosvm_exit=0 host_exit=0']), 'incomplete transfer')
check('Linux version 6.18.67+' in vsock and 'system shutdown event on vcpu' in vsock,
      'missing guest identity or guest shutdown')
sums = dict(reversed(line.split()) for line in (args.guest/'sums').read_text().splitlines())
for name in ('Image','ram.gz','vsock'):
    check(hashlib.sha256((args.guest/name).read_bytes()).hexdigest()==sums[name], 'guest mismatch')

def runs(name):
    text = read(name)
    batches = text.split('VHOST /dev/vhost-net ')[1:]
    check(len(batches)>0 and len(batches) == text.count('VHOST /dev/vhost-vsock '),
          'incomplete or mismatched run counts')
    for batch in batches:
        check(batch.startswith('negotiation=1 errno=0\n'), 'vhost-net negotiation failed')
        check('VHOST /dev/vhost-vsock negotiation=1 errno=0' in batch.splitlines(), 'vsock negotiation failed')
        if 'TEST_FAILED' in batch:
            check('== 65 errno=0' in batch and 'IRQFD_SPI32_PENDING_CLEAR_PASS' in batch and
                  batch.count('TEST_FAILED')==1 and batch.count('FAIL line=')==1,
                  'unexpected control failure')
            yield False
            continue
        check('FAIL' not in batch and all(m in batch.splitlines() for m in [
            'IRQFD_SPI32_PENDING_CLEAR_PASS','DIRTY_LOG_REPROTECT_PASS','IOEVENTFD_MATCH_DEASSIGN_PASS']),
            'missing exit checks')
        check(re.findall(r'DIRTY mask=([a-f0-9]+)',batch)==['0','2','0','2','0','4','0'],
              'unexpected dirty page sequence')
        check(re.findall(r'MMIO addr=40000 data=(\w+)',batch)==['0','2a','1','0','41'],
              'guest reports out of order')
        check(re.findall(r'MMIO addr=50000 data=(\w+)',batch)==['4d','2a'], 'doorbell mismatch')
        yield True

control = list(runs('dsb.log'))
a, b = list(runs('v2.log')), list(runs('repeat.log'))
check(len(a)==20 and len(b)==80, 'unexpected batch sizes')
result = a + b
check(len(result)==100 and all(result) and len(control)==25, 'incomplete hardware runs')
caps = dict((k, int(v)) for k,v in re.findall(r'^CAP ([A-Z0-9_]+) (\d+)$',read('v2.log'),re.M))
print(json.dumps(dict(kernel=boot['kernel'], boot_sha256=boot['boot_sha256'],
    image_sha256=boot['image_sha256'], guest_sha256=sums['Image'],
    host='chopin Android', transport='DroidVM crosvm, KVM, vhost-vsock, virtio PCI',
    vsock_payload_bytes_each_way=131072, vsock_guest_and_host_verified=True,
    pci_ack_warnings=vsock.count('invalid ack_features'), guest_shutdown=True,
    barrier_only=dict(attempts=len(control), readback_failures=control.count(False)),
    cache_maintenance=dict(attempts=len(result), passes=sum(result)),
    dirty_log_masks=[0,2,0,2,0,4,0], irqfd_pending_cleared=True, ioeventfd_match_deassign=True,
    vhost_net_negotiated=True, vhost_vsock_negotiated=True, capabilities=caps),indent=2))
