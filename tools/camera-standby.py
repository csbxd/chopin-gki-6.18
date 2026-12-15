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
data.append('#endif')
with args.output.open('x') as dest:
    dest.write('\n'.join(data)+'\n')
