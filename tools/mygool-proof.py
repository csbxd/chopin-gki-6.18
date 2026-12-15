"""Export only aggregate HWUI, FrameTimeline and scheduler measurements."""
from pathlib import Path
import argparse
import csv
import io
import json
import re
import statistics
import subprocess

def check(ok,why):
    if not ok:
        raise ValueError(why)

def cpu_residency(before,after):
    """Use CPUFreq statistics over the whole capture, including gaps between drags."""
    def snapshot(lines):
        pos=lines.index('cpu_policy')
        status={k:int(v) for k,v in re.findall(r'(\w+)=(\d+)',lines[pos+1])}
        check(status['registered']==1 and status['fault']==status['errors']==0,'CPU policy error')
        groups={}
        for line in lines[pos+2:]:
            col,value=line.split()
            if col.startswith('/sys/devices/system/cpu/cpufreq/'):
                check(value=='schedutil','changed governor')
                group=groups.setdefault(Path(col).name,{})
            else:
                group[int(col)]=int(value)
        return status['changes'],groups
    n,a=snapshot(before)
    m,b=snapshot(after)
    check(m>=n and a.keys()==b.keys() and 'policy4' in b,'changed CPU topology')
    result={}
    for name,states in b.items():
        check(a[name].keys()==states.keys(),'frequency table changed')
        counts={freq:t-a[name][freq] for freq,t in states.items()}
        total=sum(counts.values())
        check(min(counts.values())>=0 and total>0,'invalid residency')
        result[name]=dict(mean_MHz=round(sum(f*t for f,t in counts.items())/total/1000,1),
                          percent_by_kHz={str(f):round(t*100/total,2) for f,t in counts.items()})
    return dict(governor='schedutil',changes=m-n,policies=result)

def perf(directory,tool,pid,sf,window):
    trace=directory/'trace.pb'
    t0=int(window['start']*1e9)
    t1=int(window['end']*1e9)
    spans=window['windows']
    # Use a common middle interval in each drag, excluding the command
    # startup, release and variable fling tail. All swipes run for 780 ms.
    groups=' OR '.join(f'(ts+dur BETWEEN {round((end-.68)*1e9)} AND {round((end-.04)*1e9)})'
                       for _,end in spans)
    sql=f"""
    CREATE PERFETTO VIEW app_frames AS
        SELECT a.* FROM actual_frame_timeline_slice a JOIN process p USING(upid)
        WHERE p.pid={pid} AND a.layer_name LIKE '%com.lemonfish.mycoolapkgo%'
          AND a.ts BETWEEN {t0} AND {t1} AND a.dur>0;
    CREATE PERFETTO VIEW app_slices AS
        SELECT s.ts,s.dur,s.name FROM slice s JOIN thread_track tr ON tr.id=s.track_id
        JOIN thread t USING(utid) JOIN process p USING(upid)
        WHERE p.pid={pid} AND t.name='RenderThread' AND s.ts BETWEEN {t0} AND {t1} AND s.dur>0;
    WITH ops AS (
        SELECT CASE
            WHEN name GLOB 'DrawFrames*' THEN 'render'
            WHEN name GLOB 'flush commands*' THEN 'flush'
            WHEN name GLOB 'flush layers*' THEN 'layers'
            WHEN name GLOB 'Texture upload(*' THEN 'uploads'
            WHEN name GLOB 'prepareTree*' THEN 'tree'
            WHEN name GLOB 'AtlasTextOp*' THEN 'glyphs'
            WHEN name GLOB 'DrawAtlasPathOp*' THEN 'paths'
            ELSE 'other' END AS op,dur FROM app_slices
    )
    SELECT op AS key,count(*) AS n,sum(dur) AS ns FROM ops WHERE op!='other' GROUP BY op
    UNION ALL SELECT 'surfaces',count(DISTINCT substr(name,1,instr(name,')'))),0
        FROM app_slices WHERE name GLOB 'Texture upload(*) *x*'
    UNION ALL SELECT 'small_masks',count(*),sum(dur) FROM app_slices
        WHERE name GLOB 'Texture upload(*) 66x66'
    UNION ALL SELECT 'large_masks',count(*),sum(dur) FROM app_slices
        WHERE name GLOB 'Texture upload(*) 992x655'
    UNION ALL SELECT 'timeline',count(*),sum(dur) FROM app_frames
    UNION ALL SELECT 'app_miss',count(*),0 FROM app_frames WHERE jank_type LIKE '%App Deadline Missed%'
    UNION ALL SELECT 'display_miss',count(*),0 FROM app_frames WHERE jank_type LIKE '%Display HAL%'
    UNION ALL SELECT 'dropped',count(*),0 FROM app_frames WHERE present_type='Dropped Frame'
    UNION ALL SELECT 'sf',count(*),sum(a.dur) FROM actual_frame_timeline_slice a
        JOIN process p USING(upid) WHERE p.pid={sf} AND a.ts BETWEEN {t0} AND {t1} AND a.dur>0
    UNION ALL SELECT 'sf_late',count(*),0 FROM actual_frame_timeline_slice a
        JOIN process p USING(upid) WHERE p.pid={sf} AND a.ts BETWEEN {t0} AND {t1} AND a.dur>0
        AND a.present_type='Late Present'
    UNION ALL SELECT 'drag',count(DISTINCT display_frame_token),0 FROM app_frames
        WHERE present_type IN ('On-time Present','Late Present','Early Present') AND ({groups})
    UNION ALL SELECT 'render_cpu',count(*),sum(min(s.ts+s.dur,{t1})-max(s.ts,{t0}))
        FROM sched s JOIN thread t USING(utid) JOIN process p USING(upid)
        WHERE s.dur>0 AND s.ts+s.dur>{t0} AND s.ts<{t1} AND p.pid={pid} AND t.name='RenderThread'
    UNION ALL SELECT 'cpu_'||s.cpu,count(*),sum(min(s.ts+s.dur,{t1})-max(s.ts,{t0}))
        FROM sched s JOIN thread t USING(utid) JOIN process p USING(upid)
        WHERE s.dur>0 AND s.ts+s.dur>{t0} AND s.ts<{t1} AND p.pid={pid} AND t.name='RenderThread'
        GROUP BY s.cpu
    UNION ALL SELECT 'ui_cpu',count(*),sum(min(s.ts+s.dur,{t1})-max(s.ts,{t0}))
        FROM sched s JOIN thread t USING(utid)
        WHERE s.dur>0 AND s.ts+s.dur>{t0} AND s.ts<{t1} AND t.tid={pid};
    """
    proc=subprocess.run([tool,'-Q',sql,trace],text=True,capture_output=True,timeout=45)
    if proc.returncode:
        raise ValueError(proc.stderr[-400:])
    rows={r['key']:(int(r['n']),0 if r['ns']=='[NULL]' else int(r['ns']))
          for r in csv.DictReader(io.StringIO(proc.stdout.strip()))}
    check(rows['timeline'][0]>0 and rows.get('render',[0])[0]>0,'missing Android frames')
    n=rows['render'][0]
    summary=dict(timeline_frames=rows['timeline'][0],app_deadline_misses=rows['app_miss'][0],
                 display_hal_misses=rows['display_miss'][0],dropped=rows['dropped'][0],
                 display_frames=rows['sf'][0],display_late=rows['sf_late'][0],
                 completed_during_drag=rows['drag'][0],drag_seconds=.64*len(spans),
                 drag_fps=round(rows['drag'][0]/(.64*len(spans)),2))
    summary['render_draws']=n
    cores=[rows.get('cpu_'+str(i),(0,0))[1] for i in range(8)]
    check(sum(cores)==rows['render_cpu'][1] and sum(cores)>0,'missing RenderThread CPU records')
    summary['render_cpu_percent']=[round(100*x/sum(cores),2) for x in cores]
    summary['render_a55_percent']=round(100*sum(cores[:4])/sum(cores),2)
    for name in ('render','flush','layers','uploads','tree','glyphs','paths','render_cpu','ui_cpu'):
        if name in rows:
            count,ns=rows[name]
            summary[name+'_ms_per_draw']=round(ns/1e6/n,3)
            if name=='uploads':
                summary['uploads']=count
                summary['uploads_per_draw']=round(count/n,2)
                summary['us_per_upload']=round(ns/1000/count,2)
                summary['distinct_uploaded_surface_ids']=rows['surfaces'][0]
                for label,dimensions in (('small_masks','66x66'),('large_masks','992x655')):
                    calls,elapsed=rows[label]
                    if calls:
                        summary['upload_'+dimensions]=dict(calls=calls,mean_us=round(elapsed/calls/1000,2))
    return summary

def reduce(directory,tool):
    frames=(directory/'framestats').read_text()
    def val(pattern):
        return int(re.search(pattern,frames)[1])
    window=json.loads((directory/'gestures').read_text())
    check(len(window['windows'])==8,'missing gestures')
    a,b=[(directory/key).read_text().splitlines() for key in ('before','after')]
    check(a[1:4]==b[1:4] and all(x.isdigit() for x in a[1:4]),'process restarted')
    check('[com.lemonfish.mycoolapkgo]' in frames,'unexpected target')
    durations=[int(line.split(',')[11]) for line in frames.splitlines()
               if line.startswith('0,') and int(line.split(',')[11])>0]
    total=val(r'Total frames rendered: (\d+)')
    jank=val(r'Janky frames: (\d+)')
    check(total>20 and durations,'insufficient frames')
    out=dict(slot=window['slot'],view=window['view'],hwui_frames=total,hwui_janky=jank,
             hwui_jank_pct=round(100*jank/total,2),median_ms=val(r'50th percentile: (\d+)ms'),
             p95_ms=val(r'95th percentile: (\d+)ms'),gpu_median_ms=val(r'50th gpu percentile: (\d+)ms'),
             interval_sample=len(durations),median_interval_hz=round(1e9/statistics.median(durations),2),
             battery_before_deciC=int(a[5]),battery_after_deciC=int(b[5]))
    for stage in ('start','finish'):
        f=directory/(stage+'.layout')
        if f.is_file():
            state=json.loads(f.read_text())
            out[stage+'_view_count']=state['nodes']
            out[stage+'_image_views']=state['images']
    if (directory/'trace.pb').is_file():
        out['trace']=perf(directory,tool,int(a[3]),int(a[1]),window)
    if 'cpu_policy' in a or 'cpu_policy' in b:
        check('cpu_policy' in a and 'cpu_policy' in b,'partial CPU policy data')
        out['frequency']=cpu_residency(a,b)
    if out['slot']=='_a':
        def counts(lines):
            return {k:int(v) for k,v in re.findall(r'\b(irq|completed|cancelled|missed|band_timeouts|full)=(\d+)',' '.join(lines[6:]))}
        first,last=counts(a),counts(b)
        out['display_delta']={k:last[k]-first[k] for k in first}
    return out

if __name__=='__main__':
    ap=argparse.ArgumentParser()
    ap.add_argument('directory',type=Path)
    ap.add_argument('--tp',type=Path,required=True)
    opt=ap.parse_args()
    print(json.dumps(reduce(opt.directory,opt.tp.resolve()),indent=2))
