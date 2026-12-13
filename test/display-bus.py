"""Check MT6893 bus telemetry independently from the hardware trial."""
from pathlib import Path
import re
import sys

sys.path.insert(0, str(Path(__file__).resolve().parents[1]/'tools'))
from scan_metrics import read_bus

left = 'chopin fetch pipe=0 weight=7 limit=24 busy=2 req=0 valid=81 ready=12 fsm=40 fault=0\n'
right = 'chopin fetch pipe=1 weight=1 limit=6 busy=36 req=2 valid=0 ready=86 fsm=20 fault=2204\n'
frame = 'chopin bus initial=0 mode=1 emi=c0000 sodi=5500 dsi_fault=5000\n'
assert not read_bus(left + frame + right + frame)
assert not read_bus(right + left + frame)
one, = read_bus(left + right + frame)
assert one['mode'] == 1 and not one['initial']
assert one['emi_mask'] == 0xc0000 and one['sodi_mask'] == 0x5500
assert one['dsi_buffer_underrun'] and one['dsi_input_unfinished']
a,b = one['ports']
assert a['larb'] == 1 and b['larb'] == 0
assert a['limit'] == 24 and b['limit'] == 6
assert a['ovl_flags'] == 0 and b['ovl_flags'] == 0x2204
for bad in ['busy=101','fault=100','dsi_fault=2000','emi=400']:
    line = re.sub(r'\b'+bad.split('=')[0]+'=[0-9a-f]+', bad, left+right+frame)
    try:
        read_bus(line)
    except ValueError:
        continue
    raise SystemExit('accepted '+bad)
print('port, pair, status and range checks passed')
