"""Pause and resume Alpine-KVM while checking container liveness."""
import argparse
import json
import os
from pathlib import Path
import re
import subprocess
import time

ap = argparse.ArgumentParser()
ap.add_argument('runtime', help='test copy, or installed for the active guarded host')
ap.add_argument('container', type=Path, help='trusted local container command helper')
args = ap.parse_args()
installed = args.runtime == 'installed'
if installed:
    args.runtime = '/data/data/cn.classfun.droidvm'
elif not re.fullmatch('/data/local/tmp/chopin618[.][A-Za-z0-9]{8}', args.runtime):
    raise SystemExit('unexpected lab runtime')
serial = os.environ['ANDROID_SERIAL']
vm = args.runtime + '/bin/droidvm'
name = 'Alpine-KVM'

def shell(*command):
    return subprocess.check_output(['adb', '-s', serial, 'shell', '-T', *command],
                                   text=True, timeout=5).strip()

def state():
    row = json.loads(shell(vm, 'status', name))
    if not row.get('success') or not re.fullmatch(r'[0-9a-f-]{36}', row.get('vm_id','')):
        raise RuntimeError('no VM status')
    return row['vm_id'], row['state'].lower()

def running_pid():
    pid = shell('pidof', 'crosvm')
    if not pid.isdigit():
        raise RuntimeError('expected a single crosvm process')
    return pid

if shell('getprop', 'ro.product.device') != 'chopin' or shell('getprop','ro.boot.slot_suffix') != '_a':
    raise SystemExit('wrong board or slot')
if not shell('uname', '-r').startswith('6.18.') or shell('getprop', 'sys.boot_completed') != '1':
    raise SystemExit('not in the running 6.18 trial')
if installed:
    if (not shell('cat','/sys/firmware/chopin_session').startswith('active=1 stopping=0 ') or
            shell('readlink','/proc/'+running_pid()+'/exe') != args.runtime+'/usr/bin/crosvm'):
        raise SystemExit('not in the active installed session')

guest, initial = state()
if initial != 'running':
    raise SystemExit('guest is not running')
before = running_pid()
try:
    shell(vm, 'suspend', guest)
    if state() != (guest, 'suspended'):
        raise RuntimeError('pause not confirmed')
    start = time.monotonic()
    answer = subprocess.check_output(
        [args.container, 'cd /root/tests && sha256sum -c ds-check.sha256 && python3 -c "print(6*7)"'],
        text=True, timeout=5)
    if answer.strip().splitlines() != ['ds-check.bin: OK', '42']:
        raise RuntimeError('container task failed')
    time.sleep(0.5)
    if state() != (guest, 'suspended') or running_pid() != before:
        raise RuntimeError('unexpected change during pause')
    elapsed = time.monotonic() - start
finally:
    if state() == (guest, 'suspended'):
        shell(vm, 'resume', guest)
if state() != (guest, 'running') or running_pid() != before:
    raise RuntimeError('resume not confirmed')
print(json.dumps(dict(suspended=True, container_hash=True, container_compute=42,
                      resumed=True, same_crosvm=True, pause_observed_ms=round(elapsed*1000)),
                 indent=2))
