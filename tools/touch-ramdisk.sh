#!/usr/bin/env bash
# Add a device-owned volatile touchscreen image to a private test ramdisk.
set -euo pipefail
umask 077
[[ $# == 3 ]] || { echo 'usage: touch-ramdisk.sh original.cpio.gz stock-fw02.bin new.cpio.gz' >&2; exit 2; }
src=$(realpath "$1")
fw=$(realpath "$2")
out=$(realpath -m "$3")
name=novatek_nt36672c_k10a_fw02.bin
hash=110454a1badfb7ac2e434594465fdbc80342200e59580aabf2fb4faacf2bfdff
tmp=$(mktemp -d)
trap 'rm -rf -- "$tmp"' EXIT
cd "$tmp"
gzip -dc "$src" >base.cpio
cpio -it <base.cpio >entries
if grep -Eq '^(\./)?lib(/|$)' entries; then
    echo 'Unexpected lib directory in the incoming ramdisk' >&2
    exit 1
fi
mkdir -m 755 -p lib/firmware
chmod 755 lib
install -m 644 "$fw" "lib/firmware/$name"
echo "$hash  lib/firmware/$name" | sha256sum -c -
touch -d @0 lib lib/firmware "lib/firmware/$name"
printf '%s\n' lib lib/firmware "lib/firmware/$name" | cpio -o -H newc -R 0:0 --reproducible >extra.cpio
# Android newc images may end at a 4-byte rather than a 512-byte boundary.
# Preserve every original entry, including the first-stage init symlink.
python3 - <<'PYEND'
from pathlib import Path
data = Path('base.cpio').read_bytes()
off = 0
while True:
    header = data[off:off + 110]
    if len(header) != 110 or header[:6] != b'070701':
        raise SystemExit('Invalid newc header')
    length = int(header[94:102], 16)
    size = int(header[54:62], 16)
    if data[off + 110:off + 110 + length] == b'TRAILER!!!\0':
        if size or any(data[off + 110 + length:]):
            raise SystemExit('Unexpected trailing image')
        break
    off = ((off + 110 + length + 3) & ~3) + ((size + 3) & ~3)
with open('base.cpio', 'r+b') as out:
    out.seek(off)
    out.write(Path('extra.cpio').read_bytes())
    out.truncate()
PYEND
cpio -it <base.cpio >all-entries
printf '%s\n' lib lib/firmware "lib/firmware/$name" >>entries
cmp entries all-entries
cpio --quiet -i --to-stdout "lib/firmware/$name" <base.cpio | cmp - "$fw"
set -C
gzip -n <base.cpio >"$out"
