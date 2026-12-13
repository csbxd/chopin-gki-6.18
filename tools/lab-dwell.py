"""Two further suspend cycles on a running, monitored, isolated Android lab."""
import argparse
import base64
from concurrent.futures import ThreadPoolExecutor
import json
import os
from pathlib import Path
import re
import secrets
import shlex
import subprocess as sp
import sys
import time

ROOT = Path(__file__).resolve().parent
SIZE = 32 * 1024 * 1024
WORKER = """import hashlib,os,time
from pathlib import Path
os.chdir({folder!r})
x=os.urandom({size})
def digest():
 return hashlib.sha256(x).hexdigest()
def save(name):
 Path(name+'.new').write_text(str(os.getpid())+' '+digest())
 os.replace(name+'.new',name)
save('ready')
for i in range({ticks}):
 if Path('check').exists():
  save('receipt')
  break
 time.sleep(.1)
"""


def capture(cmd, timeout=8):
    return sp.check_output(cmd, env=dict(os.environ, WAIT='6'), text=True,
                           timeout=timeout).strip()


def shell(command):
    return capture(['adb', '-s', os.environ['ANDROID_SERIAL'], 'shell', '-T', command])


def guest(helper, command):
    return capture([*helper, command])


def start(helper, folder, *, ticks=450):
    if not isinstance(ticks,int) or not 1 <= ticks <= 6000:
        raise ValueError('invalid memory test window')
    code = WORKER.format(folder=folder, size=SIZE, ticks=ticks).encode()
    arg = shlex.quote("import base64;exec(base64.b64decode('" + base64.b64encode(code).decode() + "'))")
    cmd = (f'umask 077; mkdir {folder} && cd {folder} || exit 1; '
           f'nohup python3 -c {arg} </dev/null >worker.log 2>&1 & '
           'for i in $(seq 1 40); do if [ -s ready ]; then cat ready; echo; exit 0; fi; sleep .1; done; exit 1')
    data = guest(helper, "( " + cmd + " )")
    if not re.fullmatch(r'\d+ [a-f0-9]{64}', data):
        raise RuntimeError('No memory worker receipt')
    return data


def finish(helper, folder):
    cmd = (f'cd {folder} || exit 1; touch check; '
           'for i in $(seq 1 40); do if [ -s receipt ]; then cat receipt; echo; exit 0; fi; sleep .1; done; exit 1')
    after = guest(helper, "( " + cmd + " )")
    return after


def cleanup(helper, folder):
    if not re.fullmatch(r'/tmp/chopin-dwell-[0-9a-f]{20}', folder):
        raise ValueError('wrong scratch path')
    # Keep the serial console in its original directory and verify removal.
    guest(helper, f'( d={folder}; test ! -L "$d" || exit 1; '
          'test -d "$d" || exit 0; '
          '( cd "$d" && touch check && sleep .3 && '
          'rm -f ready ready.new receipt receipt.new worker.log check ) && '
          'rmdir "$d" && test ! -e "$d" )')


def uptime():
    return float(shell('cat /proc/uptime').split()[0])


def wait_window(target):
    until = time.monotonic() + 130
    while time.monotonic() < until:
        if shell('getprop ro.boot.slot_suffix') != '_a':
            raise RuntimeError('control boot returned')
        now = uptime()
        if now > target + 25:
            raise RuntimeError('missed supervised time window')
        if now >= target:
            return
        time.sleep(min(5, target - now))
    raise RuntimeError('clock not advancing')


def cycle(a, idx, target):
    dest = a.capture / f'cycle-{idx}'
    (dest/'stack').mkdir(parents=True, exist_ok=False)
    for name in ('fallback.log', 'stack/vm-test.log', 'stack/ds-concurrent.log'):
        (dest/name).write_bytes((a.capture/name).read_bytes())
    wait_window(target)
    if shell('getprop init.svc.watchdogd') != 'running' or shell('getprop sys.boot_completed') != '1':
        raise RuntimeError('incomplete boot or no watchdog')
    helpers = {'vm': [sys.executable, a.console], 'ds': [a.container]}
    folders = {key: '/tmp/chopin-dwell-' + secrets.token_hex(10) for key in helpers}
    checks = {}
    def scan(phase):
        with (a.capture/f'scan-{idx+3}{phase}.log').open('x') as f:
            sp.run(['bash', ROOT/'scanout-check.sh'], check=True, stdout=f, timeout=9)
    scan('a')
    with ThreadPoolExecutor(max_workers=2) as pool:
        try:
            first = {k: pool.submit(start, h, folders[k]) for k, h in helpers.items()}
            receipts = {k: v.result() for k, v in first.items()}
            (dest/'memory-ready.json').write_text(json.dumps(receipts))
            with (dest/'helper.log').open('x') as f:
                sp.run(['bash', ROOT/'sleep-trial.sh', dest, a.exe, '--lab-guests', a.runtime],
                       stdout=f, stderr=sp.STDOUT, timeout=40, check=True)
            outcome = (dest/'pm-return.log').read_text()
            # Another legitimate RTC alarm can wake Android before our timerfd.
            # Keep testing both guests and preserve the early return as such.
            if 'rc=0' not in outcome.splitlines():
                if not re.search(r'freeze_bytes=6 errno=0 after=\d+ ', outcome):
                    raise RuntimeError('host did not enter sleep')
                print('early wake', idx, flush=True)
            results = {k: pool.submit(finish, h, folders[k]) for k,h in helpers.items()}
            final = {k: v.result() for k, v in results.items()}
            (dest/'memory-after.json').write_text(json.dumps(final))
            checks = {k: v == receipts[k] for k, v in final.items()}
            if not all(checks.values()):
                raise RuntimeError('guest process or memory digest changed')
            (dest/'memory-result.json').write_text(json.dumps(dict(bytes_each=SIZE, **checks)))
        finally:
            for k, h in helpers.items():
                try:
                    cleanup(h, folders[k])
                except (sp.SubprocessError, OSError):
                    print('temporary worker cleanup unconfirmed', k, file=sys.stderr)
    scan('b')
    with (dest/'net.json').open('x') as f:
        sp.run([sys.executable, ROOT/'lab-network.py', '--console', a.console,
                '--container', a.container], check=True, timeout=32, stdout=f)
    (dest/'complete').write_text(str(uptime()))
    print('completed', idx, flush=True)


if __name__ == '__main__':
    p = argparse.ArgumentParser()
    p.add_argument('capture', type=Path)
    p.add_argument('runtime')
    for name in ('exe', 'console', 'container'):
        p.add_argument('--' + name, type=Path, required=True)
    a = p.parse_args()
    if not re.fullmatch('/data/local/tmp/chopin618[.][A-Za-z0-9]{8}', a.runtime):
        raise SystemExit('isolated lab directory required')
    if (shell('getprop ro.product.device') != 'chopin' or
        shell('getprop ro.boot.slot_suffix') != '_a' or
        not shell('uname -r').startswith('6.18.67-android17-6-') or
        'timeout_period 420' not in shell('cat /system/etc/init/bootanim.rc') or
        'NEXT_B_VERIFIED' not in (a.capture/'fallback.log').read_text().splitlines() or
        'guard started' not in (a.capture/'guard-start.log').read_text().splitlines()):
        raise SystemExit('not in the supervised extended profile')
    for number, when in [(2, 185), (3, 280)]:
        cycle(a, number, when)
