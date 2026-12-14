"""Transfer a local probe to two trusted lab guests, verify, execute and clean up."""
import base64
import hashlib
import secrets
from concurrent.futures import ThreadPoolExecutor
import json
import os
from pathlib import Path
import shlex
import subprocess as sp
import zlib
from threading import Barrier

root=Path(__file__).resolve().parents[1]


def run(helper,source,wait,barrier):
    payload=base64.b64encode(zlib.compress(source,9)).decode()
    digest=hashlib.sha256(source).hexdigest()
    def call(command):
        result=sp.run([root/'tools'/helper,command],timeout=wait+5,capture_output=True,
                      env=dict(os.environ,WAIT=str(wait)),text=True)
        if result.returncode:
            raise RuntimeError(f'{helper} failed: '+(result.stderr or result.stdout)[-640:])
        return result.stdout.strip()
    name='/tmp/chopin-io-'+secrets.token_hex(10)
    call(f'umask 077; mkdir {name}')
    try:
        for start in range(0,len(payload),880):
            call(f'printf %s {payload[start:start+880]} >>{name}/data')
        code=("import base64,hashlib,zlib;"
              f"d=zlib.decompress(base64.b64decode(open('{name}/data','rb').read()));"
              f"exec(d if hashlib.sha256(d).hexdigest()=='{digest}' and __debug__ else 'raise RuntimeError()')")
        barrier.wait(timeout=30)
        return json.loads(call('python3 -c '+shlex.quote(code)))
    finally:
        call(f'rm -f {name}/data && rmdir {name} && test ! -e {name}')

def pair(filename,wait=15):
    source=(root/'test'/filename).read_bytes()
    barrier=Barrier(2)
    with ThreadPoolExecutor(max_workers=2) as pool:
        fut={role:pool.submit(run,helper,source,wait,barrier) for role,helper in
             [('vm','guest-console.py'),('ds','container-exec.sh')]}
        return {k:v.result() for k,v in fut.items()}
