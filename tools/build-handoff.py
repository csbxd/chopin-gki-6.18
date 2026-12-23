"""Build a private BakaSU handoff package for a previously tested K10A boot pair."""
import argparse
import hashlib
import os
from pathlib import Path
import platform
import subprocess as sp
import zipfile
from hostctl import digest, host_record, require

SOURCE=Path(__file__).resolve().parents[1]/'chopin/boot'
PARTS=('boot','dtbo','vendor_boot','vbmeta','vbmeta_system','vbmeta_vendor')


def build(archive,backup,ndk,out,version,unsafe_no_thermal_limit=False):
    os.umask(0o077)
    sums={name:value for value,name in (line.split() for line in
          (backup/'SHA256SUMS').read_text().splitlines())}
    new=digest(archive/'awake-host-a.img')
    name=host_record(new)
    require(name.endswith('-rom.json'),'need a recorded ROM boot')
    require(digest(archive/'original-a.img')==sums['boot_a.img']!=new,'unknown B rescue')
    rows=[]
    for part in PARTS:
        image=backup/(part+'_a.img')
        with image.open('rb') as f:
            value=hashlib.file_digest(f,'sha256').hexdigest()
        require(value==sums[image.name],'changed original '+part)
        for slot in 'ab':
            sha=new if part=='boot' and slot=='a' else value
            rows.append(f'    {{"/dev/block/by-name/{part}_{slot}", "{sha}", {image.stat().st_size}}},')
    out.mkdir()
    (out/'pair.h').write_text('static const struct partition pair[]={\n'+'\n'.join(rows)+'\n};\n')
    host='arm64' if platform.machine()=='aarch64' else 'x86_64'
    clang=ndk/'toolchains/llvm/prebuilt'/('linux-'+host)/'bin/aarch64-linux-android35-clang'
    cflags=['-std=gnu11','-O2','-fstack-protector-strong','-D_FORTIFY_SOURCE=2',
            '-Wall','-Wextra','-Werror','-fPIE','-pie','-Wl,-z,relro,-z,now,-z,noexecstack',
            '-I',out]
    if unsafe_no_thermal_limit:
        cflags.append('-DCHOPIN_UNSAFE_NO_THERMAL_LIMIT=1')
    sp.run([clang,*cflags,SOURCE/'handset.c','-lz','-o',out/'handset'],check=True)
    prop=f"""id=chopin_session
name=Chopin · Android 17 / 6.18 启动控制
version={name.split('-')[0]}.{version}
versionCode={version}
author=chopin-gki-6.18
description=B 槽点击操作会立即重启，尝试一次 6.18 A 槽。A 槽自动检查启动和温控，点击操作只检查。普通重启回到 B。仅匹配本机镜像 {new[:12]}。
"""
    with zipfile.ZipFile(out/'chopin_session.zip','x',compression=zipfile.ZIP_DEFLATED) as archive:
        archive.writestr('module.prop',prop)
        archive.writestr('boot.sha256',new+'\n')
        archive.writestr('skip_mount',b'')
        for f in ('customize.sh','service.sh','action.sh','panel.sh','sepolicy.rule',
                  'webroot/index.html','webroot/control.js','webroot/control.css'):
            archive.write(SOURCE/f,f)
        archive.write(out/'handset','handset')
    print(name, new[:12], (out/'chopin_session.zip').stat().st_size)


if __name__=='__main__':
    p=argparse.ArgumentParser()
    for arg in ('archive','backup','ndk','out'):
        p.add_argument(arg,type=Path)
    p.add_argument('--version',type=int,default=1)
    p.add_argument('--unsafe-no-thermal-limit',action='store_true')
    a=p.parse_args()
    require(0<a.version<2**31,'invalid version')
    build(a.archive,a.backup,a.ndk,a.out,a.version,a.unsafe_no_thermal_limit)
