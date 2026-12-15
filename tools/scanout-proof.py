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
        'writer','front','bad','failures','stopped','reference_points','restored')
for name in fields:
    found=re.findall(r'\b'+name+r'=(-?\d+)\b',data)
    if found:
        out[name]=int(found[-1])
for name in ('work','bands','varied_bits','component_offsets','both','reference','variance'):
    found=re.search(r'\b'+name+r'=([a-f0-9,/]+)\b',data)
    if found:
        out[name]=found[1]
if 'test' not in out or out.get('readout',0) != sum(out[k] for k in ('known','wrong','other','dark')):
    raise ValueError('missing or inconsistent OVL test counters')
if out['stopped'] or out['bad'] or out['failures'] or data.count('err=0 ovlerr=0 matched=1')!=2:
    raise ValueError('display scanout or readback failure')
if 'reference' in out:
    out['reference_samples']=int(re.search(r'\breference=[a-f0-9]+ samples=(\d+)',data)[1])
    if out['qualified'] and (
            out['reference']!='ffffff' or out['reference_points']!=24 or out['restored']!=1 or
            out['variance']!='0' or out['both']!='ffffff' or out['distinct']!=24 or
            out['known']!=out['readout'] or out['readout']<48 or out['varied_bits']!='0' or
            out['work']!='3,3,3' or out['memory']!=56 or out['test']!=0):
        raise ValueError('unverified active framebuffer comparison')
out['dsi_errors']=int(re.search(r'\bdsi_errors=([0-9a-f]+)',data)[1],16)
out['horizontal_bytes']=[int(x) for x in re.search(r'\bh=([0-9,]+)',data)[1].split(',')]
out['vertical_lines']=[int(x) for x in re.search(r'\bv=([0-9,]+)',data)[1].split(',')]
out['matched_halves']=2
out['optical_confirmation']=False
print(json.dumps(out, indent=2))
