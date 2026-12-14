"""Load just the signed G77 modules on a verified boot, or render offscreen."""
import argparse
import hashlib
import json
from pathlib import Path
import re
from first_stage_modules import modules
from hostctl import adb,digest,require,shell

p=argparse.ArgumentParser(description=__doc__)
p.add_argument('run',type=Path,help='paired private build with dist, image and KMI results')
p.add_argument('action',choices=['attach','render'])
p.add_argument('--egl',type=Path)
p.add_argument('--mode',choices=['gpu','gpu-padded','gpu-1080','gpu-allocator'],default='gpu-padded')
a=p.parse_args()
dist=a.run/'dist'
expected=digest(a.run/'image/boot.img')
kmi=json.loads((a.run/'kmi.json').read_text())
require(kmi['required']==10049 and not kmi['mismatches'],'KMI mismatch')
require(shell('getprop ro.product.device')=='chopin' and shell('getprop ro.boot.slot_suffix')=='_a'
        and shell('getenforce')=='Enforcing' and shell('getprop sys.boot_completed')=='1'
        and shell('id -u')=='0' and shell('sha256sum /dev/block/by-name/boot_a').split()[0]==expected,
        'incorrect boot')
require(shell('cat /proc/device-tree/mali@13000000/compatible').strip('\0')=='mediatek,mt6893-mali',
        'not the G77 device tree')


def healthy():
    values={k:int(v) for k,v in (item.split('=') for item in
            shell('cat /sys/firmware/chopin_session').split())}
    require(values['active']==1 and values['stopping']==0 and values['zones']==17 and
            0<values['peak']<78000 and 0<values['cell']<425 and
            0<=float(shell('cat /proc/uptime').split()[0])-values['last']<4,
            'session guard not ready')


healthy()
if a.action=='attach':
    release,files=modules(dist,gpu=True)
    require(shell('uname -r')==release and shell('cat /proc/sys/kernel/modules_disabled')=='0',
            'not a matching loadable kernel')
    manifest={}
    for row in (dist/'modules.sha256').read_text().splitlines():
        checksum,name=row.split()
        manifest[name]=checksum
    names=['gpu-sched.ko','chopin-mfg.ko','panfrost.ko']
    for name in names:
        require(hashlib.sha256(files[name]).hexdigest()==manifest[name],'module mismatch')
    source=dist
else:
    require(a.egl and shell('test -c /dev/dri/renderD128 && echo ok')=='ok','no render node')
    names=['libEGL_mesa.so','libGLESv1_CM_mesa.so','libGLESv2_mesa.so','libgallium_dri.so','egl-import']
    source=a.egl
    if (source/'libdrm_chopin.so').is_file():
        names.append('libdrm_chopin.so')

dest=shell('mktemp -d /data/local/tmp/chopin-g77.XXXXXXXX')
require(re.fullmatch('/data/local/tmp/chopin-g77[.][a-zA-Z0-9]{8}',dest),'unexpected temp name')
try:
    for name in names:
        adb('push',str(source/name),dest+'/'+name,timeout=22)
        require(shell('sha256sum '+dest+'/'+name).split()[0]==hashlib.sha256((source/name).read_bytes()).hexdigest(),
                'USB transfer error')
    if a.action=='attach':
        for name in names:
            mod=name.replace('-','_').split('.')[0]
            if shell('test -e /sys/module/'+mod+' && echo loaded || true')=='loaded':
                continue
            healthy()
            print('inserting',name,flush=True)
            shell('insmod '+dest+'/'+name,timeout=28)
            if mod=='chopin_mfg':
                require(shell('test -d /sys/bus/platform/devices/13fbf000.g3d_config/driver && echo ok')=='ok',
                        'clock provider not bound')
        print(shell('ls -lZ /dev/dri;readlink /sys/class/drm/renderD128/device/driver'))
    else:
        require(a.mode.startswith('gpu'),'expected hardware')
        cmd=f'cd {dest} && chmod 700 egl-import && export LD_LIBRARY_PATH={dest} EGL_LOG_LEVEL=debug; '
        output=adb('shell','-T',cmd+'timeout -k 2 25 ./egl-import --'+a.mode,timeout=34)
        print(output.decode().strip())
        require(b'AHB_RGBA_' in output and b'_PASS' in output,'no framebuffer evidence')
    healthy()
finally:
    shell('cd '+dest+' && rm -f '+' '.join(names)+' && cd / && rmdir '+dest)
