"""Link the speaker HAL using this ROM's arm32 vendor Soong toolchain and libraries."""
import os
from pathlib import Path
import shlex
import subprocess as sp
import sys

commands,out = map(lambda p:Path(p).resolve(),sys.argv[1:3])
out.mkdir(parents=True,exist_ok=True)
cc,ld,strip=[shlex.split(l) for l in commands.read_text().splitlines()]
if cc[-1]!='hardware/libhardware/modules/audio/audio_hw.c' or 'android_vendor_arm_armv8' not in cc[cc.index('-o')+1]:
    raise SystemExit("expected vendor arm32 primary audio commands")
source=Path(__file__).resolve().parents[1]/'chopin/primary-audio.c'


def use(args,flag,name):
    idx=args.index(flag)+1
    old=args[idx]
    args[idx]=str(out/name)
    return old


cc[-1]=str(source)
cc.append('-Iexternal/tinyalsa/include')
if '--mic' in sys.argv[3:]:
    cc.append('-DCHOPIN_MIC=1')
obj=use(cc,'-o','primary.o')
use(cc,'-MF','primary.d')
rsp=next(item for item in ld if item.startswith('@'))
data=Path(rsp[1:]).read_text()
if data.count(obj)!=1:
    raise SystemExit('missing Soong object')
tiny=Path('out/target/product/chopin/vendor/lib/libtinyalsa.so')
if not tiny.exists():
    raise SystemExit('need tinyalsa in vendor/lib')
(out/'primary.rsp').write_text(data.replace(obj,str(out/'primary.o')+' '+str(tiny)))
ld[ld.index(rsp)]='@'+str(out/'primary.rsp')
name='audio.primary.mt6893.so'
ld[ld.index('-Wl,-soname,audio.primary.default.so')]='-Wl,-soname,'+name
original=use(ld,'-o','unstripped.so')
if use(strip,'-i','unstripped.so')!=original:
    raise SystemExit('unexpected strip target')
use(strip,'-o',name)
use(strip,'-d','strip.d')
for cmd in [cc,ld,strip]:
    env=os.environ.copy()
    while '=' in cmd[0]:
        k,v=cmd.pop(0).split('=',1)
        env[k]=v
    sp.run(cmd,check=True,env=env)
