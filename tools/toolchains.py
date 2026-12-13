#!/usr/bin/env python3
"""Stage exact AOSP toolchains for Kleaf, skipping unused compiler versions."""
import concurrent.futures as cf
import subprocess as sp
from pathlib import Path
from xml.etree import ElementTree as ET
import sys
m=ET.parse(Path(__file__).resolve().parents[1]/'upstream/manifest/default.xml')
root=Path(sys.argv[1]).resolve()
def setup(item):
    path,dirs=item
    dst=root/path
    project=m.find(f"project[@path='{path}']")
    commit=project.get('revision')
    url="https://android.googlesource.com/"+project.get('name')
    def git(*a):
        return sp.check_output(['git','-C',dst,*a],text=True).strip()
    if not (dst/'.git').exists():
        dst.mkdir(parents=True,exist_ok=True)
        if list(dst.iterdir()):raise RuntimeError(f'Unexpected files at {dst}')
        git('init','-q')
        git('remote','add','origin',url)
    if git('remote','get-url','origin')!=url:raise RuntimeError('Wrong origin '+path)
    if sp.call(['git','-C',dst,'cat-file','-e',commit+'^{commit}'],stderr=sp.DEVNULL):
        args=['--filter=blob:none'] if dirs else []
        git('fetch','--depth=1','--no-tags','-q',*args,'origin',commit)
    if dirs:
        git('sparse-checkout','set','--cone',*dirs)
    git('checkout','-q','--detach',commit)
    if git('rev-parse','HEAD')!=commit:raise RuntimeError('Unexpected HEAD '+path)
    print(commit,path,flush=True)
items=[('prebuilts/clang/host/linux-x86',['clang-r596125','clang-stable','llvm-binutils-stable','kleaf','embedded-sysroots','docs']),
       ('prebuilts/rust-toolchain/linux-x86',['1.91.1.p4','stable']),('prebuilts/ndk-r27',[])]
with cf.ThreadPoolExecutor(3) as pool:list(pool.map(setup,items))
