"""Capture an A/B scroll on a visible MyGoolApk page. Local measurement only."""
import argparse
import hashlib
import json
import os
from pathlib import Path
import re
import secrets
import subprocess
import sys
import time
import xml.etree.ElementTree as ET
sys.path.insert(0,str(Path(__file__).resolve().parents[1]/'tools'))
from thermal_window import assess

pkg='com.lemonfish.mycoolapkgo'
component=pkg+'/dev.oneo.nsgo.NsgoActivity'
adb=['adb','-s',os.environ['ANDROID_SERIAL']]
parser=argparse.ArgumentParser(description=__doc__)
parser.add_argument('directory',type=Path)
parser.add_argument('view',choices=('headline','local','feed'))
parser.add_argument('--no-trace',action='store_true',help='HWUI-only control for trace overhead')
parser.add_argument('--cpu',type=int,choices=(3,7),help='temporary RenderThread comparison')
args=parser.parse_args()
root=args.directory
os.umask(0o077)
root.mkdir()
def shell(text,timeout=20):
    return subprocess.check_output([*adb,'shell','-T',text],timeout=timeout,text=True).strip()
def require(ok,reason):
    if not ok: raise SystemExit(reason)
def focused():
    return component in shell('dumpsys window |grep mCurrentFocus || :')
def snapshot(label):
    require(focused(),'MyGoolApk must remain focused')
    text=subprocess.check_output([*adb,'exec-out','uiautomator dump /dev/tty 2>/dev/null'],
                                 timeout=26)
    if b'<hierarchy' not in text:
        if label=='finish': return [],None
        raise SystemExit('UI hierarchy unavailable')
    xml=text[text.index(b'<hierarchy'):text.index(b'</hierarchy>')+12]
    nodes=[n.attrib for n in ET.fromstring(xml).iter('node') if n.get('package')==pkg]
    if args.view=='local':
        scrolls=[n for n in ET.fromstring(xml).iter('node') if n.get('package')==pkg and
                 n.get('class')=='android.widget.ScrollView' and n.get('scrollable')=='true']
        require(scrolls,'no local scroll body')
        nodes=[n.attrib for n in scrolls[-1].iter('node')]
        require(any(n['class'].endswith('Switch') for n in nodes),'unexpected settings view')
    def coords(node):
        return tuple(map(int,re.findall(r'\d+',node['bounds'])))
    def classname(node):
        return node['class'].split('.')[-1]
    contents=[v for n in nodes if len(v:=n['text'] or n['content-desc'])>=3]
    grid=[(classname(n),coords(n)) for n in nodes]
    digest=lambda rows: hashlib.sha256(repr(rows).encode()).hexdigest()
    # Keep only local equality digests. No post content goes in the log.
    summary=dict(text_digest=digest(contents),layout_digest=digest(grid),
                 nodes=len(nodes),texts=len(contents),images=sum(classname(n)=='ImageView' for n in nodes))
    (root/(label+'.layout')).write_text(json.dumps(summary))
    print(label,'nodes',len(nodes),'images',summary['images'],flush=True)
    return nodes,coords

def clock():
    return float(shell('cat /proc/uptime').split()[0])
def read_state():
    return shell('cat /proc/uptime;pidof surfaceflinger;pidof system_server;pidof '+pkg+
                 ';dumpsys SurfaceFlinger --latency|head -1;cat /sys/class/power_supply/battery/temp;'
                 'if [ -r /sys/bus/platform/devices/chopin-present/stats ];then '
                 'cat /sys/bus/platform/devices/chopin-present/stats;fi;'
                 'p=/sys/bus/platform/devices/10027000.chopin-cpu/policy;'
                 'if [ -r "$p" ] && grep -q ^registered=1 "$p";then '
                 'echo cpu_policy;cat "$p";'
                 'for d in /sys/devices/system/cpu/cpufreq/policy*;do '
                 'echo "$d" "$(cat "$d/scaling_governor")";cat "$d/stats/time_in_state";done;fi')

report=assess('scroll',shell)
require(report['allowed'],'hot or rising too quickly')
(root/'temperature').write_text(json.dumps(report))
require('deviceLocked=0' in shell('dumpsys trust|grep deviceLocked'),'screen must already be unlocked')
require('1080x2400' in shell('wm size') and '440' in shell('wm density'),'display configuration changed')
slot=shell('getprop ro.boot.slot_suffix')
version=shell('dumpsys package '+pkg+' |grep -E "versionName=|versionCode="')
require('versionName=0.2.5' in version and 'versionCode=121 ' in version,'unexpected app build')
shell('input keyevent KEYCODE_WAKEUP;wm dismiss-keyguard')
time.sleep(.6)
if not focused():
    shell('am start -W -a android.intent.action.MAIN -c android.intent.category.LAUNCHER -n '+component)
time.sleep(1.5)
if args.view=='headline':
    nodes,coords=snapshot('launch')
    labels=[n for n in nodes if (n['text'] or n['content-desc'])=='头条' and n['class'].endswith('TextView')
            and 120<coords(n)[1]<500]
    require(len(labels)==1,'no headline tab')
    x,y,r,b=coords(labels[0])
    shell(f'input tap {(x+r)//2} {(y+b)//2}')
    time.sleep(4)
nodes,coords=snapshot('start')
require(any(n['scrollable']=='true' and 'Horizontal' not in n['class'] and coords(n)[1]<820
            and coords(n)[3]>1820 for n in nodes),'no tall scrollable list')
require(focused(),'wrong foreground window')
trace='/data/misc/perfetto-traces/chopin-scroll-'+secrets.token_hex(6)+'.pb'
conf='''
buffers {size_kb: 65536 fill_policy: RING_BUFFER }
buffers {size_kb: 8192 fill_policy: RING_BUFFER }
duration_ms: 15200
data_sources { config { name: "android.surfaceflinger.frametimeline" target_buffer: 1 }}
data_sources { config { name: "linux.ftrace" target_buffer: 0
  ftrace_config {
    ftrace_events: "sched/sched_switch"
    ftrace_events: "sched/sched_waking"
    ftrace_events: "power/cpu_frequency"
    atrace_categories: "gfx"
    atrace_categories: "view"
    atrace_apps: "com.lemonfish.mycoolapkgo"
    buffer_size_kb: 4096
    drain_period_ms: 150
  }
}}
'''
started=time.monotonic()
restore=None
try:
    if args.cpu is not None:
        require(args.view=='local' and args.no_trace,'use the static HWUI control only')
        pid=shell('pidof '+pkg)
        require(pid.isdigit(),'expected one app process')
        tid=shell('for c in /proc/'+pid+'/task/*/comm; do read n <"$c"; '
                  'if [ "$n" = RenderThread ]; then t=' + '"${c%/comm}"; echo "${t##*/}"; fi; done')
        require(tid.isdigit(),'expected one RenderThread')
        status=f'/proc/{pid}/task/{tid}'
        def affinity():
            return shell("awk '/^Cpus_allowed:/ {print $2}' "+status+'/status')
        old=affinity()
        require(re.fullmatch('[0-9a-fA-F]+',old) and int(old,16)&(1<<args.cpu),
                'CPU unavailable')
        restore=old
        shell(f'test "$(cat {status}/comm)" = RenderThread && taskset -p {1<<args.cpu:x} {tid}')
        require(int(affinity(),16)==1<<args.cpu,'affinity not applied')
    if not args.no_trace:
        result=subprocess.run([*adb,'shell','-T','perfetto','--txt','-c','-','--background-wait',
                               '-o',trace],input=conf,capture_output=True,text=True,timeout=28)
        (root/'recorder').write_text(result.stdout+result.stderr)
        require(result.returncode==0,'recorder startup failed')
    t0=clock()
    (root/'before').write_text(read_state()+'\n')
    shell('dumpsys gfxinfo '+pkg+' reset >/dev/null')
    windows=[]
    moves=[True,False]*4 if args.view=='local' else [True,True,True,False,True,False,True,False]
    for i,up in enumerate(moves):
        require(focused(),'stopping after a change of foreground window')
        begin,end=(1790,845) if up else (845,1790)
        rows=shell(f'cat /proc/uptime;input touchscreen swipe 494 {begin} 494 {end} 780;cat /proc/uptime')
        times=[float(row.split()[0]) for row in rows.splitlines()]
        require(len(times)==2 and .72<=times[-1]-times[0]<=1.45,'gesture out of tolerance')
        windows.append(times)
        time.sleep(.15)
    t1=clock()
    (root/'gestures').write_text(json.dumps(dict(view=args.view,slot=slot,windows=windows,start=t0,end=t1)))
    require(focused(),'lost foreground during trace')
    (root/'after').write_text(read_state()+'\n')
    (root/'framestats').write_text(shell('dumpsys gfxinfo '+pkg+' framestats')+'\n')
    if restore is not None:
        require(int(affinity(),16)==1<<args.cpu,'affinity changed during sampling')
        (root/'cpu').write_text(str(args.cpu))
    print(slot,args.view,'scroll',round(t1-t0,2),'s',flush=True)
    for line in (root/'framestats').read_text().splitlines():
        if re.match(r'^(Janky frames:|Total frames rendered:|Number |[59]\dth percentile:)',line):
            print(line,flush=True)
    elapsed=time.monotonic()-started
    if not args.no_trace:
        if elapsed<16.5: time.sleep(16.5-elapsed)
        subprocess.run([*adb,'pull','-q',trace,root/'trace.pb'],check=True,timeout=60)
        require((root/'trace.pb').stat().st_size>20000,'empty trace')
    snapshot('finish')
finally:
    if restore is not None:
        if shell(f'cat {status}/comm 2>/dev/null || :')=='RenderThread' and shell('pidof '+pkg)==pid:
            shell(f'taskset -p {restore} {tid}')
            require(affinity()==restore,'failed to restore app scheduling mask')
            print('RenderThread restored',flush=True)
    if not args.no_trace:
        shell('rm -f '+trace)
print('local measurements ready',flush=True)
