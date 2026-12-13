"""Run the same bounded Python work in the KVM guest and the container."""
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

root=Path(__file__).resolve().parents[1]
source=(root/'test/guest-runtime.py').read_bytes()
payload=base64.b64encode(zlib.compress(source,9)).decode()
digest=hashlib.sha256(source).hexdigest()

def run(helper):
    def call(command):
        return sp.check_output([root/'tools'/helper,command],timeout=19,
                               env=dict(os.environ,WAIT='15'),text=True).strip()
    name='/tmp/chopin-io-'+secrets.token_hex(10)
    call(f'umask 077; mkdir {name}')
    try:
        for start in range(0,len(payload),880):
            call(f'printf %s {payload[start:start+880]} >>{name}/data')
        code=("import base64,hashlib,zlib;"
              f"d=zlib.decompress(base64.b64decode(open('{name}/data','rb').read()));"
              f"assert hashlib.sha256(d).hexdigest()=='{digest}';exec(d)")
        return json.loads(call('python3 -c '+shlex.quote(code)))
    finally:
        call(f'rm -f {name}/data && rmdir {name} && test ! -e {name}')

with ThreadPoolExecutor(max_workers=2) as pool:
    fut={role:pool.submit(run,helper) for role,helper in
         [('vm','guest-console.py'),('ds','container-exec.sh')]}
    results={k:v.result() for k,v in fut.items()}
for role in results:
    checks=results[role]['checks']
    if (results[role]['arch']!='aarch64' or checks['processes'].get('fork_wait')!=42 or
        not checks['durable_file'].get('fsync_rename_mmap') or
        not all(checks[key] is True for key in ('fd_passing','events','timers','pseudo_terminal'))):
        raise SystemExit('mandatory guest exercise failed in '+role)
print(json.dumps(results,indent=2))
