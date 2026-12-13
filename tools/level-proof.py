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
        check(count == ('3' if phase == 'after' else '0'), 'suspend count')
        if phase == 'sustained':
            check(float(up.split()[0]) > 500, 'session before old expiry')
    check(len(tests) == 16, 'test count')
    result = dict(start_s=float(up.split()[0]), end_s=float(tests[-1].splitlines()[-1].split()[0]))
    check(0 < result['end_s']-result['start_s'] < 18, 'invalid time range')
    for n, test in enumerate(tests):
        style = 'direct' if n < 8 else 'split'
        cpu = n % 8
        check(test.splitlines()[0] == f'{style} {1 << cpu:x}', 'wrong affinity mask or order')
        outcomes = result.setdefault(style, dict(passed=[], missing_resample=[]))
        if args.report_incomplete and not control and 'LEVEL_CPU before=' not in test:
            rc, = re.findall(r'^rc=(\d+)$', test, re.M)
            if rc == '137':
                reason = 'terminated_before_level_test'
            elif rc == '1' and '*(volatile uint32_t *)(mem + 2 * page) == 65' in test:
                reason = 'second_shared_word_mismatch'
            else:
                raise SystemExit('unrecognized pretest failure')
            outcomes.setdefault('incomplete', []).append(
                dict(requested_cpu=cpu, exit_code=int(rc), reason=reason))
            continue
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
parser.add_argument('--awake-host', action='store_true',
                    help='compare two active VM host runs without manually suspending Android')
parser.add_argument('--report-incomplete', action='store_true',
                    help='allow explicitly classified pretest failures, never count them as passes')
args = parser.parse_args()
report = {}
report['control'], hashes = parse(args.control/'level-control.log', 'control')
report['binary_sha256'] = hashes
if args.trial:
    late = 'sustained' if args.awake_host else 'after'
    for phase in ('before', late):
        report[phase], active = parse(args.trial/f'level-{phase}.log', phase)
        check(active == hashes, 'mismatched executable')
    check(report['before']['end_s'] < report[late]['start_s'], 'out of order')
    if args.awake_host:
        check(not args.report_incomplete and not (args.trial/'cache-pair.log').exists(),
              'unexpected diagnostic profile')
        check('HOST_ACTIVE_NEXT_B' in (args.trial/'activation').read_text().splitlines() and
              report['before']['end_s'] < 360, 'host activation or baseline missing')
    if args.report_incomplete:
        check(any('incomplete' in report[phase][style] for phase in ('before','after')
                  for style in ('direct','split')), 'no pretest failures')
        report['all_trials_passed'] = False
        retries = []
        for path in sorted(args.trial.glob('recheck-*.log')):
            header, *runs = path.read_text().split('\ntarget=')
            check(header.splitlines()[1].split()[0] == hashes['direct'], 'recheck hash')
            cpus = []
            for run in runs:
                mask = int(run.splitlines()[0], 16)
                check(mask in [1 << i for i in range(8)], 'recheck mask')
                cpu = mask.bit_length()-1
                check('rc=0' in run.splitlines() and f'LEVEL_CPU before={cpu}\n' in run and
                      'IRQFD_LEVEL_RESAMPLE_DEASSIGN_PASS\n' in run and
                      re.findall(r'LEVEL_CPU round=(\d) cpu=(\d) poll=(\d)', run)
                      == [('1', str(cpu), '1'),('2', str(cpu), '1')], 'recheck failed')
                cpus.append(cpu)
            retries.append(dict(direct_passes=cpus, start_s=float(header.split()[0]),
                                end_s=float(runs[-1].splitlines()[-1].split()[0])))
        report['separate_rechecks'] = retries
    if (args.trial/'cache-pair.log').is_file():
        header, *runs = (args.trial/'cache-pair.log').read_text().split('\ncase ')
        pair = dict(row.split() for row in header.splitlines()[:2])
        check(pair.get('original') == hashes['direct'] and
              re.fullmatch('[a-f0-9]{64}', pair['sync_read']) and
              pair['original'] != pair['sync_read'], 'cache test hashes')
        check([run.splitlines()[0] for run in runs] ==
              ['original','sync_read','sync_read','original']*6, 'cache pair order')
        start = float(header.splitlines()[2].split()[0])
        end = float(runs[-1].splitlines()[-1].split()[0])
        check(report['before']['end_s'] < start < end < report['after']['start_s'],
              'cache pair window')
        outcomes = {k:dict(passed=0, second_shared_word_mismatch=0) for k in pair}
        for run in runs:
            kind = run.splitlines()[0]
            rc, = re.findall(r'^rc=(\d+)$', run, re.M)
            check('IRQFD_SPI32_PENDING_CLEAR_PASS\n' in run, 'missing IRQ baseline')
            if rc == '1' and '*(volatile uint32_t *)(mem + 2 * page) == 65' in run:
                outcomes[kind]['second_shared_word_mismatch'] += 1
                continue
            check(rc == '0' and 'LEVEL_CPU before=7\n' in run and
                  'IRQFD_LEVEL_RESAMPLE_DEASSIGN_PASS\n' in run and
                  'DIRTY_LOG_REPROTECT_PASS\n' in run and
                  re.findall(r'^LEVEL_CPU round=(\d) cpu=7 poll=1$',run,re.M) == ['1','2'],
                  'unclassified cache pair failure')
            outcomes[kind]['passed'] += 1
        report['readback_comparison'] = dict(
            requested_cpu=7, hashes=pair, results=outcomes, window_s=[start,end])
        if (args.trial/'with-sync/level-after.log').is_file():
            followup, checksums = parse(args.trial/'with-sync/level-after.log', 'after')
            check(checksums['direct'] == pair['sync_read'] and
                  followup['start_s'] > report['after']['end_s'] and
                  all(followup[k]['passed'] == list(range(8)) for k in ('direct','split')),
                  'incomplete synchronized repeat')
            report['readback_repeat'] = dict(binary_sha256=checksums, **followup)
print(json.dumps(report, indent=2))
