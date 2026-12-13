"""Reconcile a long trial's PM, temperature, guest, and transfer receipts."""
import argparse
import json
from pathlib import Path
import re
import subprocess
import sys

tools = Path(__file__).resolve().parent
parser = argparse.ArgumentParser()
for name in ('capture', 'boot', 'image', 'previous'):
    parser.add_argument(name, type=Path)
mode = parser.add_mutually_exclusive_group()
mode.add_argument('--require-continuity', action='store_true')
mode.add_argument('--report-early', action='store_true',
                  help='report verified earlier RTC wakes separately, never as timer passes')
parser.add_argument('--report-log-gap', action='store_true',
                    help='mark a wake with an empty kernel log as unverified')
opt = parser.parse_args()
if opt.report_log_gap and opt.require_continuity:
    parser.error('partial logs cannot pass strict verification')
root = opt.capture


def require(test, msg):
    if not test:
        raise SystemExit(msg)


def read(base, name):
    return (base/name).read_text().strip()


def verify(script, path, *more):
    return json.loads(subprocess.check_output(
        [sys.executable, tools/script, path, opt.boot, opt.image, *more]))


def association(d, phase):
    lines = read(d, 'stack/pm-ident-' + phase + '.log').splitlines()
    require(len(lines) == 3 and all(re.fullmatch(r'[1-9]\d* \d+', x) for x in lines[1:]),
            'invalid guest PID/start tick data')
    return float(lines[0].split()[0]), lines[1:]


def rtc_irq(lines):
    m = re.search(r'^\s*\d+:\s+([0-9 ]+)\s+mt6358-irq\s+64\s+\w+\s+mt6397-rtc\b',
                  '\n'.join(lines), re.M)
    require(m, 'RTC line missing')
    return sum(map(int, m[1].split()))


def verify_cycle(folder, number):
    before, after = [read(folder, f'pm-{x}.log').splitlines() for x in ('before', 'after')]
    require(before[:3] == after[:3] == [display['kernel'], '_a', '1'], 'wrong PM profile')
    pids = before[-3:]
    require(pids == after[-3:] and all(v.isdigit() for v in pids), 'Android process changed')
    require(before[7] == after[7] == 'a3', 'touch did not stay calibrated')
    require(int(before[5]) == number - 1 and int(after[5]) == number, 'missing suspend count')
    first, identity = association(folder, 'before')
    last, current = association(folder, 'after')
    require(identity == current, 'guest process changed')
    status = read(folder, 'pm-return.log')
    m = re.search(r'armed_ms=5000 uptime_ms=(\d+) before=(\d+)\n'
                  r'freeze_bytes=6 errno=0 after=(\d+) elapsed_ms=(\d+) awake_ms=(\d+) fired=([01])\nrc=([01])$', status)
    require(m, 'incomplete timerfd return')
    start, prev, new, elapsed, active, fired, rc = map(int, m.groups())
    passed = fired == 1 and rc == 0 and 3000 < elapsed-active <= elapsed < 6500
    early = fired == 0 and rc == 1 and 0 < elapsed-active <= elapsed < 5000
    require(prev == number-1 and new == number and (passed or (opt.report_early and early)),
            'wake duration, timer or count')
    require(first <= float(before[3].split()[0]) <= start/1000
            < float(after[3].split()[0]) <= last, 'unordered sample')
    usage = [dict(re.findall(r'^cpu([0-7]) (\d+)$', '\n'.join(x), re.M)) for x in (before, after)]
    require(len(usage[0]) == len(usage[1]) == 8 and
            all(int(usage[1][i]) > int(v) for i, v in usage[0].items()), 'idle entry missing')
    kernel = read(folder, 'pm-kernel.log')
    require(rtc_irq(after) > rtc_irq(before), 'RTC counter did not increase')
    markers = all(x in kernel for x in (
        'PM: suspend entry (s2idle)', 'triggered mt6358-irq', 'chopin s2idle USB2 restoring gadget',
        'PM: suspend exit'))
    require(markers or (opt.report_log_gap and not kernel), 'RTC wake incomplete')
    result = dict(number=number, start_ms=start, timekeeping_suspended_ms=elapsed-active,
                  elapsed_ms=elapsed, rtc_wake=True if markers else None,
                  all_cpus=True, same_guest_processes=True)
    if not markers:
        result.update(kernel_log_missing=True, rtc_irq_delta=rtc_irq(after)-rtc_irq(before))
    if opt.report_early:
        result['trial_timer_passed'] = passed
    if (folder/'alarm-before.log').is_file():
        before_alarm = read(folder,'alarm-before.log')
        after_alarm = read(folder,'alarm-after.log')
        def wake_ms(data, label):
            match = re.search(r'^  '+label+r': [^=\n]+ = (\d+) = ',data,re.M)
            return int(match[1]) if match else None
        nxt = wake_ms(before_alarm, 'Next wakeup alarm')
        last_wake = wake_ms(after_alarm, 'Last wakeup')
        result['android_alarm'] = dict(
            next_framework_wake_delta_ms=nxt-start if nxt is not None else None,
            last_wake_minus_resume_ms=last_wake-start-elapsed if last_wake is not None else None,
            retried_busy='alarmtimer busy, retry once after pending alarm' in status)
    path = root/f'rtc-end-{number}.txt'
    if path.is_file():
        trace = path.read_text()
        events = re.findall(r'(\d+\.\d+) alarmtimer_suspend: alarmtimer type:BOOTTIME expires:(\d+)',trace)
        selected = [(float(t)*1000, int(ns)/1e6) for t, ns in events
                    if start <= float(t)*1000 <= start + active + 5]
        if len(selected) == 1:
            entered, deadline = selected[0]
            delta = deadline-(start+5000)
            result['alarmtimer'] = dict(
                selected_minus_test_ms=round(delta, 3),
                selected_test_deadline=abs(delta)<2,
                kernel_delay_ms=round(deadline-entered, 3),
                rtc_programmed=bool(re.search(r'rtc_set_alarm: UTC \(\d+\) \(0\)', trace)),
                rtc_fired=bool(re.search(r'rtc_timer_fired: RTC .*expires:', trace)))
        else:
            result['alarmtimer'] = dict(matched_suspend_events=len(selected))
    if number > 1:
        mem = json.loads(read(folder, 'memory-result.json'))
        require(mem == {'bytes_each': 33554432, 'vm': True, 'ds': True}, 'memory mismatch')
        ready = json.loads(read(folder, 'memory-ready.json'))
        require(set(ready) == {'vm', 'ds'} and len(set(ready.values())) == 2 and
                all(re.fullmatch(r'\d+ [0-9a-f]{64}', v) for v in ready.values()), 'memory setup')
        final = folder/'memory-after.json'
        if final.exists() or opt.require_continuity:
            require(final.is_file() and json.loads(final.read_text()) == ready,
                    'independent PID and hash comparison failed')
            result['saved_digest_pair_match'] = True
        else:
            result['saved_digest_pair_match'] = None
        network = json.loads(read(folder, 'net.json'))
        require(network == [dict(initiator=i, receiver=r, tcp_bytes_each_way=262144,
            udp_bytes_each_way=1200, full_payload_verified=True, ping_received=2)
            for i,r in [('vm','ds'),('ds','vm')]], 'transfer incomplete')
        require(last < float(read(folder, 'complete')) < display['usb_last_uptime_s'], 'transfer order')
        result.update(memory_bytes_per_guest=mem['bytes_each'], digest_verified=True)
    return result, identity, pids


display = verify('display-proof.py', root, '--previous-pstore', opt.previous)
require(display['usb_last_uptime_s'] >= 360 and display['suspend_success_count'] == 3 and
        display['shell_reboot_logged'] and display['watchdog_same_process'] and
        not display['hot_stop'] and display['guest_pmu_after_pm'], 'incomplete long trial')
require('timeout_period 420' in read(root, 'extended.log'), 'missing bound')
from chopin_thermal import SOURCE_LIMITS, verified_samples
policy = read(root, "guard-start.log").splitlines()
if SOURCE_LIMITS in policy:
    samples = [row[:3] for row in verified_samples(read(root, 'guard-end.log'))]
    max_chip, max_cell = 84000, 500
else:
    updated = "limits lvts_mC=84000 battery_dC=430" in policy
    max_chip, max_cell = (84000, 430) if updated else (80000, 420)
    samples = [tuple(map(float, m)) for m in re.findall(r'^(\d+\.\d+) (\d+) (\d+)$',
                                                       read(root, 'guard-end.log'), re.M)]
require(len(samples) >= 270 and samples[0][0] < 60 and samples[-1][0] >= 355 and
        all(0 < y[0]-x[0] < 10 for x,y in zip(samples,samples[1:])) and
        all(0 < chip < max_chip and 0 < pack < max_cell for _,chip,pack in samples), 'guard gap or limit')
second = root/'late' if (root/'late').is_dir() else root
apps = [verify('android-proof.py', p/'stack') for p in dict.fromkeys([root,second])]
require(all(a['boot_sha256'] == display['boot_sha256'] and a['ds_passed'] == a['ds_checks'] == 35
            and a['both_stopped'] and a['network']['exact_bytes'] and a['concurrent']
            for a in apps), 'guest trial mismatch')
cycles, guests, services = zip(*(verify_cycle(f, i+1) for i, f in
                              enumerate((root, second/'cycle-2', second/'cycle-3'))))
require(services[0] == services[1] == services[2] and guests[1] == guests[2], 'restart')
continuous = guests[0] == guests[1] and len(apps) == 1
if opt.require_continuity:
    require(continuous, 'guests did not span all cycles')
extra = {}
if opt.report_early:
    require(any(not c['trial_timer_passed'] for c in cycles), 'no early wake')
    extra = dict(all_timers_passed=False, trial_timer_passes=sum(c['trial_timer_passed'] for c in cycles))
if opt.report_log_gap:
    require(any(c.get('kernel_log_missing') for c in cycles), 'no kernel log gap')
    extra['kernel_evidence_complete'] = False
print(json.dumps(dict(**extra, image_sha256=display['image_sha256'], boot_sha256=display['boot_sha256'],
    uptime_s=display['usb_last_uptime_s'], same_android_processes=True, cycles=cycles,
    guest_launches=len(apps), continuous_across_all_cycles=continuous, same_guests_last_two=True,
    verified_network_rounds=len(apps)+2, on_device_temperature_samples=len(samples),
    maximum_temperature_gap_s=round(max(y[0]-x[0] for x,y in zip(samples,samples[1:])),2)),
    indent=2))
