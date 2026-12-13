"""Reconcile the private lab15 round trip, disk sentinels, network and runtime probes."""
from pathlib import Path
import argparse
import json
import re

def check(ok, msg):
    if not ok:
        raise SystemExit(msg)

ap=argparse.ArgumentParser()
ap.add_argument('first',type=Path)
ap.add_argument('second',type=Path)
ap.add_argument('runtime',type=Path)
args=ap.parse_args()
base,host=args.first,args.second

def lines(folder,name):
    return (folder/name).read_text().strip().splitlines()

def load(folder,name):
    return json.loads((folder/name).read_text())

def verify(slot,folder,name):
    rows=lines(folder,name+'.log')
    expected='6.18.67-android17-6-' if slot=='a' else '4.14.357-'
    check(rows[0].startswith('verified _'+slot+' '+expected) and
          rows[0].endswith('next=_b both_bootable=1 paired_partitions=12'),name+' slot')
    return rows

success='DroidVM=running DroidSpaces=running both_hashes=ok both_compute=42'
check('RuntimeError: stop guests before switching' in verify('a',base,'refuse-active'),
      'guard did not reject running guest')
for name,slot in [('stop-original','a'),('b-stop','b'),('cold-stop','a')]:
    check('lab guests stopped cleanly' in verify(slot,base,name),name)
verify('a',base,'return-b')
verify('b',base,'verify-b')
control=lines(base,'returned-state.log')
check(control[:2]==['_b','1'] and control[2].startswith('4.14.357-') and
      control[4:7]==['0','Enforcing','chopin'],'B did not return')
check(success in verify('b',base,'b-start-ready'),'lab failed on control')
joined=verify('b',base,'reenter')
check(all(x in joined for x in ['one A attempt armed, B retained','HOST_ACTIVE_NEXT_B',success]),
      'one-shot entry')
check('HOST_ACTIVE_NEXT_B' in lines(host,'activation') and lines(host,'fallback.log')==['NEXT_B_VERIFIED'],
      'activation')
check(success in verify('a',host,'confirmed-host'),'late A verification')
startup=verify('a',base,'cold-start')
check(success in startup and 'VM devices and cgroup2 ready, container IPv6 loopback ready' in startup,
      'runtime setup')
for folder,name,stage in [(base,'create','create'),(base,'check-before','check'),
                          (base,'check-b','check'),(host,'check-a','check'),(host,'cleanup','clean')]:
    check(lines(folder,name+'.log')==[f'{role} 1048576 {stage} OK' for role in ['vm','ds']],name)
hashes=load(base,'disk-receipts.json')['expected']
check(set(hashes)=={'vm','ds'} and all(re.fullmatch('[a-f0-9]{64}',v) for v in hashes.values())
      and hashes['vm']!=hashes['ds'],'bad persistence evidence')
net=[dict(initiator=a,receiver=b,tcp_bytes_each_way=262144,udp_bytes_each_way=1200,
          full_payload_verified=True,ping_received=2) for a,b in [('vm','ds'),('ds','vm')]]
for folder,name in [(base,'control-tools'),(base,'b'),(host,'reentry'),(host,'final'),(host,'cold')]:
    check(load(folder,'net-'+name+'.json')==net,'network '+name)
a=load(host,'active.jsonl')
b=load(host,'confirmed.jsonl')
c=load(host,'cold.jsonl')
rows=[json.loads(x) for x in lines(host,'continuous.jsonl')]
check(len(rows)>=30 and a['uptime_s']<rows[0]['uptime_s']<150<500<rows[-1]['uptime_s']
      <b['uptime_s']<c['uptime_s'] and a['startup_lock'] and not b['startup_lock'],'duration')
check(all(r['identity']==a['identity'] for r in rows+[b]),'guest restart before explicit stop')
check(all(b['identity'][k]!=c['identity'][k] for k in ('crosvm','container')) and
      all(b['identity'][k]==c['identity'][k] for k in ('watchdog','framework','compositor')),
      'guest restart scope')
all_rows=[a,*rows,b,c]
check(all(r['full_scan'] and r['panel_bound'] and r['guard']['active']==1 and
          r['guard']['stopping']==0 and r['guard']['zones']==17 and
          r['kvm_vcpus']==[0,1] and r['release']==a['release'] for r in all_rows),'host state')
check(all(0<y['uptime_s']-x['uptime_s']<25 and
          y['guard']['samples']>x['guard']['samples'] for x,y in zip(rows,rows[1:])),'monitor gap')
runtime=load(host,'runtime-final.json')
check(runtime==load(host,'runtime-cold.json'),'different runtime after guest restart')
for key in ('vm','ds'):
    probes=runtime[key]['checks']
    check(all(probes[k] is True for k in ('tun_open','private_tun','fuse_open','events',
           'timers','pseudo_terminal','fd_passing','ipv6_loopback')),'runtime '+key)
    check(probes['durable_file']==dict(bytes=4194304,fsync_rename_mmap=True) and
          probes['processes']['fork_wait']==42 and probes['processes']['pid1'],'guest filesystem')
vm,ds=runtime['vm']['checks'],runtime['ds']['checks']
check(vm['virtual_disk']['network'] and vm['virtual_disk']['block'] and
      vm['vm_cgroup_child']==dict(applicable=True,child_joined=True,cleaned=True,pids=8,memory=67108864),
      'VM devices')
check(ds['cgroup_limits']['limits']=={'memory.max':'536870912','memory.swap.max':'0','pids.max':'256'},
      'DS limits')
args.runtime.write_text(json.dumps(runtime,indent=2)+'\n')
print(json.dumps(dict(boot_sequence=['A','B','A'],kernel=a['release'],control=control[2],
      verified_boot_partitions=12,stopped_before_switch=True,automatic_guest_launch=True,
      persisted_bytes_each=1048576,content_verified_on_b_and_a=True,files_removed=True,
      window_s=[rows[0]['uptime_s'],rows[-1]['uptime_s']],unchanged_guest_processes=True,
      continuous_samples=len(rows),startup_lock_expired=True,explicit_guest_restart=True,
      verified_after_restart_s=c['uptime_s'],network_rounds=5,icmp_received=20,
      tcp_verified_bytes=5242880,udp_verified_bytes=24000,full_scan_samples=len(all_rows),
      android_processes_continuous=True,guard_samples=c['guard']['samples'],
      max_chip_mC=c['guard']['max_chip'],max_cell_dC=c['guard']['max_cell']),indent=2))
