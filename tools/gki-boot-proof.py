"""Reduce the local build + first boot capture to publishable evidence."""
import argparse
import hashlib
import json
from pathlib import Path
import re
from hostctl import digest,require

p=argparse.ArgumentParser()
p.add_argument('run',type=Path)
args=p.parse_args()
run=args.run


def read(name):
    return (run/name).read_text()


def load(name):
    return json.loads(read(name))


audit=load('audit.json')
kmi=load('kmi.json')
layout=load('proof/layout.json')
modules=load('image/modules.json')
require(kmi==load('proof/kmi.json') and not kmi['mismatches'] and
        kmi['present']==kmi['required']==10049 and not read('proof/reference.diff'),'KMI reference')
require(read('proof/host.diff').strip()==(Path(__file__).resolve().parents[1]/'test/gki-layout.diff').read_text().strip(),
        'review STG differences')
require(len(layout)==17 and sum(x['preserved_offsets'] for x in layout.values())==1076,'BTF coverage')
sha=digest(run/'image/boot.img')
require('inactive boot_a verified '+sha in read('start.log') and
        'HOST_ACTIVE_NEXT_B' in read('start.log') and
        '[1, 0, 2, 0, 1, 1]' in read('start.log') and 'NEXT_B_VERIFIED' in read('boot/fallback.log'),
        'boot metadata')
require(hashlib.sha256((run/'dist/Image').read_bytes()).hexdigest()==audit['image_sha256'],'Image')
lines=read('boot.summary').splitlines()
require(lines[:7]==['Enforcing','0','_a','1','11201000.mtu3_0','adb','configured'],'USB and Android')
swap=lines[8].split()
require(swap[0]=='/dev/block/zram0' and int(swap[2])>0 and '[zstd]' in lines[11], 'zram')
require(lines[13:18]==['0',modules['release'],'/dev/kvm','/dev/vhost-net','/dev/vhost-vsock'],
        'kernel evidence')
require(lines[18].startswith('active=1 stopping=0 ') and 'zones=17 ' in lines[18] and lines[19]=='running',
        'session not confirmed')
live={row.split()[0] for row in lines[20:] if row.endswith(' Live')}
for name,sha256 in modules['modules'].items():
    require(name[:-3].replace('-','_') in live,'missing '+name)
    require(hashlib.sha256((run/'dist'/name).read_bytes()).hexdigest()==sha256,'module digest')
match=re.search(r'ZRAM_PASS written=(\d+) compressed=(\d+)',read('new-probe/boot.log'))
require(match and 'GKI_TEST_PASSED' in read('new-probe/boot.log'),'storage test')
require(not re.search(r'WARNING: CPU:|kernel BUG|UBSAN:|module verification failed|Kernel panic',
                      read('early.log')+read('after.log')),'check boot warnings')
print(json.dumps(dict(boot_sha256=sha, image_sha256=audit['image_sha256'], kernel=modules['release'],
                      ack_commit=audit['ack_commit'],pinned_projects=audit['pinned_projects'],
                      config_entries=audit['checked_config'],current='A',next_boot='B',android_boot=True,
                      selinux=lines[0],su_uid=int(lines[1]),native_udc=lines[4],usb_state=lines[6],
                      active_session=True,live_modules=len(live),module_sha256=modules['modules'],
                      vm_nodes=lines[15:18],kernel_taint=int(lines[13]),
                      zram=dict(algorithm='zstd',size_bytes=int(lines[9]),swap_kib=int(swap[2]),
                                used_kib=int(swap[3]),backing_device=lines[12].startswith('/dev/block/')),
                      qemu_zram=dict(payload_bytes=int(match[1]),compressed_bytes=int(match[2])),
                      wifi_functional_test=False),indent=2))
