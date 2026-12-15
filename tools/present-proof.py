"""Report application draws and actual K10A overlay commits independently."""
from pathlib import Path
import json
import re
import sys

def require(ok, reason):
    if not ok:
        raise ValueError(reason)

def parse_sample(lines):
    out={}
    for key in ('irq','queued','flips','replaced','skipped','verified','intervals','sum_ns',
                'deadline_ns','gaps','fast','expired','bad','failures','period_ns','starts'):
        m=re.search(r'\b'+key+r'=(\d+)\b',lines)
        require(m is not None, 'missing '+key)
        out[key]=int(m[1])
    require('available=1 stopped=0' in lines and 'writer=1' in lines, 'display producer missing')
    require('dsi_errors=0\n' in lines and lines.count('err=0 ovlerr=0 matched=1')==2,
            'scanout status')
    require(not any(out[k] for k in ('bad','failures','expired')), 'display driver error')
    out['front']=int(re.search(r'\bfront=(\d+)',lines)[1])
    require(out['front'] in (0,1,2), 'using boot buffer')
    return out

root=Path(sys.argv[1])
pre, post=[(root/name).read_text().splitlines() for name in ('pre','post')]
require(pre[1:4] == post[1:4] and all(pid.isdigit() for pid in pre[1:4]),'service restart')
require(all(l[0].startswith('active=1 stopping=0') for l in (pre,post)) and
        post[-2:]==['0','Enforcing'], 'session')
require(pre[4]==post[4] and pre[4].isdigit(), 'mode changed')
txt=(root/'result').read_text()
require('INSTRUMENTATION_CODE: -1' in txt,'foreground scroll did not finish')
values=dict(re.findall(r'^INSTRUMENTATION_RESULT: (\w+)=([\d.]+)$',txt,re.M))
app={k:round(float(values[k]),3) for k in ('mode_hz','draws_per_s')}
app.update({k:int(values[k]) for k in ('draws','gaps_over_1_5_periods','median_us','p95_us')})
parts=re.split(r'^([\d.]+) [\d.]+\n',(root/'during').read_text(),flags=re.M)
time=[float(s) for s in parts[1::2]]
window=[parse_sample(s) for s in parts[2::2]]
require(len(window)>=5 and time[-1]-time[0]>2,'short motion sample')
first,last=window[0],window[-1]
for a,b in zip(window,window[1:]):
    require(a['period_ns']==b['period_ns'] and a['irq'] < b['irq'] and a['flips'] < b['flips']
            and a['starts']==b['starts'], 'not a continuous sample')
changes={k:last[k]-first[k] for k in ('irq','queued','flips','replaced','skipped','verified',
                                       'intervals','sum_ns','gaps','fast')}
require(changes['intervals']>0 and changes['sum_ns']>0,'missing timestamps')
changes['physical_hz']=round(changes['intervals'] * 1e9 / changes['sum_ns'],3)
changes['seconds']=round(time[-1]-time[0],3)
changes['flips_per_s']=round(changes['flips'] / changes['seconds'],3)
changes['front_pages_sampled']=sorted({s['front'] for s in window})
changes['max_write_ns_since_boot']=last['deadline_ns']
changes['paired_bases']=True
changes['display_error_latches']=0
changes['samples']=len(window)
copy=re.findall(r'120 copies avg_us=(\d+) max_us=(\d+)',(root/'copy').read_text())
check=dict(stable_services=True, sf_period_ns=int(pre[4]), app=app, hardware_sample=changes,
           recent_120_frame_copy_windows_us=[dict(mean=int(a),peak=int(b)) for a,b in copy[-4:]],
           optical_confirmation=False)
print(json.dumps(check,indent=2))
