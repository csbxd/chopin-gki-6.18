"""Validate synthetic BootControl records. No connection to a device."""
from pathlib import Path
import runpy
import json
import struct
import zlib

host=runpy.run_path(str(Path(__file__).resolve().parents[1]/'tools/hostctl.py'))

for path in host['BOOT_RECORDS']:
    digest=json.loads((host['ROOT']/'results'/path).read_text())['boot_sha256']
    assert host['host_record'](digest)==path and len(bytes.fromhex(digest))==32
try:
    host['host_record']('0'*64)
except RuntimeError:
    pass
else:
    raise SystemExit('accepted an unrecorded image')

def record(a,b,slot=b'_a'):
    raw=slot+b'\0\0BCAB\x01\x02\0\0'+bytes([a,0,b,0])+bytes(12)
    return raw+struct.pack('<I',zlib.crc32(raw))

a=record(239,158)
b=record(158,239)
assert host['validate'](a)==a
assert host['validate'](b)==b
host['check_pair'](b,0)
host['check_pair'](record(158,159),1)
for current,other in ((0,record(158,159)),(1,b),(1,a),(0,a),(1,record(158,175))):
    try:
        host['check_pair'](other,current)
    except RuntimeError:
        continue
    raise SystemExit('unexpected slot layout accepted')
armed=host['once'](a)
assert armed==record(31,158)
assert [i for i in range(28) if a[i]!=armed[i]]==[12]
bad_records=[b,a[:-1],a+bytes(1),a[:10]+bytes([1])+a[11:],
             record(239,0),record(239,14),record(239,159),record(239,158,b'_b'),
             record(31,158),record(239,128),a[:-1]+bytes([a[-1]^1])]
for raw in bad_records:
    try:
        host['once'](raw)
    except RuntimeError:
        continue
    raise SystemExit('invalid BCAB record accepted')
print('one-attempt metadata and',len(bad_records),'reject paths passed')
