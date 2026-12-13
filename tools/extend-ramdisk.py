"""Install independently built init and graphics EROFS in a private lab9 ramdisk."""
import argparse
import gzip
import hashlib
import os
from pathlib import Path
import stat

os.umask(0o077)
p = argparse.ArgumentParser()
p.add_argument('--vm-session', action='store_true')
for name in ('original', 'init', 'erofs', 'output'):
    p.add_argument(name, type=Path)
a = p.parse_args()
base = gzip.decompress(a.original.read_bytes())
updates = {b'system/bin/init': a.init.read_bytes(), b'chopin-graphics.erofs': a.erofs.read_bytes()}
if b'chopin-lab 480000000000' not in updates[b'system/bin/init']:
    raise SystemExit('Not a timed extended init')
session_guard = b'/sys/firmware/chopin_session' in updates[b'system/bin/init']
service = updates[b'chopin-graphics.erofs']
if session_guard != a.vm_session or (b'reboot_on_failure reboot,host-watchdog\n' in service) != a.vm_session:
    raise SystemExit('Mismatched VM session init and watchdog')
if a.vm_session:
    if (b'service watchdogd /system/bin/watchdogd 5 25\n' not in service or
            b'timeout_period 420\n' in service):
        raise SystemExit('Unexpected session watchdog')
elif b'timeout_period 420\n' not in service:
    raise SystemExit('Expected uncompressed supervised EROFS')
expected = {
    b'system/bin/init': 'bfbbe7197446cecf925a3a38de0be19aface9c5c7dd226c90b42761a2a861024',
    b'chopin-graphics.erofs': '412ece6eb97e906b80c3813a3b4b9167809238fcb806202659a23beefab2bc4a',
    b'lib/firmware/novatek_nt36672c_k10a_fw02.bin':
        '110454a1badfb7ac2e434594465fdbc80342200e59580aabf2fb4faacf2bfdff',
}
out = bytearray()
pos = 0
seen = set()
while True:
    hdr = bytearray(base[pos:pos+110])
    if hdr[:6] != b'070701':
        raise SystemExit('Expected one newc archive')
    size = int(hdr[54:62], 16)
    nlen = int(hdr[94:102], 16)
    name = base[pos+110:pos+110+nlen-1]
    start = (pos+110+nlen+3) & ~3
    end = (start+size+3) & ~3
    if end > len(base) or nlen < 2 or base[pos+109+nlen] or name in seen:
        raise SystemExit('Malformed or repeated entry')
    seen.add(name)
    if name in expected:
        if (hashlib.sha256(base[start:start+size]).hexdigest() != expected[name]
                or not stat.S_ISREG(int(hdr[14:22], 16)) or int(hdr[38:46], 16) != 1):
            raise SystemExit('Unknown input profile')
    if name in updates:
        data = updates[name]
        hdr[54:62] = f'{len(data):08x}'.encode()
        out.extend(hdr)
        out.extend(base[pos+110:start])
        out.extend(data)
        out.extend(bytes(-len(data) % 4))
    else:
        out.extend(base[pos:end])
    pos = end
    if name == b'TRAILER!!!':
        break
if not expected.keys() <= seen or any(base[pos:]):
    raise SystemExit('Incomplete profile or trailing data')
out.extend(bytes(-len(out) % 512))
with a.output.open('xb') as f:
    f.write(gzip.compress(out, compresslevel=6, mtime=0))
