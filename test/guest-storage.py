"""Private copy-on-write exercise for the two Alpine lab installations."""
import ctypes as ct
import hashlib
import json
import os
from pathlib import Path
import subprocess as sp
import tempfile
import time

lib=ct.CDLL(None,use_errno=True)
def ok(value):
    if value<0:
        code=ct.get_errno()
        raise OSError(code,os.strerror(code))


def mounted(path):
    for line in Path('/proc/self/mountinfo').read_text().splitlines():
        if line.split()[4]==str(path):
            return line.split(' - ')[1].split()[0]
    return None


def exercise(base,engine):
    work=base/engine
    work.mkdir()
    lower,upper,scratch,view=[work/x for x in ('lower','upper','work','merged')]
    for p in (lower,upper,scratch,view):
        p.mkdir()
    original=os.urandom(1024*1024)
    changed=original[:1024]+os.urandom(65536)+original[66560:]
    (lower/'blob').write_bytes(original)
    (lower/'obsolete').write_bytes(b'remove from view only')
    args=f'lowerdir={lower},upperdir={upper},workdir={scratch}'
    types=[]
    for phase in range(2):
        daemon=None
        try:
            if engine=='overlay':
                ok(lib.mount(b'overlay',bytes(view),b'overlay',6,args.encode())) # nosuid,nodev
            else:
                daemon=sp.Popen([base/'usr/bin/fuse-overlayfs','-f','-o',args+',nosuid,nodev',view],
                                env=dict(os.environ,LD_LIBRARY_PATH=str(base/'usr/lib')),
                                stdout=sp.DEVNULL,stderr=sp.PIPE)
                for _ in range(120):
                    if daemon.poll() is not None:
                        raise RuntimeError(daemon.stderr.read()[-450:])
                    if mounted(view): break
                    time.sleep(.025)
            typ=mounted(view)
            assert typ and (typ=='overlay' if engine=='overlay' else typ.startswith('fuse'))
            types.append(typ)
            if phase==0:
                assert (view/'blob').read_bytes()==original and (view/'obsolete').is_file()
                with (view/'blob').open('r+b',buffering=0) as f:
                    f.seek(1024)
                    assert f.write(changed[1024:66560])==65536
                    os.fsync(f.fileno())
                (view/'obsolete').unlink()
                (view/'tmp').write_bytes(hashlib.sha256(changed).digest())
                (view/'tmp').rename(view/'receipt')
                (view/'link').symlink_to('receipt')
            assert (view/'link').read_bytes()==hashlib.sha256((view/'blob').read_bytes()).digest()
            assert not (view/'obsolete').exists() and not (view/'tmp').exists()
            assert (view/'blob').read_bytes()==changed
        finally:
            try:
                if mounted(view): ok(lib.umount2(bytes(view),0))
            finally:
                if daemon:
                    try: daemon.wait(timeout=2)
                    except sp.TimeoutExpired:
                        daemon.terminate()
                        daemon.wait(timeout=2)
                    daemon.stderr.close()
        assert not mounted(view) and not list(view.iterdir())
        assert (lower/'blob').read_bytes()==original and (upper/'blob').read_bytes()==changed
        assert (lower/'obsolete').read_bytes()==b'remove from view only'
    return dict(mounts=types,lower_bytes=len(original),overwritten_bytes=65536,
                lower_intact=True,upper_verified=True,whiteout_persisted=True,
                rename_symlink_fsync=True,unmounted=True)


def main():
    os.umask(0o077)
    assert os.uname().nodename in ('alpine-vm','alpine-ds')
    ns='/proc/self/ns/mnt'
    old=os.readlink(ns)
    os.unshare(os.CLONE_NEWNS)
    assert os.readlink(ns)!=old
    ok(lib.mount(None,b'/',None,(1<<18)|(1<<14),None)) # MS_PRIVATE | MS_REC
    if Path('/dev/vda').is_block_device():
        sp.run(['modprobe','overlay'],check=True)
    base=Path(tempfile.mkdtemp(prefix='chopin-storage-',dir='/var/tmp'))
    try:
        def apk(*args):
            return sp.check_output(['apk','--no-cache','--no-progress',*args],cwd=base,timeout=18,text=True)
        apk('fetch','fuse-overlayfs','fuse3-libs')
        files=sorted(x.name for x in base.glob('*.apk'))
        assert len(files)==2
        apk('verify',*files)
        apk('extract',*files)
        result=dict(kernel=os.uname().release,private_namespace=True,verified_packages=files)
        for name in ('overlay','fuse-overlayfs'):
            result[name]=exercise(base,name)
    finally:
        # Never recurse into a mount, even if the worker failed during teardown.
        if not any(line.split()[4].startswith(str(base)+'/') for line in Path('/proc/self/mountinfo').read_text().splitlines()):
            import shutil
            shutil.rmtree(base)
    assert not base.exists()
    result['cleaned']=True
    print(json.dumps(result))

main()
