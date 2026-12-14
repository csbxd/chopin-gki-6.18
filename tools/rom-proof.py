"""Collect aggregate evidence from a supervised chopin Android boot."""
from argparse import ArgumentParser
from pathlib import Path
import hashlib
import json
import re
from hostctl import digest, require, shell, state

p=ArgumentParser()
p.add_argument('run',type=Path)
p.add_argument('--manual',type=Path,help='directory with standalone EGL result')
a=p.parse_args()
path=a.run
sha=digest(path/'image/boot.img')
kmi=json.loads((path/'kmi.json').read_text())
modules=json.loads((path/'image/modules.json').read_text())
require(kmi['required']==10049 and not kmi['mismatches'] and kmi['moved']==0,'KMI')
require(shell('getprop ro.product.device')=='chopin' and shell('getprop ro.boot.slot_suffix')=='_a'
        and shell('getprop sys.boot_completed')=='1' and shell('getprop init.svc.watchdogd')=='running'
        and shell('getenforce')=='Enforcing' and shell('id -u')=='0','wrong system')
require(state()==[1,0,2,0,1,1] and shell('sha256sum /dev/block/by-name/boot_a').split()[0]==sha,
        'boot image or fallback')
guard=shell('cat /sys/firmware/chopin_session')
require(guard.startswith('active=1 stopping=0 '),'guard inactive')
active=set(shell("awk '$5==\"Live\" {print $1}' /proc/modules").split())
for name in modules['modules']:
    require(name[:-3].replace('-','_') in active, 'missing '+name)
uptime=float(shell('cat /proc/uptime').split()[0])
media={s:shell('getprop init.svc.'+s) or 'not started' for s in
       ['cameraserver','camerahalserver','vpud','miteelog']}
keys=shell('getevent -pl')
volume=next((line for line in keys.splitlines() if 'KEY_VOLUMEDOWN' in line and 'KEY_VOLUMEUP' in line),None)
require(volume and 'mtk-kpd' in shell('dumpsys input |grep mtk-kpd'),'volume matrix absent')
sf=shell("dumpsys SurfaceFlinger |grep -m1 '^GLES:'")
require(re.fullmatch(r'GLES: [A-Za-z0-9, ()._+-]+',sf),'unexpected renderer')
render=shell("readlink /sys/class/drm/renderD128/device/driver || true").split('/')[-1]
jobs=shell("grep 'panfrost-job' /proc/interrupts || true")
count=sum(int(n) for n in jobs.split()[1:9]) if jobs else 0
report=dict(boot_sha256=sha,kernel_sha256=hashlib.sha256((path/'dist/Image').read_bytes()).hexdigest(),
            kernel=shell('uname -r'),boot_slot='A',next_boot='B',uptime_s=uptime,
            kmi_matched=kmi['present'],first_stage_modules=len(modules['modules']),
            selinux='Enforcing',kernel_taint=int(shell('cat /proc/sys/kernel/tainted')),
            vendor_services=media,volume_keys_registered=True,physical_press_verified=False,
            surfaceflinger=sf,render_driver=render,job_interrupts=count)
if a.manual:
    data=(a.manual/'render---mode-gpu-padded.log').read_text()
    for marker in ('renderer Mali-G77 MC9 (Panfrost)','PBUFFER_RGBA_PASS',
                   'buffer 1080x2400 stride 1088','AHB_RGBA_1080x2400_PASS'):
        require(marker in data,'standalone GPU probe incomplete')
    require(count>0 and render=='panfrost','jobs not observed')
    report['standalone_dma_buf']=dict(width=1080,height=2400,stride=1088,rgba_verified=True)
print(json.dumps(report,indent=2))
