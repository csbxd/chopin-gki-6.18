"""Verify two 32 MiB resident buffers across both former session deadlines."""
import argparse
from concurrent.futures import ThreadPoolExecutor
import json
import os
from pathlib import Path
import runpy
import secrets
import sys
import time

os.umask(0o077)
ap = argparse.ArgumentParser()
ap.add_argument('capture',type=Path)
ap.add_argument('--console',type=Path,required=True)
ap.add_argument('--container',type=Path,required=True)
a = ap.parse_args()
lab = runpy.run_path(str(Path(__file__).with_name('lab-dwell.py')))
helpers = {'vm':[sys.executable,a.console], 'ds':[a.container]}
paths = {k:'/tmp/chopin-dwell-'+secrets.token_hex(10) for k in helpers}

def check():
    if (lab['shell']('getprop ro.product.device')!='chopin' or
        lab['shell']('getprop ro.boot.slot_suffix')!='_a' or
        not lab['shell']('cat /sys/firmware/chopin_session').startswith('active=1 stopping=0 ')):
        raise SystemExit('host not active')
    return lab['uptime']()

def pair(action, **kwargs):
    fs = {k:pool.submit(lab[action],h,paths[k],**kwargs) for k,h in helpers.items()}
    return {k:v.result() for k,v in fs.items()}

if check() >= 350 or 'HOST_ACTIVE_NEXT_B' not in (a.capture/'activation').read_text().splitlines():
    raise SystemExit('not in the startup window')
with ThreadPoolExecutor(max_workers=2) as pool:
    try:
        initial=pair('start',ticks=6000)
        start=check()
        (a.capture/'buffers-start.json').write_text(json.dumps(initial))
        if start>=360 or initial['vm'].split()[1] == initial['ds'].split()[1]:
            raise RuntimeError('memory setup or timing')
        print('ready',start,flush=True)
        deadline=time.monotonic()+525
        while time.monotonic()<deadline:
            now=check()
            if now>=580: break
            time.sleep(min(15,580-now))
        if now<580: raise RuntimeError('host clock stopped')
        final=pair('finish')
        (a.capture/'buffers-end.json').write_text(json.dumps(final))
        if final!=initial: raise RuntimeError('different PID or hash')
        report=dict(bytes_each=lab['SIZE'],start_s=start,end_s=check(),both_verified=True)
        (a.capture/'memory.json').write_text(json.dumps(report))
        print(report)
    finally:
        pair('cleanup')
