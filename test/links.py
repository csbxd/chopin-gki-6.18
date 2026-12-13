"""Check trace decoding including missing, torn, duplicate and impossible data."""
from pathlib import Path
import re
import sys

root = Path(__file__).resolve().parents[1]
sys.path.insert(0,str(root/'tools'))
from link_metrics import LINKS, decode, summarize, compare, read_masks
s = (root/'chopin/bootfb.c').read_text().split('} chopin_links[] = {')[1].split('};')[0]
ids = {32*i+int(x) for i,g in enumerate(re.findall(r'{([^}]+)}', s))
       for x in re.findall(r'BIT\((\d+)\)',g)}
assert ids == set(LINKS) and len(set(LINKS.values())) == 28
def sample(v,r,b,irq):
    return (f'link dsc=1 irq={irq} wh=438/95f slice=21c/13 chunk=21c mode=1 shadow=2 '
            'mutex=1/41/3/7 '+' '.join(f'{k}={v},{r},{b}' for k in LINKS))
moving = sample(80,25,9,1)
stuck = sample(100,0,0,9)
assert decode('no data') is None
for bad in (sample(100,100,0,1),sample(0,0,1,1),sample(101,0,0,1),
            moving.rsplit(' ',1)[0], moving+' 2=1,1,1', moving+'\n'+moving):
    try:
        decode(bad)
    except ValueError:
        continue
    raise SystemExit('invalid input accepted')
summary = summarize(['31.5 blank=4\n'+moving,'42.5 blank=4\n'+stuck])
pairs = [dict(uptime_s=31.5+11*i,sweeping=i==0,maximum_lines=[2400,2400] if not i else [2,8],
              dsi_buffer_underrun=bool(i), dsi_input_unfinished=bool(i)) for i in (0,1)]
r=compare(dict(links=summary,boot_bus_trace=pairs))
assert r['sweeping']['medians']['dsc_in0']==[80,25,9]
assert r['stalled']['medians']['dsi0_in']==[100,0,0]
mask = '146,1,147,21c0960,7,4096,0'
record = f'mask applied=1 pipe0={mask} pipe1={mask}'
state = read_masks(record)
assert state['applied'] and len(state['pipes']) == 2
for pipe in state['pipes']:
    assert pipe['width'] == 540 and pipe['height'] == 2400
    assert pipe['relay'] and pipe['dram_mode'] and pipe['enabled']
    assert pipe['initial'] ^ pipe['config'] == 1
    assert not pipe['in_lk_fb']
for bad in (record.split(' pipe1')[0],record.replace('pipe1','pipe0'),record+'\n'+record):
    try:
        read_masks(bad)
    except ValueError:
        continue
    raise SystemExit('invalid mask record accepted')
print('MT6885 link decoding passed')
