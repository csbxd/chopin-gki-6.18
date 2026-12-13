#!/usr/bin/env python3
"""Switch an already installed lab15 host between chopin A and B. No image writes."""
import argparse
import hashlib
import json
import os
from pathlib import Path
import re
import shlex
import struct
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


def replace_record(before, new):
    validate(before)
    validate(new)
    require(before[4:12]==new[4:12] and before[16:28]==new[16:28] and meta()==before,
            'concurrent boot metadata change')
    adb('shell','-T',f'dd of={MISC} bs=32 seek=64 conv=fsync,notrunc status=none',data=new)
    require(meta()==new,'metadata readback failed')


def digest(path):
    require(path.is_file() and path.stat().st_size==134217728,'need full local boot backup')
    return hashlib.sha256(path.read_bytes()).hexdigest()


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
    expected=json.loads((ROOT/'results/95-host.json').read_text())['boot_sha256']
    sums={name:sha for sha,name in (line.split() for line in (backup/'SHA256SUMS').read_text().splitlines())}
    image,control=archive/'awake-host-a.img',archive/'original-a.img'
    require(digest(image)==expected and digest(control)==sums['boot_a.img']!=expected,
            'unexpected lab15 archive')
    for part in ('boot','dtbo','vendor_boot','vbmeta','vbmeta_system','vbmeta_vendor'):
        for side in 'ab':
            wanted=expected if part=='boot' and side=='a' else sums[part+'_a.img']
            actual=shell(f'sha256sum /dev/block/by-name/{part}_{side}').split()[0]
            require(actual==wanted, f'{part}_{side} changed, refusing to switch')
    record=meta()
    current=int(slot=='_b')
    require(state()==[1,current,2,0,1,1] and record[12:16]==bytes([158,0,239,0]) and
            meta()==record, 'need B selected, both successful, no merge')
    print('verified',slot,release,'next=_b','both_bootable=1','paired_partitions=12',flush=True)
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


def start():
    daemon()
    vm,ds=guests()
    if vm=='stopped':
        shell(f'{VM} up {VM_NAME}',timeout=30)
    else:
        require(vm=='running','guest already transitioning')
    for _ in range(32):
        if (guests()[0]=='running' and
            shell("ip -4 -o address show dev br-lab |grep -q ' inet ' && pidof bridgedhcp "
                  ">/dev/null && pidof netbox >/dev/null && echo ready || true")=='ready'):
            break
        time.sleep(.5)
    else:
        raise RuntimeError('bridge, VM or DHCP not ready')
    if not ds:
        shell(f'{DS} --name={DS_NAME} start',timeout=35)
    for attempt in range(5):
        try:
            verify()
            return
        except (RuntimeError,sp.SubprocessError):
            if attempt==4:
                raise
            time.sleep(2)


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
    require(0<int(shell('cat /sys/class/power_supply/battery/temp'))<=440 and
            int(shell('cat /sys/class/power_supply/battery/capacity'))>45,'temperature or charge gate')


def enter(image,control,capture):
    require(not capture.exists() and capture.parent.is_dir(),'need a fresh log directory')
    admit()
    before=meta()
    require(state()==[1,1,2,0,1,1] and before[12:16]==bytes([158,0,239,0]),'not on control B')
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
    opt=p.parse_args()
    require(os.environ.get('ANDROID_SERIAL'),'set ANDROID_SERIAL')
    require(not opt.with_lab or opt.action=='enter','--with-lab is for enter')
    slot,image,control=check_installed(opt.archive,opt.backup)
    if opt.action=='start-lab':
        start()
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
        require(slot=='_b' and opt.capture,'enter requires B and --capture')
        enter(image,control,opt.capture.resolve())
        if opt.with_lab:
            start()


if __name__=='__main__':
    main()
