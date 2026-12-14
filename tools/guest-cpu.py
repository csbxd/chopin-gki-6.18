"""Check the Android CPU quota and measure execution inside both guests."""
import argparse
from concurrent.futures import ThreadPoolExecutor
import json
from guest_pair import pair
from hostctl import shell, require, cpu_limit

p=argparse.ArgumentParser()
p.add_argument('cpus',type=int,choices=range(1,9),help='expected container CPU quota')
cpus=p.parse_args().cpus

def check():
    require(shell('getprop ro.product.device')=='chopin' and shell('getprop ro.boot.slot_suffix')=='_a' and
            shell('cat /sys/firmware/chopin_session').startswith('active=1 stopping=0 '),'host inactive')
    return cpu_limit(cpus)

before=check()
pid=shell('pidof crosvm')
require(pid.isdigit(),'expected one crosvm')
# Sample both vCPU threads and the container's session cgroup on the same clock.
# Keep task IDs and raw counters local. A guest clock alone cannot show overlap.
command="""set -e
for d in /proc/"""+pid+"""/task/*; do
    read name < $d/comm
    case $name in crosvm_vcpu0) a=$d;; crosvm_vcpu1) b=$d;; esac
done
test -n "$a" && test -n "$b" || exit 1
for i in $(seq 1 38); do
    read t _ < /proc/uptime
    read x _ < $a/schedstat
    read y _ < $b/schedstat
    read key z < /sys/fs/cgroup/droidspaces/alpine-ds/ds-enter/cpu.stat
    test "$key" = usage_usec
    echo "$t $x $y $z"
    sleep 0.2
done"""
with ThreadPoolExecutor(max_workers=1) as pool:
    samples=pool.submit(shell,command,14)
    report=pair('guest-cpu.py')
    rows=[tuple(map(float,row.split())) for row in samples.result().splitlines()]
require(pid==shell('pidof crosvm') and len(rows)==38,'unstable CPU sampler')
common=[]
for left,right in zip(rows,rows[1:]):
    elapsed,x,y,used=(b-a for a,b in zip(left,right))
    ratios=[x/1e9/elapsed,y/1e9/elapsed,used/1e6/elapsed]
    if 0.15<elapsed<0.4 and min(ratios[:2])>.2 and ratios[2]>.5:
        common.append(dict(ms=round(1000*elapsed),vcpu0=round(ratios[0],3),
                           vcpu1=round(ratios[1],3),ds=round(ratios[2],3)))
require(len(common)>=3,'too few intervals with both vCPUs and container busy')
report['overlap_cpu_per_wall']=common
require(check()==before,'container limits changed during work')
for role,n in [('vm',2),('ds',cpus)]:
    row=report[role]
    require(len(set(row['cpus']))==n and len(row['verified_blocks'])==n and
            min(row['verified_blocks'])>0 and (n==1 or row['cpu_per_wall']>1.1),
            role+' did not demonstrate expected parallelism')
report['android_ds_cpu_us']=before
print(json.dumps(report,indent=2))
