"""Extract the two K10A OmniVision standby sequences from the pinned GPL source."""
import argparse
import hashlib
import json
from pathlib import Path
import re

parser = argparse.ArgumentParser(description=__doc__)
parser.add_argument('imgsensor', type=Path)
parser.add_argument('output', type=Path)
args = parser.parse_args()
manifest = json.loads(Path(__file__).with_name("camera-table-sources.json").read_text())
data = [
    '/* SPDX-License-Identifier: GPL-2.0-only */',
    '/* K10A GPL sensor tables, generated with tools/camera-standby.py. */',
    '#ifndef CHOPIN_SENSOR_STANDBY_H',
    '#define CHOPIN_SENSOR_STANDBY_H',
]
for model, expected in [('ov64b40sunny',1805), ('ov16a1qofilm',553)]:
    directory = args.imgsensor/'src/common/v1_1'/(model+'_mipi_raw')
    source, = directory.glob('*Sensor.h')
    if hashlib.sha256(source.read_bytes()).hexdigest() != manifest[str(source.relative_to(args.imgsensor))]:
        raise ValueError('unrecognized hardware revision')
    table = source.read_text().split(model+'_init_setting[] = {')[1].split('};')[0]
    table = re.sub(r'//.*', '', table)
    numbers = [int(x.strip(),16) for x in table.split(',') if x.strip()]
    regs = list(zip(numbers[::2],numbers[1::2],strict=True))
    if len(regs)!=expected or regs[0]!=(0x0103,1):
        raise ValueError('unexpected standby sequence')
    if not all(0x0100 < reg <= 0xffff and 0 <= val <= 0xff for reg,val in regs):
        raise ValueError('unexpected streaming or invalid setting')
    data.append('static const u32 init_'+model+'[] = {')
    for j in range(0,len(regs),8):
        data.append('\t'+', '.join('0x%04x%02x'%item for item in regs[j:j+8])+',')
    data.append('};')
    print(model,len(regs),'register writes')

# GC02M1 (8-bit register address + 8-bit value, macro slot 2)
gc_dir = args.imgsensor/'src/common/v1_1/gc02m1sunny_mipi_raw'
gc_h = gc_dir/'gc02m1sunnymipi_Sensor.h'
gc_c = gc_dir/'gc02m1sunnymipi_Sensor.c'
if (hashlib.sha256(gc_h.read_bytes()).hexdigest() != manifest[str(gc_h.relative_to(args.imgsensor))] or
    hashlib.sha256(gc_c.read_bytes()).hexdigest() != manifest[str(gc_c.relative_to(args.imgsensor))]):
    raise ValueError('unrecognized gc02m1 hardware revision')
mirror = re.search(r'#define\s+GC02M1SUNNY_MIRROR\s+(0x[0-9a-fA-F]+|\d+)', gc_h.read_text()).group(1)
gc_tbl = gc_c.read_text().split('addr_data_pair_init_gc02m1sunny[] = {')[1].split('};')[0]
gc_tbl = re.sub(r'//.*|/\*.*?\*/', '', gc_tbl, flags=re.S).replace('GC02M1SUNNY_MIRROR', mirror)
gc_nums = [int(x.strip(), 0) for x in gc_tbl.split(',') if x.strip()]
gc_regs = list(zip(gc_nums[::2], gc_nums[1::2], strict=True))
if len(gc_regs) != 200 or gc_regs[-2:] != [(0xfe, 0x00), (0x3e, 0x00)]:
    raise ValueError('unexpected gc02m1 standby sequence')
if not all(0 <= r <= 0xff and 0 <= v <= 0xff and (r != 0x3e or v == 0) for r, v in gc_regs):
    raise ValueError('unexpected gc02m1 streaming or invalid setting')
data.append('static const u32 init_gc02m1sunny[] = {')
for j in range(0, len(gc_regs), 8):
    data.append('\t' + ', '.join('0x%02x%02x' % item for item in gc_regs[j:j+8]) + ',')
data.append('};')
print('gc02m1sunny', len(gc_regs), 'register writes')

# IMX355 (16-bit register address + 8-bit value, wide slot 3)
imx_c = args.imgsensor/'src/common/v1_1/imx355sunny_mipi_raw/imx355sunnymipiraw_Sensor.c'
if hashlib.sha256(imx_c.read_bytes()).hexdigest() != manifest[str(imx_c.relative_to(args.imgsensor))]:
    raise ValueError('unrecognized imx355 hardware revision')
imx_tbl = imx_c.read_text().split('imx355sunny_init_setting[] = {')[1].split('};')[0]
imx_tbl = re.sub(r'//.*|/\*.*?\*/', '', imx_tbl, flags=re.S)
imx_nums = [int(x.strip(), 0) for x in imx_tbl.split(',') if x.strip()]
imx_regs = list(zip(imx_nums[::2], imx_nums[1::2], strict=True))
if len(imx_regs) != 37 or not all(0x0100 < r <= 0xffff and 0 <= v <= 0xff for r, v in imx_regs):
    raise ValueError('unexpected imx355 standby sequence')
data.append('static const u32 init_imx355sunny[] = {')
for j in range(0, len(imx_regs), 8):
    data.append('\t' + ', '.join('0x%04x%02x' % item for item in imx_regs[j:j+8]) + ',')
data.append('};')
print('imx355sunny', len(imx_regs), 'register writes')

data.append('#endif')
with args.output.open('x') as dest:
    dest.write('\n'.join(data)+'\n')
