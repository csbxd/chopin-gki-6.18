"""Admit a single running, checked A boot as a KVM host. Never touch boot metadata."""
from pathlib import Path
import argparse
import hashlib
import os
import re
import subprocess as sp
import time

def require(ok, msg):
    if not ok:
        raise SystemExit(msg)

def shell(cmd):
    return sp.check_output(['adb', '-s', os.environ['ANDROID_SERIAL'], 'shell', '-T', cmd],
                           timeout=10, text=True, stderr=sp.PIPE).strip()

def boot(op):
    text = shell('service call android.hardware.boot.IBootControl/default ' + op)
    m = re.search(r'Parcel\(\s*00000000 ([0-9a-f]{8})', text)
    require(m, 'unreadable BootControl service')
    return int(m[1],16)

def sample(active):
    raw = shell('cat /sys/firmware/chopin_session')
    fields = dict(word.split('=') for word in raw.split())
    require(all(v.isdigit() for v in fields.values()), 'invalid guard reading')
    s = {k:int(v) for k,v in fields.items()}
    up = float(shell('cat /proc/uptime').split()[0])
    require(s['active']==active and s['stopping']==0 and s['samples']>=10 and
            s['zones']==17 and s['limit'] in (600, 0) and
            (s['limit'] == 0 or (0 < s['peak'] < 117000 and 0 < s['cell'] < s['limit'] and 10 < s['level'] <= 100)) and
            0 <= s['level'] <= 100 and 0 <= up-s['last'] < 3, 'session not ready or sensor limits exceeded')
    print(raw,flush=True)
    return s

def check_pair(observed, activate):
    # Require fresh independent samples without a second lab cooldown threshold.
    first=watchdog()
    a=sample(int(observed))
    scan()
    time.sleep(2)
    b=sample(int(observed))
    scan()
    require(b['samples']>a['samples'] and first==watchdog(), 'stalled monitor')

def scan():
    output = shell('cat /sys/firmware/chopin_scanout')
    first = output.splitlines()[0]
    require(first.startswith('power=1 isolated=0 pins=3 gates=15 ') and
            'height=2400 samples=100' in first and 'corners owned=1 verified=1' in output,
            'display handoff not verified')
    halves = re.findall(r'(?:left|right)=7,1,4352,(\d+),(\d+)', first)
    require(len(halves)==2 and all(int(m)>=50 and int(n)>0 for m,n in halves),
            'display not scanning')

def watchdog():
    pid = shell('pidof watchdogd')
    require(pid.isdigit() and shell('getprop init.svc.watchdogd') == 'running' and
            shell('ls -l /proc/'+pid+'/fd |grep -c " -> /dev/watchdog$"')=='1',
            'hardware watchdog not serviced')
    return pid

def validate_boot(args):
    require(shell('getprop ro.product.device')=='chopin' and
            shell('getprop ro.boot.slot_suffix')=='_a' and
            shell('uname -r').startswith('6.18.67-android17-6-') and
            shell('getenforce')=='Enforcing' and shell('su -c id -u')=='0',
            'wrong board, slot, kernel or root policy')
    for slot, path in [('a',args.image),('b',args.control)]:
        require(path.stat().st_size==134217728 and
                hashlib.sha256(path.read_bytes()).hexdigest()==
                shell('sha256sum /dev/block/by-name/boot_'+slot).split()[0],
                'boot digest mismatch')
    require(args.image.read_bytes()!=args.control.read_bytes(),'identical boot images')
    require(shell('getprop sys.boot_completed')=='1' and
            shell('test -c /dev/kvm && test -f /proc/device-tree/xiaomi,chopin-vm-session && echo OK')=='OK',
            'incomplete boot')
    rc = shell('cat /system/etc/init/bootanim.rc')
    section = rc.split('service watchdogd /system/bin/watchdogd 5 25\n')[-1]
    require(section!=rc and 'reboot_on_failure reboot,host-watchdog' in section and
            'timeout_period' not in section, 'incorrect Android watchdog profile')
    require([boot(i) for i in ('1','2','3','4','7 i32 1')]==[1,0,2,0,1],
            'known-good B is not the next boot')
    check_pair(args.observed,args.activate)
    if args.observed:
        require(boot('7 i32 0')==1, 'Android has not marked A successful')
        return
    require(float(shell('cat /proc/uptime').split()[0])<140, 'too close to startup deadline')
    if args.activate:
        require([boot(i) for i in ('1','2','3','4','7 i32 1')]==[1,0,2,0,1],
                'fallback changed during admission')


def read_boot_id():
    value=shell('cat /proc/sys/kernel/random/boot_id')
    require(re.fullmatch('[a-f0-9]{8}(?:-[a-f0-9]{4}){3}-[a-f0-9]{12}',value),
            'invalid Android boot identifier')
    return value


def confirm_boot(args):
    # A host xHCI re-enumeration can interrupt a BootControl read. Repeat
    # the entire read-only check on the same boot. A failed check, a new
    # boot, a metadata operation or an activation must never be replayed.
    expected=None
    for attempt in range(3):
        try:
            current=read_boot_id()
            if expected is None:
                expected=current
            require(current==expected,'device restarted during admission')
            validate_boot(args)
            require(read_boot_id()==expected,'device restarted during checks')
            return
        except sp.CalledProcessError as err:
            detail=(err.stderr or '').lower()
            transient=err.returncode==255 or (detail.startswith('adb:') or detail.startswith('error:')) and any(
                word in detail for word in ('device offline','not found','connection reset','closed'))
            if not transient or attempt==2:
                raise
            sp.run(['adb','-s',os.environ['ANDROID_SERIAL'],'wait-for-device'],check=True,timeout=8)


def admit(args):
    confirm_boot(args)
    if args.observed:
        print('HOST_ON_DEVICE_NEXT_B')
    elif args.activate:
        shell('echo activate >/sys/firmware/chopin_session')
        sample(1)
        print('HOST_ACTIVE_NEXT_B')
    else:
        print('HOST_READY_NEXT_B')

def main():
    ap=argparse.ArgumentParser()
    ap.add_argument('image',type=Path)
    ap.add_argument('control',type=Path)
    action=ap.add_mutually_exclusive_group()
    action.add_argument('--activate',action='store_true')
    action.add_argument('--observed',action='store_true',help='verify completed on-device admission')
    admit(ap.parse_args())

if __name__=='__main__':
    main()
