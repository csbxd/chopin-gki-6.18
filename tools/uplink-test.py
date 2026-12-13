"""Compare the same public HTTPS object on the PC, installed VM and container."""
from concurrent.futures import ThreadPoolExecutor
import json
import os
from pathlib import Path
import re
import shlex
import subprocess as sp

URL='https://dl-cdn.alpinelinux.org/alpine/v3.21/main/aarch64/APKINDEX.tar.gz'
HERE=Path(__file__).resolve().parent
CMD="""set -e
d=$(mktemp -d /tmp/chopin-download.XXXXXXXX)
trap 'rm -f "$d/index";rmdir "$d"' EXIT
curl -q -4 --fail --silent --show-error --proto '=https' --max-time 30 --connect-timeout 8 --max-filesize 8388608 -o "$d/index" -w 'http=%{http_code} tls=%{ssl_verify_result} bytes=%{size_download} dns=%{time_namelookup} time=%{time_total}\\n' """+shlex.quote(URL)+"""
gzip -t "$d/index"
sha256sum "$d/index" |cut -d' ' -f1
"""

def download(role):
    if role=='pc':
        args=['sh','-c',CMD]
    else:
        args=[HERE/('guest-console.py' if role=='vm' else 'container-exec.sh'),
              '; '.join(t for t in CMD.splitlines() if t)]
    result=sp.run(args,text=True,capture_output=True,timeout=38,env=dict(os.environ,WAIT='35'))
    m=re.search(r'http=200 tls=0 bytes=(\d+) dns=([\d.]+) time=([\d.]+)\s+([a-f0-9]{64})', result.stdout)
    if result.returncode or not m or not 262144<int(m[1])<8388608:
        raise SystemExit(f'{role} transfer or validation failed: {result.stdout[-140:]} {result.stderr[-120:]}')
    return dict(http=200,certificate_verified=True,gzip_verified=True,bytes=int(m[1]),
                dns_s=float(m[2]),elapsed_s=float(m[3]),sha256=m[4])
with ThreadPoolExecutor(max_workers=3) as pool:
    tasks={role:pool.submit(download,role) for role in ('pc','vm','ds')}
    evidence={k:f.result() for k,f in tasks.items()}
if len({(x['bytes'],x['sha256']) for x in evidence.values()})!=1:
    raise SystemExit('different content across endpoints')
print(json.dumps(dict(url=URL,**evidence),indent=2))
