"""Rebuild the 64-bit platform/vendor libui with Soong's LEGACY_GRALLOC flag.

Run from a matching built Android root, with trusted Ninja command lines in
compile, link, strip order. Keep all modified outputs outside the Android tree.
"""
from pathlib import Path
import os
import shlex
import subprocess
import sys

commands = Path(sys.argv[1]).read_text().splitlines()
base = Path(sys.argv[2]).resolve()
if len(commands)!=6:
    raise SystemExit("Need two libui builds, three commands each")
for index in (0,3):
    cc,ld,strip = map(shlex.split,commands[index:index+3])
    partition = "vendor" if "/android_vendor_arm64" in ' '.join(cc) else "system"
    out=base/partition
    out.mkdir(parents=True,exist_ok=True)

    def replace(args,opt,name):
        pos=args.index(opt)+1
        old=args[pos]
        args[pos]=str(out/name)
        return old

    obj=replace(cc,'-o','GraphicBufferMapper.o')
    replace(cc,'-MF','GraphicBufferMapper.d')
    cc.append('-DLEGACY_GRALLOC')
    rsp=next(s for s in ld if s.startswith('@'))
    text=Path(rsp[1:]).read_text()
    assert text.count(obj)==1 and obj.endswith('/GraphicBufferMapper.o')
    (out/'libui.rsp').write_text(text.replace(obj,str(out/'GraphicBufferMapper.o')))
    ld[ld.index(rsp)]='@'+str(out/'libui.rsp')
    old=replace(ld,'-o','libui.unstripped')
    assert replace(strip,'-i','libui.unstripped')==old
    replace(strip,'-o','libui.so')
    replace(strip,'-d','libui.d')
    for cmd in (cc,ld,strip):
        env=os.environ.copy()
        while '=' in cmd[0]:
            key,val=cmd.pop(0).split('=',1)
            env[key]=val
        subprocess.run(cmd,env=env,check=True)
