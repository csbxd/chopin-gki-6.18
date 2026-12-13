"""Select known-good B before normal Android checkpoint commit on a supervised A trial.

Run only on the lab's exact 8 GiB board and matching local boot images. This
does not mark a slot successful. Android must complete that step on its own.
"""
import argparse
import hashlib
import os
from pathlib import Path
import re
import subprocess
import zlib

ap = argparse.ArgumentParser()
ap.add_argument('--trial', type=Path, required=True, help='full boot_a test image')
ap.add_argument('--control', type=Path, required=True, help='verified boot_b backup')
ap.add_argument('--select-b', action='store_true', help='apply via BootControl after all checks')
args = ap.parse_args()
serial = os.environ['ANDROID_SERIAL']
misc = '/dev/block/by-name/misc'

def require(ok, message):
    if not ok:
        raise SystemExit(message)

def shell(command):
    return subprocess.check_output(['adb', '-s', serial, 'shell', '-T', command], timeout=6)

def read(command):
    return shell(command).decode().strip()

def service(n):
    return 'service call android.hardware.boot.IBootControl/default ' + str(n)

def state():
    # ROM's AIDL transaction order: active, current, count, merge, success A/B.
    values = []
    for op in (1, 2, 3, 4, '7 i32 0', '7 i32 1'):
        parcel = read(service(op))
        m = re.search(r'Parcel\(\s*00000000 ([0-9a-f]{8})', parcel)
        require(m, 'unexpected boot HAL')
        values.append(int(m[1], 16))
    return values

def metadata():
    raw = shell('dd if=' + misc + ' bs=32 skip=64 count=1 status=none')
    require(len(raw) == 32 and raw[4:10] == b'BCAB\x01\x02' and
            zlib.crc32(raw[:28]) == int.from_bytes(raw[28:], 'little'), 'invalid boot metadata')
    return raw

require(read('getprop ro.product.device') == 'chopin' and
        shell('cat /proc/device-tree/model').rstrip(b'\0') == b'MT6891Z/CZA' and
        read('getprop ro.boot.slot_suffix') == '_a' and
        read('uname -r').startswith('6.18.67-android17-6-'), 'wrong board or kernel')
require(read('id -u') == '0' and read('getenforce') == 'Enforcing', 'unexpected test context')
require(read('readlink -f ' + misc) == '/dev/block/sdc1' and
        read('blockdev --getro ' + misc) == '1', 'expected read-only trial misc')
require(read('test ! -s /metadata/ota/state && ls /metadata/ota/snapshots | wc -l') == '0',
        'check snapshot or update state')
digests = set()
for slot, image in [('a', args.trial), ('b', args.control)]:
    require(image.stat().st_size == 134217728, 'expected a complete boot partition')
    sha = hashlib.sha256(image.read_bytes()).hexdigest()
    require(sha not in digests, 'identical input images')
    digests.add(sha)
    require(read('sha256sum /dev/block/by-name/boot_' + slot).split()[0] == sha,
            'boot slot mismatch')
before = metadata()
require(before[:4] == b'_a\0\0' and before[12:16] == bytes([15, 0, 158, 0]),
        'expected final A attempt with successful B')
require(state() == [0, 0, 2, 0, 0, 1] and metadata() == before, 'unexpected boot state')
require(float(read('cat /proc/uptime').split()[0]) < 50, 'too late for early handoff')
if not args.select_b:
    print('A trial verified, no changes requested')
    raise SystemExit(0)
try:
    read('blockdev --setrw ' + misc + ' && ' + service('9 i32 1'))
    after = metadata()
    require(after[:12] == before[:12] and after[16:28] == before[16:28] and
            after[12:16] == bytes([14, 0, 239, 0]), 'unexpected slot transition')
    require(state() == [1, 0, 2, 0, 0, 1] and read('blockdev --getro ' + misc) == '0',
            'next boot not verified')
except BaseException:
    if read('getprop ro.boot.slot_suffix') == '_a':
        read('blockdev --setro ' + misc)
    raise
print('NEXT_B_VERIFIED')
