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
    fixed = 'fixed_primary=1' in lines
    for key in ('irq','verified','intervals','sum_ns','gaps','fast',
                'expired','bad','failures','period_ns','starts'):
        m=re.search(r'\b'+key+r'=(\d+)\b',lines)
        require(m is not None, 'missing '+key)
        out[key]=int(m[1])
    if not fixed:
        for key in ('queued','flips','replaced','skipped','deadline_ns'):
            out[key]=int(re.search(r'\b'+key+r'=(\d+)',lines)[1])
    timed = (fixed or 'writer=0' in lines) and 'timing_ready=1' in lines
    require('available=1 stopped=0' in lines and (timed or 'writer=1' in lines),
            'display producer missing')
    if timed:
        for key in ('upper', 'lower', 'timeouts'):
            out[key]=int(re.search(r'\b'+key+r'=(\d+)',lines)[1])
    if 'owner=1 ' in lines:
        for key in ('issued','completed','cancelled','full'):
            out[key]=int(re.search(r'\b'+key+r'=(\d+)',lines)[1])
        require(0<=out['issued']-out['completed']<=4,'invalid outstanding frame count')
    bands=re.search(r'\bbands=(\d+),(\d+),(\d+),(\d+) missed=(\d+) band_timeouts=(\d+)',lines)
    if bands:
        out['bands']=list(map(int,bands.groups()[:4]))
        out['missed'],out['band_timeouts']=map(int,bands.groups()[4:])
    require('dsi_errors=0\n' in lines and lines.count('err=0 ovlerr=0 matched=1')==2,
            'scanout status')
    require(not any(out[k] for k in ('bad','failures','expired')), 'display driver error')
    if not fixed:
        out['front']=int(re.search(r'\bfront=(\d+)',lines)[1])
        require((out['front']==3) if timed else (out['front'] in (0,1,2)), 'wrong buffer selection')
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
key='completed' if 'completed' in first else 'lower' if 'lower' in first else 'flips'
for a,b in zip(window,window[1:]):
    require(a['period_ns']==b['period_ns'] and a['irq'] < b['irq'] and a[key] < b[key]
            and a['starts']==b['starts'], 'not a continuous sample')
changes={k:last[k]-first[k] for k in ('irq','queued','flips','replaced','skipped','verified',
                                       'intervals','sum_ns','gaps','fast') if k in first}
require(changes['intervals']>0 and changes['sum_ns']>0,'missing timestamps')
changes['physical_hz']=round(changes['intervals'] * 1e9 / changes['sum_ns'],3)
changes['seconds']=round(time[-1]-time[0],3)
if 'bands' in first:
    changes['bands']=[b-a for a,b in zip(first['bands'],last['bands'])]
    changes['band_timeouts']=last['band_timeouts']-first['band_timeouts']
    changes['missed']=last['missed']-first['missed']
    changes['transport']='four_band_primary'
elif key=='flips':
    changes['flips_per_s']=round(changes['flips'] / changes['seconds'],3)
else:
    for field in ('lower','upper','timeouts'):
        changes[field]=last[field]-first[field]
    changes['lower_windows_per_s']=round(changes['lower'] / changes['seconds'],3)
    changes['transport']='timed_primary'
if 'front' in last:
    changes['front_pages_sampled']=sorted({s['front'] for s in window})
    changes['max_write_ns_since_boot']=last['deadline_ns']
else:
    changes['fixed_primary']=True
if 'completed' in first:
    require(all('completed' in row for row in window),'lost fence owner')
    for attr in ('issued','completed','cancelled','full'):
        changes[attr]=last[attr]-first[attr]
    changes['completed_per_s']=round(changes['completed'] / changes['seconds'],3)
    changes['max_in_flight_sampled']=max(row['issued']-row['completed'] for row in window)
    changes['clean_fences_since_boot']=not (last['cancelled'] or last['full'])
changes['paired_bases']=True
changes['display_error_latches']=0
changes['samples']=len(window)
copy=re.findall(r'120 copies avg_us=(\d+) max_us=(\d+)',(root/'copy').read_text())
check=dict(stable_services=True, sf_period_ns=int(pre[4]), app=app, hardware_sample=changes,
           recent_120_frame_copy_windows_us=[dict(mean=int(a),peak=int(b)) for a,b in copy[-4:]],
           optical_confirmation=False)
if key!='flips':
    log=(root/'copy').read_text()
    trace=re.findall(r'K10A primary ([a-z0-9_= -]+)',log)
    check['cumulative_primary']=[{k:int(v) for k,v in re.findall(r'(\w+)=(-?\d+)',line)}
                                 for line in trace if 'min_slack_us=' in line]
    # Monotonic timestamps can be aligned here on the awake host only.
    # Use whole batches within the sample. A log line can cover activity
    # before this scroll, so ignore the batch ending at the first timestamp.
    reports=[]
    for ts,line in re.findall(r'^\s*(\d+\.\d+).*?K10A primary ([a-z0-9_= -]+)',log,re.M):
        if time[0] <= float(ts) <= time[-1] and 'min_slack_us=' in line:
            reports.append({k:int(v) for k,v in re.findall(r'(\w+)=(-?\d+)',line)})
    if len(reports)>=2 and all(b['shown']-a['shown']==60 for a,b in zip(reports,reports[1:])):
        subset={k:reports[-1][k]-reports[0][k] for k in
                ('submitted','shown','replaced','late','waits_failed')}
        part='max_band_copy_us' if 'bands' in first else 'max_half_copy_us'
        subset[part]=max(r['max_copy_us'] for r in reports[1:])
        subset['min_slack_us']=min(r['min_slack_us'] for r in reports[1:])
        if 'bands' in first:
            subset['max_acquire_us']=max(r['max_wait_us'] for r in reports[1:])
            subset['max_queue_us']=max(r['queue_us'] for r in reports[1:])
        check['inside_scroll']=subset
print(json.dumps(check,indent=2))
