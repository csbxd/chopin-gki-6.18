"""Check the fixed K10A FW02 map against a privately supplied vendor file."""
from hashlib import sha256
from pathlib import Path
import re
import struct
import sys

source = (Path(__file__).resolve().parents[1] / 'chopin/chopin-touch.c').read_text()
fw = Path(sys.argv[1]).read_bytes()
digest = source.split('hash[SHA256_DIGEST_SIZE] = {')[1].split('};')[0]
expected = bytes(int(x, 16) for x in re.findall(r'0x([0-9a-f]{2})', digest))
if sha256(fw).digest() != expected or len(fw) != 139264:
    raise SystemExit('Unexpected firmware')
if fw[0x1fffd:0x20000] != b'NVT' or fw[0x1f000:0x1f002] != bytes((11, 244)):
    raise SystemExit('Bad NVT marker or version')
regions = []
for i in range(2):
    src, dst, n = struct.unpack_from('<III', fw, 12*i)
    regions.append((src, dst, n+1))
offsets = list(range(0x30, regions[0][0], 16))
if fw[40] & 16:
    offsets += [regions[1][0] + i*16 for i in range(fw[40] & 15)]
for offset in offsets:
    dst, n, src = struct.unpack_from('<III', fw, offset)
    if n:
        regions.append((src, dst, n+1))
table = source.split('regions[] = {')[1].split('};')[0]
staged = [tuple(int(x, 16) for x in re.findall(r'0x[0-9a-f]+', row))
          for row in table.splitlines() if '0x' in row]
if staged != regions:
    raise SystemExit('SRAM table mismatch')
end = 0
for src, addr, size in sorted(regions, key=lambda r: r[1]):
    if src + size > len(fw) or addr < end or addr + size > 0x2c000:
        raise SystemExit('Invalid section')
    end = addr + size
print('FW02 verified', len(regions), 'regions', sum(r[2] for r in regions), 'bytes')
