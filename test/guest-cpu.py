"""One independent SHA256 worker per allowed CPU for a bounded interval."""
import ctypes
import hashlib
import json
import os
import time
from concurrent.futures import ThreadPoolExecutor
from threading import Barrier

allowed=sorted(os.sched_getaffinity(0))
assert 1<=len(allowed)<=8
lib=ctypes.CDLL(None)
block=b'a' * 1000000
digest='cdc76e5c9914fb9281a1c7e284d73e67f1809a48a497200e046d39ccc7112cd0'
barrier=Barrier(len(allowed),timeout=3)

def worker(cpu):
    os.sched_setaffinity(0,{cpu})
    assert os.sched_getaffinity(0)=={cpu}
    barrier.wait()
    start=time.monotonic_ns()
    before=time.thread_time_ns()
    count=0
    while time.monotonic_ns()-start<2400000000:
        # OpenSSL releases the GIL for this size. Check every digest and CPU.
        assert hashlib.sha256(block).hexdigest()==digest and lib.sched_getcpu()==cpu
        count+=1
    return cpu,count,time.thread_time_ns()-before,start,time.monotonic_ns()

with ThreadPoolExecutor(max_workers=len(allowed)) as workers:
    rows=list(workers.map(worker,allowed))
elapsed=max(r[4] for r in rows)-min(r[3] for r in rows)
assert sorted(r[0] for r in rows)==allowed and all(r[1]>0 and r[2]>0 for r in rows)
print(json.dumps(dict(kernel=os.uname().release,cpus=allowed,
    verified_blocks=[r[1] for r in rows],block_bytes=len(block),
    cpu_ms=[round(r[2]/1e6,2) for r in rows],wall_ms=round(elapsed/1e6,2),
    cpu_per_wall=round(sum(r[2] for r in rows)/elapsed,3))))
