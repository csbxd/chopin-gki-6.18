"""Self-contained probes inside the two existing lab environments."""
import array
import fcntl
import glob
import hashlib
import json
import mmap
import os
from pathlib import Path
import platform
import pty
import select
import signal
import socket
import struct
import tempfile
import time

signal.alarm(12)
report = {}
def probe(fn):
    try:
        value=fn()
        report[fn.__name__]=value if value is not None else True
    except (OSError,AttributeError,NotImplementedError) as exc:
        report[fn.__name__]=dict(error=type(exc).__name__,errno=getattr(exc,'errno',None))

def require(ok):
    if not ok:
        raise ValueError('unexpected result')

@probe
def processes():
    parent=os.getpid()
    child=os.fork()
    if child==0:
        os._exit(42 if os.getppid()==parent else 1)
    who,status=os.waitpid(child,0)
    require(who==child and os.waitstatus_to_exitcode(status)==42)
    return dict(pid1=Path('/proc/1/comm').read_text().strip()=='init',fork_wait=42,
                affinity=sorted(os.sched_getaffinity(0)),uid=os.getuid())

@probe
def virtual_disk():
    names=sorted(int(Path(p).read_text(),16)
                 for p in glob.glob('/sys/bus/virtio/devices/virtio*/device'))
    return dict(virtio_ids=names,block=2 in names,network=1 in names,
                vda_bytes=int(Path('/sys/block/vda/size').read_text())*512
                if Path('/sys/block/vda/size').is_file() else None)

@probe
def durable_file():
    with tempfile.TemporaryDirectory(dir='/root/tests',prefix='chopin-fs-') as tmp:
        root=Path(tmp)
        raw=os.urandom(4*1024*1024)
        digest=hashlib.sha256(raw).digest()
        with (root/'new').open('wb') as out:
            out.write(raw)
            out.flush()
            os.fsync(out.fileno())
        os.replace(root/'new',root/'saved')
        d=os.open(root,os.O_DIRECTORY)
        try: os.fsync(d)
        finally: os.close(d)
        with (root/'saved').open('rb') as src:
            with mmap.mmap(src.fileno(),0,access=mmap.ACCESS_READ) as view:
                require(hashlib.sha256(view).digest()==digest)
        return dict(bytes=len(raw),fsync_rename_mmap=True)

@probe
def fd_passing():
    a,b=socket.socketpair()
    with a,b:
        original=os.memfd_create('chopin-check')
        try:
            require(os.write(original,b'abcdef')==6)
            a.sendmsg([b'x'],[(socket.SOL_SOCKET,socket.SCM_RIGHTS,array.array('i',[original]))])
            data,anc,_,_=b.recvmsg(1,socket.CMSG_SPACE(4))
            require(data==b'x' and len(anc)==1 and anc[0][:2]==(socket.SOL_SOCKET,socket.SCM_RIGHTS))
            received=array.array('i',anc[0][2][:4])[0]
            try: require(os.pread(received,6,0)==b'abcdef')
            finally: os.close(received)
        finally: os.close(original)

@probe
def events():
    n=os.eventfd(0,os.EFD_NONBLOCK)
    try:
        with select.epoll() as ep:
            ep.register(n,select.EPOLLIN)
            require(ep.poll(0)==[])
            os.eventfd_write(n,42)
            require(ep.poll(1)==[(n,select.EPOLLIN)] and os.eventfd_read(n)==42)
    finally: os.close(n)

@probe
def timers():
    t=os.timerfd_create(time.CLOCK_MONOTONIC)
    try:
        os.timerfd_settime(t,initial=.03)
        require(select.select([t],[],[],1)[0]==[t] and len(os.read(t,8))==8)
    finally: os.close(t)

@probe
def pseudo_terminal():
    master,slave=pty.openpty()
    try:
        os.write(master,b'abcdef\n')
        require(os.read(slave,16)==b'abcdef\n')
    finally:
        os.close(master)
        os.close(slave)

@probe
def ipv6_loopback():
    with socket.socket(socket.AF_INET6,socket.SOCK_DGRAM) as sock:
        sock.settimeout(1)
        sock.bind(('::1',0))
        sock.sendto(b'check',sock.getsockname())
        require(sock.recv(16)==b'check')

@probe
def fuse_open():
    os.close(os.open('/dev/fuse',os.O_RDWR|os.O_NONBLOCK))

@probe
def tun_open():
    os.close(os.open('/dev/net/tun',os.O_RDWR|os.O_NONBLOCK))

@probe
def private_tun():
    # Create an isolated, nonpersistent interface. Do not configure routes,
    # addresses or traffic, and leave it down until its descriptor closes.
    fd=os.open('/dev/net/tun',os.O_RDWR|os.O_NONBLOCK)
    try:
        name=('ck'+os.urandom(5).hex()).encode()
        netdev=Path('/sys/class/net')/name.decode()
        require(not netdev.exists())
        req=struct.pack('16sH22x',name,0x1001|0x8000) # TUN | NO_PI | EXCL
        reply=fcntl.ioctl(fd,0x400454ca,req)
        require(reply[:16].rstrip(b'\0')==name and netdev.is_dir())
    finally:
        os.close(fd)
    for _ in range(10):
        if not netdev.exists(): break
        time.sleep(.02)
    require(not netdev.exists())

@probe
def cgroup_limits():
    names=('memory.max','memory.swap.max','pids.max')
    root=Path('/sys/fs/cgroup')
    controllers=(root/'cgroup.controllers').read_text().split()
    # The cgroup2 root in a standalone VM has no parent enforcing limits.
    limits={k:(root/k).read_text().strip() for k in names if (root/k).exists()}
    return dict(controllers=controllers,limits=limits)

@probe
def vm_cgroup_child():
    if platform.node()!='alpine-vm' or not Path('/dev/vda').is_block_device():
        return dict(applicable=False)
    root=Path('/sys/fs/cgroup')
    ctl=root/'cgroup.subtree_control'
    original=set(ctl.read_text().split())
    added={'pids','memory'}-original
    child=root/('chopin-check-'+os.urandom(6).hex())
    if added:
        ctl.write_text(' '.join('+'+s for s in added))
    try:
        child.mkdir()
        try:
            (child/'memory.max').write_text('67108864')
            (child/'pids.max').write_text('8')
            r,w=os.pipe()
            pid=os.fork()
            if pid==0:
                os.close(w)
                os._exit(42 if os.read(r,1)==b'y' else 1)
            os.close(r)
            try:
                (child/'cgroup.procs').write_text(str(pid))
                require((child/'cgroup.procs').read_text().strip()==str(pid))
                require((child/'pids.current').read_text().strip()=='1')
                require((child/'pids.max').read_text().strip()=='8')
                require((child/'memory.max').read_text().strip()=='67108864')
                os.write(w,b'y')
            finally:
                os.close(w)
                _,status=os.waitpid(pid,0)
            require(os.waitstatus_to_exitcode(status)==42)
        finally:
            child.rmdir()
    finally:
        if added:
            ctl.write_text(' '.join('-'+s for s in added))
    require(set(ctl.read_text().split())==original)
    return dict(applicable=True,child_joined=True,cleaned=True,pids=8,memory=67108864)

print(json.dumps(dict(arch=platform.machine(),release=platform.release(),
                      python=platform.python_version(),checks=report),sort_keys=True))
