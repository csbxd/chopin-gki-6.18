#!/usr/bin/env python3
"""Switch an already installed, recorded host between chopin A and B. No image writes."""
import argparse
import hashlib
import json
import os
from pathlib import Path
import re
import shlex
import struct
import tempfile
import subprocess as sp
import sys
import time
import zlib

TOOLS = Path(__file__).resolve().parent
ROOT = TOOLS.parent
MISC = '/dev/block/by-name/misc'
BC = 'service call android.hardware.boot.IBootControl/default '
BIN = '/data/data/cn.classfun.droidvm'
VM = BIN + '/bin/droidvm'
DS = '/data/local/Droidspaces/bin/droidspaces'
VM_NAME, DS_NAME = 'Alpine-KVM', 'alpine-ds'
BOOT_RECORDS = ('95-host.json', '105-wireless.json', '106-gki.json', '108-rom.json', '110-rom.json', '111-rom.json', '112-rom.json', '113-rom.json', '114-rom.json', '115-rom.json', '116-rom.json', '117-rom.json', '118-rom.json', '119-rom.json', '120-rom.json', '123-rom.json', '124-rom.json', '125-rom.json', '126-rom.json', '127-rom.json', '128-rom.json', '129-rom.json', '130-rom.json', '131-rom.json', '132-rom.json', '133-rom.json', '134-rom.json', '135-rom.json', '136-rom.json', '137-rom.json', '138-rom.json', '139-rom.json', '141-rom.json', '142-rom.json', '143-rom.json', '144-rom.json', '145-rom.json', '146-rom.json', '147-rom.json', '148-rom.json', '149-rom.json', '151-rom.json', '152-rom.json', '153-rom.json', '154-rom.json', '156-rom.json', '157-rom.json', '158-rom.json', '159-rom.json', '160-rom.json', '161-rom.json', '162-rom.json', '163-rom.json', '164-rom.json', '166-rom.json', '167-rom.json', '168-rom.json', '169-rom.json', '170-rom.json', '172-rom.json', '173-rom.json', '174-rom.json', '175-rom.json', '176-rom.json', '177-rom.json', '178-rom.json', '179-rom.json', '180-rom.json', '181-rom.json', '182-rom.json', '183-rom.json', '184-rom.json', '185-rom.json', '186-rom.json', '187-rom.json', '188-rom.json', '189-rom.json', '190-rom.json', '191-rom.json', '192-rom.json', '193-rom.json', '194-rom.json', '195-rom.json', '196-rom.json', '197-rom.json', '198-rom.json', '199-rom.json', '200-rom.json', '201-rom.json', '202-rom.json', '203-rom.json', '204-rom.json', '205-rom.json', '206-rom.json', '207-rom.json', '208-rom.json', '209-rom.json', '210-rom.json', '211-rom.json', '213-rom.json','212-rom.json', '214-rom.json', '215-rom.json', '216-rom.json')


def require(ok, message):
    if not ok:
        raise RuntimeError(message)


def adb(*args, data=None, timeout=15):
    return sp.run(['adb','-s',os.environ['ANDROID_SERIAL'],*args],input=data,
                  stdout=sp.PIPE, check=True, timeout=timeout).stdout


def shell(cmd, timeout=15):
    return adb('shell','-T',cmd,timeout=timeout).decode().strip()


def state():
    values = []
    for op in ('1','2','3','4','7 i32 0','7 i32 1'):
        parcel = shell(BC+op)
        m = re.search(r'Parcel\(\s*00000000 ([0-9a-f]{8})',parcel)
        require(m,'unexpected BootControl HAL')
        values.append(int(m[1],16))
    return values


def validate(raw):
    require(len(raw)==32 and raw[:4] in (b'_a\0\0',b'_b\0\0') and
            raw[4:12]==b'BCAB\1\2\0\0' and raw[16:28]==bytes(12) and
            raw[13]==raw[15]==0 and raw[14]&128 and raw[14]&15 and
            zlib.crc32(raw[:28])==int.from_bytes(raw[28:],'little'),
            'unexpected slot record, B not successful, or bad CRC')
    return raw


def meta():
    return validate(adb('shell','-T',f'dd if={MISC} bs=32 skip=64 count=1 status=none'))


def once(pending):
    validate(pending)
    require(pending[:4]==b'_a\0\0' and pending[12:16]==bytes([239,0,158,0]),
            'not the verified A selection layout')
    data=bytearray(pending[:28])
    data[12]=0x1f  # priority 15, one try, not yet successful
    return validate(bytes(data)+struct.pack('<I',zlib.crc32(data)))


def check_pair(record,current):
    # A's handoff selects B with seven tries. A successful B boot resets
    # the B retry count to one on this ROM. Neither state has a pending OTA.
    require(current in (0,1),'invalid current slot')
    validate(record)
    expected = bytes([158,0,159 if current else 239,0])
    require(record[:4] == b'_a\0\0' and record[12:16] == expected,
            'unexpected successful slot layout')


def replace_record(before, new):
    validate(before)
    validate(new)
    require(before[4:12]==new[4:12] and before[16:28]==new[16:28] and meta()==before,
            'concurrent boot metadata change')
    adb('shell','-T',f'dd of={MISC} bs=32 seek=64 conv=fsync,notrunc status=none',data=new)
    require(meta()==new,'metadata readback failed')


def digest(path):
    require(path.is_file() and path.stat().st_size==134217728,'need full local boot backup')
    with path.open('rb') as stream:
        return hashlib.file_digest(stream,'sha256').hexdigest()


def host_record(sha):
    for name in BOOT_RECORDS:
        record=json.loads((ROOT/'results'/name).read_text())
        if sha==record['boot_sha256']:
            return name
    raise RuntimeError('unrecognized host image, check the paired archive')


def check_installed(archive, backup):
    require(shell('getprop ro.product.device')=='chopin' and
            adb('shell','-T','cat /proc/device-tree/model').rstrip(b'\0')==b'MT6891Z/CZA' and
            shell('getprop ro.build.version.sdk')=='37' and shell('getprop sys.boot_completed')=='1'
            and shell('id -u')=='0' and shell('getenforce')=='Enforcing','wrong device or boot')
    slot=shell('getprop ro.boot.slot_suffix')
    require(slot in ('_a','_b'),'unknown slot')
    release=shell('uname -r')
    if slot=='_a':
        require(release.startswith('6.18.67-android17-6-') and
                shell('cat /sys/firmware/chopin_session').startswith('active=1 stopping=0 '),
                'not an active host')
    else:
        require(release.startswith('4.14.357-'),'unrecognized control kernel')
    require(shell(f'readlink -f {MISC}')=='/dev/block/sdc1' and
            shell(f'blockdev --getro {MISC}')=='0' and
            adb('shell','-T',f'dd if={MISC} bs=32 count=1 status=none')==bytes(32),
            'misc not available or has pending operation')
    require(shell('test ! -s /metadata/ota/state && test -d /metadata/ota/snapshots && '
                  'ls -A /metadata/ota/snapshots |wc -l')=='0','check OTA state')
    sums={name:sha for sha,name in (line.split() for line in (backup/'SHA256SUMS').read_text().splitlines())}
    image,control=archive/'awake-host-a.img',archive/'original-a.img'
    expected=digest(image)
    source=host_record(expected)
    require(digest(control)==sums['boot_a.img']!=expected,'unexpected control backup')
    for part in ('boot','dtbo','vendor_boot','vbmeta','vbmeta_system','vbmeta_vendor'):
        for side in 'ab':
            wanted=expected if part=='boot' and side=='a' else sums[part+'_a.img']
            actual=shell(f'sha256sum /dev/block/by-name/{part}_{side}').split()[0]
            require(actual==wanted, f'{part}_{side} changed, refusing to switch')
    record=meta()
    current=int(slot=='_b')
    check_pair(record,current)
    require(state()==[1,current,2,0,1,1] and meta()==record,
            'need B selected, both successful, no merge')
    print('verified',slot,release,'next=_b','both_bootable=1','paired_partitions=12',
          'host='+source,flush=True)
    return slot,image,control


def daemon():
    if shell(f'{VM} ping >/dev/null 2>&1 && echo ready || true')=='ready':
        return
    app=shell('pm path cn.classfun.droidvm').removeprefix('package:')
    require(re.fullmatch(r'/data/app/[A-Za-z0-9_~=./+-]+/cn\.classfun\.droidvm-[A-Za-z0-9_=+-]+/base\.apk',app),
            'unexpected DroidVM installation')
    shell(f'cd {BIN} && bin/daemon {BIN}/bin/droidvmd --data-dir {BIN} --apk {shlex.quote(app)} '
          '--configuration-owner </dev/null >/dev/null 2>&1')
    for _ in range(20):
        if shell(f'{VM} ping >/dev/null 2>&1 && echo ready || true')=='ready':
            return
        time.sleep(.5)
    raise RuntimeError('DroidVM daemon is not responding')


def guests():
    entries=json.loads(shell(f'{VM} list'))['data']
    item, = [i for i in entries if i['name']==VM_NAME]
    require(item['backend']=='crosvm' and item['hypervisor'].lower()=='kvm','need KVM backend')
    require(not [i for i in entries if i['name']!=VM_NAME and i['state'].lower()!='stopped'],
            'another VM is active')
    ds=json.loads(shell(f'{DS} show --json'))['running']
    require(all(d['name']==DS_NAME for d in ds), 'another container is running')
    return item['state'].lower(),bool(ds)


def verify():
    require(guests()==('running', True),'lab guests are not both running')
    for tool,checkfile in [('guest-console.py','kvm-check'),('container-exec.sh','ds-check')]:
        result=sp.check_output([TOOLS/tool,'cd /root/tests && sha256sum -c '+checkfile+
                                '.sha256 && python3 -c "print(6*7)"'],timeout=17,text=True)
        require(result.strip().splitlines()==[checkfile+'.bin: OK','42'],'guest verification failed')
    print('DroidVM=running DroidSpaces=running both_hashes=ok both_compute=42',flush=True)


def cpu_limit(n):
    base='/dev/cpuctl/droidspaces/'+DS_NAME+'/'
    q,t=map(int,shell(f'cat {base}cpu.cfs_quota_us {base}cpu.cfs_period_us').split())
    require(t==100000 and q==n*t,'unexpected DroidSpaces CPU quota')
    return dict(quota=q,period=t)


def start(ds_cpus=None):
    daemon()
    vm,ds=guests()
    if ds_cpus is not None:
        require(not ds and shell('getprop ro.boot.slot_suffix')=='_a',
                'CPU selection requires stopped DroidSpaces on the lab host')
    def bridge():
        return shell("ip -4 -o address show dev br-lab 2>/dev/null |grep -q ' inet ' && pidof bridgedhcp "
                     ">/dev/null && pidof netbox >/dev/null && echo ready || true")=='ready'
    # The daemon accepts requests before it finishes restoring the saved bridge.
    ready=0
    for _ in range(30):
        ready=ready+1 if bridge() else 0
        if ready>=2:
            break
        time.sleep(.5)
    started_here=False
    if vm=='stopped':
        require(ready>=2, 'saved bridge not ready before VM startup')
        if guests()[0]=='stopped':
            shell(f'{VM} up {VM_NAME}',timeout=30)
            started_here=True
    else:
        require(vm=='running','guest already transitioning')
    for _ in range(32):
        if guests()[0]=='running' and bridge():
            break
        time.sleep(.5)
    else:
        raise RuntimeError('bridge, VM or DHCP not ready')
    if not ds:
        extra='' if ds_cpus is None else f' --cpus={ds_cpus}'
        shell(f'{DS} --name={DS_NAME}{extra} start',timeout=35)
        if ds_cpus is not None:
            cpu_limit(ds_cpus)
    for attempt in range(5):
        try:
            verify()
            break
        except (RuntimeError,sp.SubprocessError):
            if attempt==4:
                raise
            time.sleep(2)
    if shell('getprop ro.boot.slot_suffix')=='_a':
        prepare_guest_devices(started_here)


def prepare_guest_devices(started_here=False):
    """Make the guest features available for this lab run only."""
    require(shell('cat /sys/firmware/chopin_session').startswith('active=1 stopping=0 '),
            'VM host is not active')
    vm_cmd=('set -e; test "$(hostname)" = alpine-vm; test -b /dev/vda; '
            'modprobe fuse; modprobe tun; '
            'if ! test -c /dev/fuse || ! test -c /dev/net/tun;then mdev -s;fi; '
            'test -c /dev/fuse; test -c /dev/net/tun; '
            'mountpoint -q /sys/fs/cgroup || mount -t cgroup2 -o nodev,nosuid,noexec none /sys/fs/cgroup; '
            'test -r /sys/fs/cgroup/cgroup.controllers')
    sp.run([TOOLS/'guest-console.py',vm_cmd],check=True,timeout=18)
    if started_here:
        # This lab's disk image has no battery-backed virtual RTC. Only
        # advance this newly booted VM, and only if both hosts agree.
        android=int(shell('date +%s'))
        if abs(android-int(time.time()))<60:
            clock=('set -e; test "$(hostname)" = alpine-vm; test -b /dev/vda; '
                   'test "$(uname -r)" != '+shlex.quote(shell('uname -r'))+'; '
                   f'if [ "$(cut -d. -f1 /proc/uptime)" -lt 180 ] && [ "$(date +%s)" -lt {android-120} ]; '
                   f'then date -u -s @{android} >/dev/null; fi')
            sp.run([TOOLS/'guest-console.py',clock],check=True,timeout=18)
    # Restrict changes to the dedicated DS namespace and its loopback device.
    ns=shell('readlink /proc/self/ns/net')
    require(re.fullmatch(r'net:\[\d+\]',ns),'unrecognized Android network namespace')
    ds_cmd=('set -e; test "$(hostname)" = alpine-ds; '
            'guest_ns=$(readlink /proc/self/ns/net); test -n "$guest_ns"; '
            f'test "$guest_ns" != {shlex.quote(ns)}; '
            'f=/proc/sys/net/ipv6/conf/lo/disable_ipv6; '
            'if [ "$(cat "$f")" = 1 ]; then echo 0 >"$f"; fi; '
            'ip -6 -o addr show dev lo |grep -q "::1/128"')
    sp.run([TOOLS/'container-exec.sh',ds_cmd],check=True,timeout=12)
    print('VM devices and cgroup2 ready, container IPv6 loopback ready',flush=True)


def stop():
    daemon()
    vm,ds=guests()
    if vm=='running':
        sp.run([TOOLS/'guest-console.py','sync; (sleep 2; poweroff) >/dev/null 2>&1 & true'],
               timeout=17,check=True)
    else:
        require(vm=='stopped','unexpected VM state')
    if ds:
        shell(f'{DS} --name={DS_NAME} stop',timeout=35)
    for _ in range(30):
        if guests()==('stopped',False) and not shell('pidof crosvm || true'):
            print('lab guests stopped cleanly',flush=True)
            return
        time.sleep(1)
    raise RuntimeError('lab still running, not rebooting')


def admit():
    require(not shell('pidof crosvm || true') and
            not json.loads(shell(f'{DS} show --json'))['running'], 'stop guests before switching')
    if os.getenv('CHOPIN_UNSAFE_NO_THERMAL_LIMIT') != '1':
        require(0<int(shell('cat /sys/class/power_supply/battery/temp'))<600 and
                int(shell('cat /sys/class/power_supply/battery/capacity'))>15,'temperature or charge gate')


def enter(image,control,capture):
    require(not capture.exists() and capture.parent.is_dir(),'need a fresh log directory')
    admit()
    before=meta()
    check_pair(before,1)
    require(state()==[1,1,2,0,1,1],'not on control B')
    shell('sync')
    require(meta()==before,'metadata changed before selection')
    try:
        shell(BC+'9 i32 0')
        pending=meta()
        next_a=once(pending)
        replace_record(pending,next_a)
        require(state()==[0,1,2,0,0,1] and meta()==next_a,'failed to select single A attempt')
    except BaseException:
        current=meta()
        if current!=before and current[12:16] in (bytes([239,0,158,0]), bytes([31,0,158,0])):
            replace_record(current,before)
        raise
    print('one A attempt armed, B retained',flush=True)
    adb('reboot')
    sp.run([TOOLS/'enter-host.sh',capture,image,control],check=True,timeout=265)
    require(state()==[1,0,2,0,1,1],'host active but boot success not confirmed')


def main():
    os.umask(0o077)
    p=argparse.ArgumentParser()
    p.add_argument('action',choices=('check','start-lab','stop-lab','verify','return-b','enter'))
    p.add_argument('--archive',type=Path,default=ROOT/'local/verified-lab15')
    p.add_argument('--backup',type=Path,default=ROOT/'local/phone')
    p.add_argument('--capture',type=Path)
    p.add_argument('--with-lab',action='store_true',help='start the existing named guests after activation')
    p.add_argument('--ds-cpus',type=int,choices=range(1,9),
                   help='Persist the CPU quota when starting the stopped lab container on A')
    opt=p.parse_args()
    require(opt.ds_cpus is None or opt.action=='start-lab' or
            (opt.action=='enter' and opt.with_lab),'--ds-cpus requires lab startup')
    require(os.environ.get('ANDROID_SERIAL'),'set ANDROID_SERIAL')
    require(not opt.with_lab or opt.action=='enter','--with-lab is for enter')
    slot,image,control=check_installed(opt.archive,opt.backup)
    if opt.action=='start-lab':
        start(opt.ds_cpus)
    elif opt.action=='stop-lab':
        stop()
    elif opt.action=='verify':
        verify()
    elif opt.action=='return-b':
        require(slot=='_a','not on A')
        admit()
        shell('sync')
        adb('reboot')
    elif opt.action=='enter':
        require(slot=='_b','enter requires B')
        if not opt.capture:
            private=opt.archive.resolve().parent
            opt.capture=Path(tempfile.mkdtemp(prefix='chopin-session-',dir=private))/'boot'
        print('private session record:',opt.capture.resolve(),flush=True)
        enter(image,control,opt.capture.resolve())
        if opt.with_lab:
            start(opt.ds_cpus)


if __name__=='__main__':
    main()
