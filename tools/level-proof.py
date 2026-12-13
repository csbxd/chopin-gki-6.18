"""Compare virtual SPI33 resampling on control and trial; report aggregates only."""
import argparse
import json
from pathlib import Path
import re

def check(test, why):
    if not test:
        raise SystemExit(why)


def parse(path, phase):
    header, *tests = path.read_text().split('\ntest ')
    direct, split, release, slot, selinux, up, count = header.splitlines()
    hashes = dict(t.split() for t in (direct, split))
    check(list(hashes) == ['direct','split'] and len(set(hashes.values())) == 2 and
          all(re.fullmatch('[a-f0-9]{64}', v) for v in hashes.values()), 'test hashes')
    control = phase == 'control'
    check(selinux == 'Enforcing' and slot == ('_b' if control else '_a') and
          release.startswith('4.14.' if control else '6.18.67-android17-6-'), 'wrong system')
    if not control:
        check(count == ('0' if phase == 'before' else '3'), 'suspend count')
    check(len(tests) == 16, 'test count')
    result = dict(start_s=float(up.split()[0]), end_s=float(tests[-1].splitlines()[-1].split()[0]))
    check(0 < result['end_s']-result['start_s'] < 18, 'invalid time range')
    for n, test in enumerate(tests):
        style = 'direct' if n < 8 else 'split'
        cpu = n % 8
        check(test.splitlines()[0] == f'{style} {1 << cpu:x}', 'wrong affinity mask or order')
        outcomes = result.setdefault(style, dict(passed=[], missing_resample=[]))
        check('CAP IRQFD_RESAMPLE 1\n' in test and 'IRQFD_SPI32_PENDING_CLEAR_PASS\n' in test
              and 'IOEVENTFD_MATCH_DEASSIGN_PASS\n' in test and 'DIRTY_LOG_REPROTECT_PASS\n' in test,
              'missing capabilities or edge IRQ baseline')
        tail = test.split('IOEVENTFD_MATCH_DEASSIGN_PASS\n')[1]
        exits = re.findall(r'^MMIO addr=40000 data=(\w+)$', tail, re.M)
        check(f'LEVEL_CPU before={cpu}\n' in tail, 'wrong running CPU')
        polls = re.findall(r'LEVEL_CPU round=(\d+) cpu=(\d+) poll=(-?\d+)', tail)
        rc, = re.findall(r'^rc=(\d+)$', tail, re.M)
        seq = ['21','3ff'] if style == 'direct' else ['21','0','3ff']
        if (control and style == 'split' and rc == '1' and exits == ['2','21','0']
                and polls == [('1', str(cpu), '0')] and 'LEVEL_SPI33' not in tail):
            outcomes['missing_resample'].append(cpu)
            continue
        check(polls == [(str(i), str(cpu), '1') for i in (1,2)] and
              exits == ['2'] + seq*2 + ['3ff'] and 'FAIL' not in test and
              'IRQFD_LEVEL_RESAMPLE_DEASSIGN_PASS\n' in tail and
              re.findall('LEVEL_SPI33 round=(.) resample=1 idle=1023', tail) == ['1','2'],
              f'incomplete IRQ test {phase}/{style}/{cpu}')
        # A missing vhost device returns 2 separately from the irqfd checks.
        devices = re.findall(r'^VHOST /dev/vhost-(?:net|vsock) negotiation=(\d)', test, re.M)
        check(len(devices) == 2 and ((rc == '0' and devices == ['1','1']) or
              (control and rc == '2' and '0' in devices)), 'unexpected test exit')
        outcomes['passed'].append(cpu)
    return result, hashes


parser = argparse.ArgumentParser()
parser.add_argument('control', type=Path)
parser.add_argument('trial', type=Path, nargs='?')
args = parser.parse_args()
report = {}
report['control'], hashes = parse(args.control/'level-control.log', 'control')
report['binary_sha256'] = hashes
if args.trial:
    for phase in ('before', 'after'):
        report[phase], active = parse(args.trial/f'level-{phase}.log', phase)
        check(active == hashes, 'mismatched executable')
    check(report['before']['end_s'] < report['after']['start_s'], 'out of order')
print(json.dumps(report, indent=2))
