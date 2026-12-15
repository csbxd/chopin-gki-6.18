"""Build an allowlisted report of a live, non-expiring KVM host session."""
import argparse
import gzip
import hashlib
import json
import re
import struct
from pathlib import Path

def check(ok, msg):
    if not ok:
        raise SystemExit(msg)

def read(name):
    return (args.capture/name).read_text().strip()

def data(name):
    return json.loads(read(name))

def sha(blob):
    return hashlib.sha256(blob).hexdigest()

p=argparse.ArgumentParser()
for key in ('capture','boot','image','levels','control'):
    p.add_argument(key,type=Path)
args=p.parse_args()
raw=args.boot.read_bytes()
kernel=args.image.read_bytes()
size,_,ram_size=struct.unpack_from('<III',raw,8)
offset=(size+4095)//2048*2048
ram=gzip.decompress(raw[offset:offset+ram_size])
check(len(raw)==134217728 and raw[:8]==b'ANDROID!' and
      gzip.decompress(raw[2048:2048+size])==kernel and b'chopin host active' in kernel and
      b'/sys/firmware/chopin_session' in ram and
      b'reboot_on_failure reboot,host-watchdog\n' in ram and
      b'timeout_period 420\n' not in ram,'session image mismatch')
check(read('fallback.log')=='NEXT_B_VERIFIED' and read('activation').endswith('HOST_ACTIVE_NEXT_B'),
      'no startup admission')
rows=[json.loads(x) for x in read('continuous.jsonl').splitlines()]
a,b=rows[0],rows[-1]
check(0<a['uptime_s']<360 and b['uptime_s']>=650 and len(rows)>=30,'observation window')
gaps=[y['uptime_s']-x['uptime_s'] for x,y in zip(rows,rows[1:])]
check(min(gaps)>0 and max(gaps)<35 and
      all(x['guard']['samples']<y['guard']['samples'] for x,y in zip(rows,rows[1:])),
      'monitor gap')
check(a['startup_lock'] and not b['startup_lock'] and b['guard']['samples']>550,
      'did not cross startup lock expiry')
for row in rows:
    g=row['guard']
    check(row['identity']==a['identity'] and row['release']==a['release'] and
          row['suspends']==0 and row['kvm_vcpus']==[0,1], 'process changed or suspended')
    check(g['active']==1 and not g['stopping'] and g['zones']==17 and
          g['limit'] in (450,500) and 0<g['cell']<g['limit'] and
          0<g['peak']<=g['max_chip']<117000 and 10<g['level']<=100 and
          -1<row['uptime_s']-g['last']<4, 'bad guard sample')
    check(row['panel_bound'], 'panel handoff lost')
check(('Linux version '+a['release']+' ').encode() in kernel,'wrong kernel')
control=read('confirm.log').splitlines()
confirmed=data('confirm.jsonl')
check(len(control)==10 and control[2:4]==['','1'] and
      re.search(r'Parcel\(\s*00000000 00000001',control[4]) and
      control[5:8]==['_a',a['release'],'0'] and
      control[8].split()==[sha(raw),'/dev/block/by-name/boot_a'] and
      control[9].split()[1]=='/dev/block/by-name/boot_b' and
      control[9].split()[0]==sha(args.control.read_bytes()) and
      float(control[0].split()[0])>b['uptime_s'] and
      confirmed['identity']==a['identity'] and confirmed['full_scan'] and
      confirmed['uptime_s']>b['uptime_s'] and not confirmed['startup_lock'],
      'final slot selection, hash, root or guest identity')
ds=data('ds.json')
flags=set('root kernel_version pid_ns mnt_ns uts_ns ipc_ns pivot_root procfs sysfs seccomp epoll signalfd pty devpts loop ext4 cgroup2 cgroup_ns mount_api devtmpfs fuse tun overlayfs net_ns bridge veth macvlan ipv6_nat memory_limit swap_limit cpu_limit cpu_accounting pids_limit cpu_pinning user_ns'.split())
check(len(flags)==35 and ds['requirements_met']==1 and all(ds[k]==1 for k in flags),'container')
vm_pid=a['identity']['crosvm'].split()[0]
ds_pid=a['identity']['container'].split()[0]
for state in ('first','resume','late'):
    ls=read(f'verify-{state}.log').splitlines()
    check(ls[0].split()[:6]==['DroidVM','Alpine-KVM','RUNNING','crosvm','kvm',vm_pid] and
          ls[1].startswith('DroidSpaces alpine-ds RUNNING ') and ls[1].endswith('PID '+ds_pid)
          and set(['/dev/kvm','anon_inode:kvm-vcpu:0','anon_inode:kvm-vcpu:1','anon_inode:kvm-vm',
                   'kvm-check.bin: OK','ds-check.bin: OK',a['release']+' aarch64']).issubset(ls)
          and ls.count('42')==2,'app guest checks')
pause=data('pause.json')
check(all(pause[k] is True for k in ('suspended','container_hash','resumed','same_crosvm')) and
      pause['container_compute']==42 and pause['pause_observed_ms']>=500,'pause failed')
guest=read('eight.log').splitlines()
check(guest[1]==guest[-1]==vm_pid and float(guest[0].split()[0])<float(guest[-2].split()[0])
      and all(x in guest for x in ('Image: OK','linux: OK','ram.gz: OK','virt.dtb: OK',
      a['release'],'Enforcing','GUEST_CPU_TIMER_MASK=ff','GUEST_AFFINITY_PASS cpus=8 parent=0 child=7',
      'GUEST_TIMER_FORK_42_PASS 6.18.67+','guest PSCI shutdown')), 'additional eight-vCPU guest')
net=[dict(initiator=x,receiver=y,tcp_bytes_each_way=262144,udp_bytes_each_way=1200,
          full_payload_verified=True,ping_received=2) for x,y in [('vm','ds'),('ds','vm')]]
for when in ('first','late'):
    check(data(f'net-{when}.json')==net,'guest network mismatch')
mem=data('memory.json')
stored=data('buffers-start.json')
check(0<mem['start_s']<360<480<580<=mem['end_s'] and mem['bytes_each']==33554432 and
      mem['both_verified'] and set(stored)=={'vm','ds'} and
      all(re.fullmatch(r'[1-9]\d* [a-f0-9]{64}',v) for v in stored.values()) and
      stored==data('buffers-end.json'),'memory retention')
irq=json.loads(args.levels.read_text())
for phase in ('before','sustained'):
    for mode in ('direct','split'):
        check(irq[phase][mode]['passed']==list(range(8)), 'IRQFD test')
for pmu in ('pmu.log','late/pmu.log'):
    check(read(pmu).splitlines()==[a['release'],'_a','Enforcing','0-7']+
        [f'PMU cpu={i} advanced=1 stopped=1' for i in range(8)]+['PMU_PASS cpus=8','rc=0'],
        'PMU test')
print(json.dumps(dict(kernel=a['release'],image_sha256=sha(kernel),boot_sha256=sha(raw),
      next_boot='B',control_digest_verified=True,current_boot='A',guard='kernel',
      confirmed_at_s=confirmed['uptime_s'],su_uid=0,selinux='Enforcing',active=True,auto_timeout=False,
      awake_host=True,manual_suspend_count=b['suspends'],startup_lock_expired=True,
      window_s=[a['uptime_s'],b['uptime_s']],observations=len(rows),max_gap_s=round(max(gaps),2),
      same_android_services=True,same_watchdog=True,same_app_processes=True,app_disk=True,
      kvm_vcpus=[0,1],additional_vcpus=8,pmu_cpus=8,irqfd_passes=32,droidspaces=ds['version'],
      ds_checks=len(flags),ds_passed=35,memory=mem,pause=pause,network_rounds=2,
      tcp_verified_bytes=2097152,udp_verified_bytes=9600,icmp_replies=8,
      full_scan_samples=sum(row['full_scan'] for row in rows),guard_samples=b['guard']['samples'],
      peak_mC=b['guard']['max_chip'],peak_battery_dC=b['guard']['max_cell']),indent=2))
