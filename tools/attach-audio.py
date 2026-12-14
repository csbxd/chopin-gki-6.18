"""Stage a signed, matching ASoC driver set for a single Android engineering boot."""
import argparse
import hashlib
import json
import re
from pathlib import Path

from audio_board import AUDIO_MODULES
from first_stage_modules import modules
from hostctl import adb, digest, require, shell

p = argparse.ArgumentParser(description=__doc__)
p.add_argument('run',type=Path)
p.add_argument('--through',choices=['clocks','amplifiers','card'],default='card')
args=p.parse_args()
dist=args.run/'dist'
report=json.loads((args.run/'kmi.json').read_text())
require(report['required']==10049 and not report['mismatches'],'KMI check')
require(shell('getprop ro.product.device')=='chopin' and shell('getprop ro.boot.slot_suffix')=='_a'
        and shell('getprop sys.boot_completed')=='1' and shell('getenforce')=='Enforcing'
        and shell('id -u')=='0' and shell('sha256sum /dev/block/by-name/boot_a').split()[0]==
        digest(args.run/'image/boot.img'), 'host image mismatch')
release,files=modules(dist,gpu=True,audio=True)
require(shell('uname -r')==release and shell('cat /proc/sys/kernel/modules_disabled')=='0' and
        'chopin-i2c6-speakers' in shell('cat /sys/bus/i2c/devices/i2c-*/name'),
        'speaker adapter unavailable')
targets=[Path(x).name for x in AUDIO_MODULES]
order=[m for m in files['modules.load'].decode().splitlines() if m in targets]
require(len(order)==len(targets),'module plan incomplete')
last={'clocks':'clk-mt6893-afe.ko','amplifiers':'snd-soc-cs35l41-i2c.ko','card':'mt6893-mt6359.ko'}
order=order[:order.index(last[args.through])+1]
sums={n:s for s,n in (row.split() for row in (dist/'modules.sha256').read_text().splitlines())}
for name in order:
    require(hashlib.sha256(files[name]).hexdigest()==sums[name],'module changed')

dest=shell('mktemp -d /data/local/tmp/chopin-audio.XXXXXXXX')
require(re.fullmatch(r'/data/local/tmp/chopin-audio[.][A-Za-z0-9]{8}',dest),'temp path')
try:
    for name in order:
        mod=name[:-3].replace('-','_')
        if shell('test -d /sys/module/'+mod+' && echo loaded || :')=='loaded':
            continue
        target=dest+'/'+name
        adb('push','-q',dist/name,target,timeout=15)
        require(shell('sha256sum '+target).split()[0]==sums[name],'transfer failed')
        stat=dict(w.split('=') for w in shell('cat /sys/firmware/chopin_session').split())
        require(stat['active']=='1' and stat['stopping']=='0' and stat['zones']=='17' and
                0<int(stat['cell'])<415 and 0<int(stat['peak'])<78000 and
                0<=float(shell('cat /proc/uptime').split()[0])-int(stat['last'])<4,
                'thermal monitor not ready')
        print('load',name,flush=True)
        shell('insmod '+target,timeout=30)
        require(shell('test -d /sys/module/'+mod+' && echo ok || :')=='ok','missing module')
    print(shell('cat /proc/asound/cards;cat /proc/asound/pcm;cat /proc/sys/kernel/tainted'))
finally:
    shell('cd '+dest+' && rm -f '+' '.join(order)+' && cd / && rmdir '+dest)
