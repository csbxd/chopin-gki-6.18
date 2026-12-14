"""Copy a new, verified, sparse Alpine volume to DroidSpaces. Refuse existing volumes."""
import argparse
import errno
import hashlib
import json
import os
from pathlib import Path
from hostctl import adb, shell, require

PARENT='/data/local/Droidspaces/Containers'
TARGET=PARENT+'/chopin-oci'
SIZE=2*1024**3


def extents(fd):
    pos=0
    while pos<SIZE:
        try:
            pos=os.lseek(fd,pos,os.SEEK_DATA)
        except OSError as e:
            if e.errno==errno.ENXIO:
                return
            raise
        hole=min(SIZE,os.lseek(fd,pos,os.SEEK_HOLE))
        require(pos<hole and pos%4096==hole%4096==0, 'bad file extent')
        while pos<hole:
            size=min(hole-pos,8*1024**2)
            yield pos,size
            pos+=size


def stage(folder):
    image=folder/'oci.img'
    expected,name=(folder/'image.sha256').read_text().split()
    require(name==image.name and image.stat().st_size==SIZE, 'unexpected volume')
    require(shell('getprop ro.product.device')=='chopin' and
            shell('getprop sys.boot_completed')=='1' and shell('getenforce')=='Enforcing' and
            shell('id -u')=='0' and shell(f'readlink -f {PARENT}')==PARENT, 'wrong device or path')
    require(shell(f'test -d {PARENT}/alpine-ds && test ! -e {TARGET} && test ! -L {TARGET} && echo ok')=='ok',
            'original lab required and new volume must be absent')
    with image.open('rb') as src:
        require(hashlib.file_digest(src,'sha256').hexdigest()==expected, 'volume changed')
        require(os.pread(src.fileno(),2,1080)==b'\x53\xef', 'ext4 required')
        file=TARGET+'/.staging'
        sent=0
        shell(f'umask 077; mkdir {TARGET}')
        try:
            shell(f'umask 077; truncate -s {SIZE} {file}')
            for offset,length in extents(src.fileno()):
                chunk=os.pread(src.fileno(),length,offset)
                require(len(chunk)==length, 'short read')
                adb('shell','-T',f'dd of={file} bs=4096 seek={offset//4096} conv=notrunc status=none',
                    data=chunk,timeout=45)
                sent+=length
            require(shell(f'sha256sum {file}',timeout=120).split()[0]==expected, 'image mismatch')
            used=int(shell(f'du -k {file}').split()[0])*1024
            require(0<used<SIZE//2,'non-sparse destination')
            shell(f'test ! -e {TARGET}/rootfs.img && mv {file} {TARGET}/rootfs.img && sync')
        except BaseException:
            shell(f'rm -f {file}; rmdir {TARGET} 2>/dev/null || true')
            raise
    return dict(logical_bytes=SIZE,transferred=sent,allocated=used,digest_verified=True)


if __name__=='__main__':
    parser=argparse.ArgumentParser(description=__doc__)
    parser.add_argument('folder',type=Path)
    print(json.dumps(stage(parser.parse_args().folder),indent=2))
