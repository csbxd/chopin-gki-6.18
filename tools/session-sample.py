"""Collect private process identity evidence plus aggregate KVM host metrics."""
import argparse
import json
import os
from pathlib import Path
import re
import subprocess as sp
import time
from link_metrics import decode, read_masks
from scan_metrics import read_pipes

def check(ok, error):
    if not ok:
        raise SystemExit(error)

def adb(cmd):
    return sp.check_output(['adb','-s',os.environ['ANDROID_SERIAL'],'shell','-T',cmd],
                           timeout=12,text=True).strip()

def capture():
    state = adb('getprop ro.product.device; getprop ro.boot.slot_suffix; getprop sys.boot_completed; '
                'uname -r; getenforce; su -c id -u; getprop init.svc.watchdogd; cat /proc/uptime; '
                'cat /sys/firmware/chopin_session; cat /sys/class/leds/lcd-backlight/brightness; '
                'cat /sys/class/power_supply/battery/temp; cat /sys/power/suspend_stats/success; '
                'cat /sys/power/wake_lock').splitlines()
    check(len(state)>=12 and state[:3]==['chopin','_a','1'] and
          state[3].startswith('6.18.67-android17-6-') and state[4:7]==['Enforcing','0','running'],
          'unexpected session')
    guard = {k:int(v) for k,v in (pair.split('=') for pair in state[8].split())}
    now = float(state[7].split()[0])
    check(guard['active']==1 and not guard['stopping'] and guard['zones']==17
          and -1<now-guard['last']<4 and guard['limit'] in (450,500)
          and 0<guard['cell']<guard['limit'] and 0<guard['peak']<117000
          and guard['level']>10 and guard['max_chip']<117000, 'unexpected session guard')
    ids = adb('pidof crosvm; pidof droidvmd; pidof watchdogd; pidof system_server; pidof surfaceflinger').splitlines()
    check(len(ids)==5 and all(pid.isdigit() for pid in ids),'ambiguous process IDs')
    running = json.loads(adb('/data/local/Droidspaces/bin/droidspaces show --json'))['running']
    ds, = [x for x in running if x['name']=='alpine-ds']
    ids.append(str(int(ds['pid'])))
    names = ['crosvm','daemon','watchdog','framework','compositor','container']
    born = adb("for p in "+' '.join(ids)+";do awk '{print $1, $22}' /proc/$p/stat;done").splitlines()
    check([line.split()[0] for line in born]==ids and
          all(re.fullmatch('[1-9][0-9]* [1-9][0-9]*', line) for line in born),'unstable host identity')
    vm='/data/data/cn.classfun.droidvm'
    check(adb('readlink /proc/'+ids[0]+'/exe')==vm+'/usr/bin/crosvm' and
          adb('readlink /proc/'+ids[1]+'/exe')==vm+'/bin/droidvmd','wrong VM runtime')
    links=adb('ls -l /proc/'+ids[0]+'/fd')
    check('/dev/kvm' in links and 'anon_inode:kvm-vm' in links and
          re.search(r'/data/(user/0|data)/cn\.classfun\.droidvm/files/chopin-lab/alpine-vm\.qcow2$',links,re.M),
          'missing app VM descriptors')
    cpus=sorted(set(map(int,re.findall('anon_inode:kvm-vcpu:([0-9]+)',links))))
    check(cpus==[0,1], 'missing KVM vCPUs')
    check(' -> /dev/watchdog\n' in adb('ls -l /proc/'+ids[2]+'/fd')+'\n','watchdog fd missing')
    scan = adb('cat /sys/firmware/chopin_scanout; dmesg |grep -E "chopin (pipe=|bus initial=0 )"|tail -3')
    ctrl, counts = decode(scan)
    masks = read_masks(scan)
    pipes = read_pipes(scan)
    check(len(pipes)==2 and [x['pipe'] for x in pipes]==[0,1],'invalid scanout sample')
    swept = all(p['maximum']>=2300 and p['minimum']<200 and p['output_changes']>=50 and
                not p['invalid'] and not p['rdma_eof_abnormal'] and not p['rdma_underflow'] and
                not p['ovl_underflow'] for p in pipes)
    good = bool(swept and ctrl['irq']==1 and 'dsi_fault=0' in scan and
                'corners owned=1 verified=1' in scan and masks and not masks['applied'] and
                all(p['config']==0x146 and p['irq']==7 for p in masks['pipes']) and
                all(counts[x][2]>0 for x in ['dsc_in0','dsc_in1','dsc_out','dsi0_in']))
    return dict(release=state[3], uptime_s=now, identity=dict(zip(names,born)), kvm_vcpus=cpus,
                guard=guard, led=int(state[9]), battery_dC=int(state[10]), suspends=int(state[11]),
                startup_lock='chopin-lab' in ' '.join(state[12:]).split(), full_scan=good,
                heights=[p['maximum'] for p in pipes], dsc_irq=ctrl['irq'],
                panel_bound='corners owned=1 verified=1' in scan)

if __name__=='__main__':
    p=argparse.ArgumentParser()
    p.add_argument('file',type=Path)
    p.add_argument('--until',type=int,default=0)
    opt=p.parse_args()
    os.umask(0o077)
    with opt.file.open('x') as out:
        while True:
            row=capture()
            print(json.dumps(row),file=out,flush=True)
            print(row['uptime_s'],row['guard']['samples'],row['full_scan'],row['led'],flush=True)
            if row['uptime_s']>=opt.until: break
            time.sleep(12)
