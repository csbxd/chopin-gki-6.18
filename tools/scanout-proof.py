"""Keep only the display qualification and rate measurements from a boot."""
import json
from pathlib import Path
import re
import sys

data=Path(sys.argv[1]).read_text()
out={}
fields=('target_hz','active_hz','measured_ns','commands','rollbacks','mode_result',
        'qualified','test','memory','readout','known','wrong','other','dark',
        'passes','distinct','timing_ready','upper','lower','timeouts',
        'writer','front','bad','failures','stopped')
for name in fields:
    found=re.findall(r'\b'+name+r'=(-?\d+)\b',data)
    if found:
        out[name]=int(found[-1])
for name in ('work','bands','varied_bits','component_offsets','both'):
    found=re.search(r'\b'+name+r'=([a-f0-9,/]+)\b',data)
    if found:
        out[name]=found[1]
if 'test' not in out or out.get('readout',0) != sum(out[k] for k in ('known','wrong','other','dark')):
    raise ValueError('missing or inconsistent OVL test counters')
if out['stopped'] or out['bad'] or out['failures'] or data.count('err=0 ovlerr=0 matched=1')!=2:
    raise ValueError('display scanout or readback failure')
out['dsi_errors']=int(re.search(r'\bdsi_errors=([0-9a-f]+)',data)[1],16)
out['horizontal_bytes']=[int(x) for x in re.search(r'\bh=([0-9,]+)',data)[1].split(',')]
out['vertical_lines']=[int(x) for x in re.search(r'\bv=([0-9,]+)',data)[1].split(',')]
out['matched_halves']=2
out['optical_confirmation']=False
print(json.dumps(out, indent=2))
