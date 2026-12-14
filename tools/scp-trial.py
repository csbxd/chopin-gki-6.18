"""Check the observed chopin SCP layout before one bounded IMU request."""
import argparse
from pathlib import Path
from hostctl import check_pair, digest, meta, require, shell, state

DEVICE='/sys/bus/platform/devices/10500000.chopin-scp'
SCP='0c8ed36791aca71299f13b59d73d2f6aa0621dadd971123ae080cc4f4c2ce860'


def preflight(image,control):
    require(shell('getprop ro.product.device')=='chopin' and shell('getprop ro.boot.slot_suffix')=='_a'
            and shell('getprop sys.boot_completed')=='1' and shell('getenforce')=='Enforcing'
            and shell('getprop init.svc.watchdogd')=='running' and shell('id -u')=='0'
            and shell('uname -r').startswith('6.18.67-android17-6-')
            and shell('cat /proc/sys/kernel/tainted')=='0', 'unexpected running system')
    require(digest(image)!=digest(control), 'expected two different boot images')
    for suffix,path in [('a',image),('b',control)]:
        for name,expected in [('boot',digest(path)),('scp',SCP)]:
            node=f'/dev/block/by-name/{name}_{suffix}'
            require(shell('sha256sum '+node).split()[0]==expected,'unmatched '+node)
    check_pair(meta(),0)
    require(state()==[1,0,2,0,1,1],'B must be the next boot')
    data=shell('cat '+DEVICE+'/handoff')
    for marker in ('image_reserved=1 share_reserved=1',
                   'mux=100 enable=0 safe=0 pd0=0 pd1=0 l1=0 tail=0',
                   'reset=ff00,ff00 status=0,0 pc_changed=0,0 reboot=0',
                   'shared_window=0 size=0',
                   'loader=9fa00000/2000 firmware=9fa02000/14d800 pool=9fc00000/5a880 backup=9fcb5800 abi=38'):
        require(marker in data, 'SCP handoff differs from the recorded boot')
    require(shell('cat '+DEVICE+'/result').startswith('attempted=0 '),'already attempted')
    guard=shell('cat /sys/firmware/chopin_session')
    fields=dict(p.split('=') for p in guard.split())
    require(fields['active']=='1' and fields['stopping']=='0' and fields['zones']=='17'
            and 0<int(fields['peak'])<73000 and 0<int(fields['cell'])<415
            and int(fields['level'])>45, 'temperature or session gate')
    print(guard, data, sep='\n',flush=True)


if __name__=='__main__':
    p=argparse.ArgumentParser()
    p.add_argument('image',type=Path)
    p.add_argument('control',type=Path)
    p.add_argument('--sample',action='store_true')
    args=p.parse_args()
    preflight(args.image,args.control)
    if args.sample:
        ret=shell('cd '+DEVICE+' && (echo accelerometer >measure) 2>/dev/null; echo $?',timeout=20)
        print(shell('cd '+DEVICE+' && cat result handoff'))
        print(shell('cat /sys/firmware/chopin_session'))
        require(shell('cat /proc/sys/kernel/tainted')=='0','check kernel log')
        require(ret=='0','sample request failed, inspect the result counters')
