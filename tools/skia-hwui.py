"""Relink the matching arm64 HWUI with one Mali scratch-texture policy change.

From the corresponding Android tree, give the trusted Ninja -t commands dump
for the installed system/lib64/libhwui.so and an empty external output path.
All products and response files from the original ROM remain untouched.
"""
import hashlib
import os
from pathlib import Path
import shlex
import subprocess
import sys


def require(ok,why):
    if not ok:
        raise ValueError(why)


def run(cmd):
    env=os.environ.copy()
    while '=' in cmd[0]:
        k,v=cmd.pop(0).split('=',1)
        env[k]=v
    subprocess.run(cmd,env=env,check=True)


def setopt(cmd,opt,path):
    require(cmd.count(opt)==1,'missing or repeated '+opt)
    idx=cmd.index(opt)+1
    old=cmd[idx]
    cmd[idx]=str(path)
    return old


def change_response(cmd,from_path,to_path,output):
    arg,=[a for a in cmd if a.startswith('@')]
    contents=Path(arg[1:]).read_text()
    require(contents.split().count(from_path)==1 and contents.count(from_path)==1,
            'unexpected response file')
    output.write_text(contents.replace(from_path,str(to_path)))
    cmd[cmd.index(arg)]='@'+str(output)


def abi(lib):
    nm='prebuilts/clang/host/linux-x86/clang-r596125/bin/llvm-nm'
    names=subprocess.check_output([nm,'-D','--format=posix',lib],text=True)
    return sorted(tuple(x.split()[:2]) for x in names.splitlines())


def main(commands,dest):
    require(not dest.is_relative_to(Path.cwd()) and not any(c.isspace() for c in str(dest)),
            'use a separate output directory')
    source=Path('external/skia/src/gpu/ganesh/gl/GrGLCaps.cpp')
    base=Path('out/target/product/chopin/system/lib64/libhwui.so')
    for path,digest in [(source,'1b5d10b9f5f8bc4769771e7a255525eaa86f08b9c60d19d15ed8982069a4bd19'),
                        (base,'85c2c9f6aab1fdd7415f540acbe0a4e5aedce4271422c459e53d4e039f22da1c')]:
        require(hashlib.sha256(path.read_bytes()).hexdigest()==digest,'unknown ROM input')
    with commands.open() as f:
        rows=[line for line in f if any(tag in line for tag in (
            'GrGLCaps.cpp','libskia.a.rsp','libhwui.so.rsp','libhwui.so.d'))]
    cc,= [shlex.split(l) for l in rows if str(source) in l and ' -c ' in l]
    ar,= [shlex.split(l) for l in rows if 'libskia.a.rsp' in l and 'llvm-ar' in l]
    ld,= [shlex.split(l) for l in rows if 'libhwui.so.rsp' in l and 'clang++' in l]
    strip,= [shlex.split(l) for l in rows if 'strip.sh' in l and 'libhwui.so.d' in l]
    require(cc[-1]==str(source) and 'aarch64-linux-android10000' in ld,'wrong target')
    dest.mkdir()
    old='fReuseScratchTextures = (ctxInfo.vendor() != GrGLVendor::kARM);'
    new=('fReuseScratchTextures = (ctxInfo.vendor() != GrGLVendor::kARM &&\n'
         '                             ctxInfo.renderer() != GrGLRenderer::kMaliG);')
    code=source.read_text()
    require(code.count(old)==1,'unexpected scratch policy')
    (dest/source.name).write_text(code.replace(old,new))
    cc[-1]=str(dest/source.name)
    cc.insert(-1,'-I'+str(source.parent))
    original=setopt(cc,'-o',dest/'GrGLCaps.o')
    setopt(cc,'-MF',dest/'GrGLCaps.o.d')
    run(cc)
    ar=ar[ar.index('&&')+1:]
    require(ar[0].endswith('/llvm-ar') and ar[-2].endswith('/libskia.a'),'archive command')
    archive=ar[-2]
    ar[-2]=str(dest/'libskia.a')
    change_response(ar,original,dest/'GrGLCaps.o',dest/'skia.rsp')
    run(ar)
    change_response(ld,archive,dest/'libskia.a',dest/'link.rsp')
    original=setopt(ld,'-o',dest/'full.so')
    run(ld)
    require(setopt(strip,'-i',dest/'full.so')==original,'strip source')
    setopt(strip,'-o',dest/'libhwui.so')
    setopt(strip,'-d',dest/'libhwui.so.d')
    run(strip)
    lib=dest/'libhwui.so'
    names=abi(lib)
    require(names==abi(base),'HWUI dynamic symbols changed')
    print('matched symbols',len(names),'output',hashlib.sha256(lib.read_bytes()).hexdigest())


if __name__=='__main__':
    main(*(Path(arg).resolve() for arg in sys.argv[1:]))
