"""Sanitize and cross-check a single Android runtime capture. No network access."""
import argparse
import gzip
import hashlib
import json
import re
import struct
from pathlib import Path

p = argparse.ArgumentParser()
p.add_argument("capture", type=Path)
p.add_argument("boot", type=Path)
p.add_argument("image", type=Path)
args = p.parse_args()

def read(name):
    return (args.capture/name).read_text(errors="replace").replace('\r','')

def verify(ok, msg):
    if not ok:
        raise SystemExit(msg)

def pair(name):
    s = read(name)
    verify(re.search(r'"state"\s*:\s*"running"',s), "No running DroidVM")
    for line in s.splitlines():
        if '"running":[' in line:
            active=json.loads(line)["running"]
            match=next((v for v in active if v["name"]=="alpine-ds"),None)
            verify(match and int(match["pid"])>0,"No Alpine container")
            return int(match["pid"])
    raise SystemExit("No container status in "+name)

boot=args.boot.read_bytes()
verify(boot[:8]==b"ANDROID!" and struct.unpack_from("<II",boot,36)==(2048,2),"boot header mismatch")
size=struct.unpack_from("<I",boot,8)[0]
image=args.image.read_bytes()
verify(gzip.decompress(boot[2048:2048+size])==image, "wrong Image")
host=read("state.log").splitlines()
verify(re.fullmatch(r"6\.18\.\d+-android17-6[-a-z0-9.]*",host[0]),"unexpected host")
verify(("Linux version "+host[0]+" ").encode() in image, "uname mismatch")
verify(host[1:4]==["Enforcing","0","0"],"ADB, su or SELinux changed")
verify(" /data f2fs rw," in host[4],"data not mounted rw")
verify(pair("status.log")==pair("concurrent-end.log"),"container restarted")
fds=read("kvm-fds.log")
verify(re.search(r"crosvm .*--name Alpine-KVM .*--hypervisor kvm",read("daemon.log")), "DroidVM crosvm launch missing")
verify("/dev/kvm" in fds and "anon_inode:kvm-vm" in fds,"no VM")
cpus=sorted({int(v) for v in re.findall(r"anon_inode:kvm-vcpu:(\d+)",fds)})
verify(cpus==[0,1],"need two vCPUs")
v=read("vm-test.log").splitlines()
c=read("ds-concurrent.log").splitlines()
verify(re.fullmatch(r'[0-9]+\.[0-9.]+-[0-9]+-virt',v[0]) and
       v[1:3]==["kvm-check.bin: OK","42"],"VM task failed")
verify(c[:3]==[host[0],"ds-check.bin: OK","42"],"container task failed")
ds=json.loads(read("ds.json"))
verify(ds.get("requirements_met")==1 and re.fullmatch(r"[0-9.]+",ds["version"]),"DS check failed")
caps=[k for k in ds if k not in ("requirements_met","version")]
console=read("android-kmsg.log")
end=read("end.log")
verify(host[0] in end, "missing end-of-run identity")
verify(re.search(r'"state"\s*:\s*"stopped"',end) and "NONE" in end,"guest cleanup missing")
verify("Container 'alpine-ds' stopped" in read("ds-stop.log"),"container cleanup missing")
extended = {}
if (args.capture/'pm-ident-after.log').is_file():
    def identity(stage):
        fields = read('pm-ident-' + stage + '.log').splitlines()
        verify(len(fields) == 3 and all(re.fullmatch(r'[1-9]\d* \d+', x)
               for x in fields[1:]), 'invalid process identifiers')
        return float(fields[0].split()[0]), fields[1:]
    start, held = identity('before')
    stop, resumed = identity('after')
    verify(held == resumed and stop > start and held[0] != held[1], 'process changed')
    verify(int(held[1].split()[0]) == pair("status.log"), 'unexpected container')
    verify(read('net-start.log').splitlines()[2] == held[0].split()[0] ==
           read('net-end.log').splitlines()[2], 'unexpected crosvm')
    verify(read('vm-after-pm.log').splitlines()[:2] == ['kvm-check.bin: OK', '42'] and
           read('ds-after-pm.log').splitlines()[:2] == ['ds-check.bin: OK', '42'],
           'guest workload did not recover')
    def pm_log(name):
        return (args.capture.parent / ('pm-' + name + '.log')).read_text().splitlines()
    a, b = pm_log('before'), pm_log('after')
    verify(a[:3] == b[:3] == [host[0], '_a', '1'], 'wrong Android suspend trial')
    verify(start <= float(a[3].split()[0]) < float(b[3].split()[0]) <= stop,
           'guest evidence does not bracket sleep')
    verify(int(b[5]) == int(a[5]) + 1 and 'rc=0' in pm_log('return'),
           'suspend did not complete')
    extended['across_host_suspend'] = dict(same_crosvm=True, same_container=True,
        checked_start_times=True, repeated_hashes=True, vm_python=42, ds_python=42)
if (args.capture/'net.json').exists():
    runs = json.loads(read('net.json'))
    expected = [dict(initiator=a, receiver=b, tcp_bytes_each_way=262144, udp_bytes_each_way=1200,
                     full_payload_verified=True, ping_received=2) for a,b in [('vm','ds'),('ds','vm')]]
    verify(runs == expected, "missing bidirectional transfer receipts")
    first, last = [read(name).splitlines() for name in ('net-start.log','net-end.log')]
    verify(float(first[0].split()[0]) < float(last[0].split()[0]), "negative test duration")
    verify(first[2] == last[2] and first[2].isdigit(), "crosvm changed during transfer")
    extended['network'] = dict(icmp_replies=4, tcp_total_bytes=1048576, udp_total_bytes=4800,
                               bidirectional_initiation=True, exact_bytes=True,
                               both_after_boot=first[1] == last[1] == '1')
    limits = read("limits.log")
    verify(limits.splitlines()[:3] == ['536870912', '256', '0'],
           "unexpected memory, process or swap limit")
    extended['limits'] = dict(memory_bytes=536870912, pids=256, swap_bytes=0,
                              seccomp_filter=bool(re.search(r'Seccomp:\s*2\b',limits)),
                              devpts='CONTAINER_DEVPTS_OK' in limits,
                              cpu_max_missing='cpu.max: No such file' in limits)
    if (args.capture/'cfs.log').exists():
        lines = read('cfs.log').splitlines()
        v1 = dict(line.split('=', 1) for line in lines if '=' in line)
        for field in ('cpu.cfs_quota_us', 'cpu.cfs_period_us'):
            verify(v1.get(field, '').isdigit(), "CPU bandwidth not readable")
        verify(v1.get('memory.max') == '536870912' and v1.get('memory.swap.max') == '0'
               and v1.get('pids.max') == '256', 'cgroup values differ on the host')
        extended['limits'].update(cpu_v1_quota_us=int(v1['cpu.cfs_quota_us']),
                                  cpu_v1_period_us=int(v1['cpu.cfs_period_us']))
    if (args.capture/'pause.json').exists():
        pause = json.loads(read('pause.json'))
        verify(pause.get("suspended") is True and pause.get("resumed") is True and
               pause.get("same_crosvm") is True and pause.get("container_hash") is True and
               pause.get("container_compute") == 42 and pause.get("pause_observed_ms", 0) >= 500,
               "pause/resume check incomplete")
        extended['vm_pause'] = dict(same_crosvm=True, container_check_during_pause=True,
                                    resumed_before_network=True,
                                    observed_ms=int(pause['pause_observed_ms']))
        up = read("up.log")
        bridge = up.find('Bridge and DHCP ready')
        started = re.search(r'"success"\s*:\s*true', up)
        extended['network_ready_before_start'] = bool(
            started and 0 <= bridge < started.start() and 'Auto-up pending' not in up)
        if 'Auto-up pending' in up:
            extended['bridge_confirmed_after_activation'] = bool(
                started and bridge > started.end() and 'Bridge failed to activate' not in up)
        extended['started_first_try'] = ('RETRY' not in up and 'failed to start VM' not in up
                                        and bool(re.search(r'"success"\s*:\s*true', up)))
print(json.dumps({
    **extended,
    "image_sha256": hashlib.sha256(image).hexdigest(),
    "boot_sha256": hashlib.sha256(boot).hexdigest(),
    "kernel":host[0],"selinux":host[1],"adb_uid":int(host[2]),"su_uid":int(host[3]),
    "data_rw_f2fs":True,"native_bpf_version":bool(re.search(r"NetBpfLoad: .*kver:61200[0-9a-f]{2}",console)),
    "netd_oneshot_ok":bool(re.search(r"Service 'netd1shot'.*exited with status 0 ",console)),
    "ksud_post_fs_data_ok":bool(re.search(r"ksud post-fs-data.*exited with status 0 ",console)),
    "concurrent":True, "vm_backend":"DroidVM crosvm", "guest_kernel":v[0],
    "kvm_vcpus":cpus, "vm_check_file":True,"vm_python":42,
    "droidspaces":ds["version"],"ds_check_file":True,"ds_python":42,
    "ds_checks":len(caps),"ds_passed":sum(ds[k]==1 for k in caps),
    "both_stopped":True, "trial_timer_built_in":b"chopin: single Android lab boot" in image,
    "android_boot_completed":bool(re.search(r"^1$",read("after.log").split("\n")[0])),
},indent=2))
