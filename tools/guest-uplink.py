"""USB IPv4 access for two installed lab guests via an unprivileged passt instance."""
import argparse
import hashlib
import ipaddress
import json
import os
from pathlib import Path
import re
import shutil
import signal
import socket
import subprocess as sp
import time

TOOLS=Path(__file__).resolve().parent
ADB=['adb','-s',os.environ['ANDROID_SERIAL']]

def check(ok,msg):
    if not ok:
        raise RuntimeError(msg)

def shell(cmd):
    return sp.check_output(ADB+['shell','-T',cmd],timeout=8,text=True).strip()

def guest_address(helper,network):
    result=sp.check_output([TOOLS/helper,"ip -4 -o addr show dev eth0 |awk '{print $4}'"],
                           text=True,timeout=10).strip()
    nic=ipaddress.IPv4Interface(result)
    check(nic.network==ipaddress.IPv4Network(network) and int(nic.ip)-int(nic.network.network_address)>1
          and nic.ip!=nic.network.broadcast_address,'unexpected lab address')
    return str(nic.ip)

def ethernet_unused():
    return shell('test ! -e /sys/class/net/eth98 && echo free || :')=='free'


def ethernet_ready():
    return shell('ip -4 -o addr show dev eth98 2>/dev/null | grep -q "inet 10[.]231[.]97[.]2/30 " && '
                 'ip -4 route show table all | grep -q "^default via 10[.]231[.]97[.]1 dev eth98 " && '
                 'echo ready || :')=='ready'


def unused():
    return not shell('ip -4 rule show|grep -E "^(6101|6102):|lookup 6195($| )" || :; '
                     'ip -4 route show table 6195 2>/dev/null || :; '
                     'ls -d /sys/class/net/tun-chopin 2>/dev/null || :')

def processes():
    vm=shell('pidof crosvm || :')
    if not vm:
        return None
    items=json.loads(shell('/data/local/Droidspaces/bin/droidspaces show --json'))['running']
    matches=[x for x in items if x['name']=='alpine-ds']
    if not matches:
        return None
    container,=matches
    pid=str(int(container['pid']))
    check(vm.isdigit() and int(vm)>1 and int(pid)>1, 'ambiguous guest processes')
    check(shell('readlink /proc/'+vm+'/exe')=='/data/data/cn.classfun.droidvm/usr/bin/crosvm',
          'not the installed app')
    return vm,pid


def guest_ready(vm,ds):
    expected=[(6101,'br-lab',vm),(6102,'ds-br0',ds)]
    rules=shell('ip -4 rule show')
    for pref,dev,ip in expected:
        if not re.search(r'^'+str(pref)+r':\s+from '+re.escape(ip)+r'(?:/32)? iif '+dev+
                         r' lookup 6195\s*$',rules,re.M):
            return False
        route=shell(f'ip -4 route get 1.1.1.1 from {ip} iif {dev} 2>/dev/null || :')
        if ' via 10.231.96.1 dev tun-chopin table 6195' not in route:
            return False
    return True


def main():
    ap=argparse.ArgumentParser()
    ap.add_argument('binary',type=Path)
    ap.add_argument('--seconds',type=int,default=0,help='optional automatic test shutdown')
    ap.add_argument('--android',action='store_true',help='connect Android via EthernetTracker instead')
    args=ap.parse_args()
    check(args.seconds>=0 and os.geteuid()!=0 and shutil.which('passt'),'run as a user with passt')
    check(shell('getprop ro.product.device')=='chopin' and shell('getprop ro.boot.slot_suffix')=='_a'
          and shell('getprop sys.boot_completed')=='1' and shell('getenforce')=='Enforcing'
          and shell('cat /sys/firmware/chopin_session').startswith('active=1 stopping=0 ')
          and (args.android or shell('cat /proc/sys/net/ipv4/ip_forward')=='1'),'not in the lab host session')
    if args.android:
        check('Ethernet State: enabled' in shell('dumpsys ethernet'),'Android Ethernet disabled')
        free=ethernet_unused
        ready=ethernet_ready
        params=['--android']
        subnet='10.231.97'
        network=['--no-dhcp-search','-D','1.1.1.1']
        label='ANDROID'
    else:
        free=unused
        pids=processes()
        check(pids is not None,'start both lab guests before connecting')
        vm=guest_address('guest-console.py','192.168.189.0/24')
        ds=guest_address('container-exec.sh','172.28.0.0/16')
        def ready():
            return processes()==pids and guest_ready(vm,ds)
        params=[vm,ds]
        subnet='10.231.96'
        network=['--no-dhcp']
        label='GUEST'
    check(free(),'routing table, policy or interface already occupied')
    check(not any(line.startswith(subnet+'.') for line in shell('ip -4 route show table all').splitlines()),
          'address collision')
    active=True
    def stop(*_):
        nonlocal active
        active=False
    for sig in (signal.SIGINT,signal.SIGTERM,signal.SIGHUP):
        signal.signal(sig,stop)
    root=shell('mktemp -d /data/local/tmp/chopin-net.XXXXXXXX')
    check(re.fullmatch('/data/local/tmp/chopin-net[.][a-zA-Z0-9]{8}',root),'temporary directory')
    staged=True
    left,right=socket.socketpair()
    device=stack=None
    try:
        sp.run(ADB+['push',args.binary,root+'/bridge'],check=True,timeout=12,stdout=sp.DEVNULL)
        check(shell(f'sha256sum {root}/bridge').split()[0]==hashlib.sha256(args.binary.read_bytes()).hexdigest(),
              'Android executable mismatch')
        shell(f'chmod 700 {root}/bridge')
        check(free(),'routing conflict')
        stack=sp.Popen(['passt','-f','-q','-4','-F',str(left.fileno()),'-t','none','-u','none',
                        '--no-map-gw',*network,'-m','1500','-a',subnet+'.2/30','-g',subnet+'.1'],
                       pass_fds=(left.fileno(),),stdin=sp.DEVNULL)
        left.close()
        time.sleep(.35)
        check(stack.poll() is None,'passt did not start')
        device=sp.Popen(ADB+['shell','-T','exec',root+'/bridge',*params],stdin=right,stdout=right)
        right.close()
        for _ in range(90 if args.android else 25):
            check(stack.poll() is None and device.poll() is None,'USB link setup failed')
            if ready():
                break
            time.sleep(.15)
        else:
            raise RuntimeError('routing not active')
        # Release our staging directory while ADB is available. The running
        # process keeps its executable open until the stream closes.
        shell(f'rm {root}/bridge && rmdir {root}')
        staged=False
        print(f'USB_{label}_UPLINK_ACTIVE',flush=True)
        started=time.monotonic()
        next_check=started+10
        while active and (not args.seconds or time.monotonic()-started < args.seconds):
            if stack.poll() is not None or device.poll() is not None:
                raise RuntimeError('USB link closed')
            if time.monotonic()>=next_check:
                if not ready():
                    print('Lab endpoints changed, closing link',flush=True)
                    break
                next_check=time.monotonic()+10
            time.sleep(.5)
    finally:
        left.close()
        right.close()
        if stack and stack.poll() is None:
            stack.terminate()
            try:stack.wait(timeout=3)
            except sp.TimeoutExpired:
                stack.kill()
                stack.wait()
        if device and device.poll() is None:
            try:device.wait(timeout=5)
            except sp.TimeoutExpired:
                device.terminate()
                device.wait(timeout=3)
        if staged:
            shell(f'rm -f {root}/bridge; rmdir {root}')
        # DroidVM also injects its own br-lab subnet into active routing
        # tables. Wait for the daemon to retract that route. Never flush it.
        for _ in range(40):
            if free():
                break
            time.sleep(.5)
        else:
            raise RuntimeError('check guest link teardown')
        print(f'USB_{label}_UPLINK_CLEAN',flush=True)

if __name__=='__main__':
    main()
