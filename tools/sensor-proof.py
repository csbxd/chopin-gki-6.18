"""Collect aggregate Android application, firmware and interrupt evidence."""
from pathlib import Path
import argparse
import json
import re


def require(ok, msg):
    if not ok:
        raise ValueError(msg)


def motion(file):
    txt=file.read_text()
    vals=dict(re.findall(r'^INSTRUMENTATION_RESULT: (\w+)=(.+)$',txt,re.M))
    name=vals['name']
    require(re.fullmatch('[a-zA-Z_0-9 ]+',name),'unexpected sensor name')
    record=dict(type=int(vals['type']),name=name,passed='INSTRUMENTATION_CODE: -1' in txt)
    if not record['passed']:
        record['failure']='registration' if 'Exception: registration' in txt else 'event validation'
        return record
    for k in ['samples','spanMs','maxGapMs','changed','invalid']:
        record[k]=int(vals[k])
    record['meanMagnitude']=round(float(vals['meanMagnitude']),5)
    require(0<record['samples'] and not record['invalid'],'no valid events')
    if record['type'] in (1,2,4):
        require(record['samples']>=20 and record['spanMs']>1000 and record['changed']>=3,
                'insufficient continuous events')
    if record['type']==1:
        require(7<=record['meanMagnitude']<=13,'unexpected accelerometer scale')
    return record


def delta(first,second):
    def sample(path):
        lines=path.read_text().splitlines()
        irq=next(l for l in lines if l.endswith('chopin-nanohub') and '470 Level' in l)
        accel=next(l for l in lines if l.startswith('type=1 '))
        values=dict(re.findall(r'(\w+)=(\d+)',accel))
        require(int(values['rate'])==51200,'not the 50 Hz background workload')
        counts=next(l for l in lines if l.startswith('started='))
        commands=int(re.search(r'\bcommands=(\d+)',counts)[1])
        return (float(lines[0].split()[0]),sum(map(int,irq.split()[1:9])),
                int(values['received']),int(values.get('latency_ns','0')),commands)
    a,b=sample(first),sample(second)
    require(b[0]-a[0]>=10 and b[1]>a[1] and b[2]>a[2] and b[3]==a[3],'invalid interval')
    require(a[4]==b[4],'other sensor activity changed during comparison')
    return dict(seconds=round(b[0]-a[0],3),interrupts=b[1]-a[1],
                samples=b[2]-a[2], max_latency_ns=b[3],
                interrupts_per_second=round((b[1]-a[1])/(b[0]-a[0]),3))


def fusion(path):
    text=path.read_text()
    require('INSTRUMENTATION_CODE: -1' in text,'incomplete fusion test')
    rows={}
    for matches in re.finditer(r'^INSTRUMENTATION_RESULT: t(\d+)_(\w+)=([\d.e+-]+|true|false)$',
                               text,re.M):
        sensor,key,raw=matches.groups()
        if key=='registered':
            value=raw=='true'
        elif key=='norm':
            value=round(float(raw),8)
        else:
            value=int(raw)
        rows.setdefault(sensor,{})[key]=value
    require(sorted(map(int,rows))==[3,9,10,11,15,20],'unexpected fusion list')
    for sensor,row in rows.items():
        require(row['registered'] and row['flushes']>0 and not row['invalid'] and
                row['samples']>=20 and row['spanMs']>=1000, 'incomplete sensor '+sensor)
        if sensor in ('11','15','20'):
            require(0.8<row['norm']<1.2, 'rotation vector')
    require(7<rows['9']['norm']<13, 'gravity')
    return rows


if __name__=='__main__':
    p=argparse.ArgumentParser(description=__doc__)
    p.add_argument('status',type=Path)
    p.add_argument('--applications',type=Path)
    p.add_argument('--fusion',type=Path)
    p.add_argument('--idle',type=Path,nargs=2)
    a=p.parse_args()
    text=a.status.read_text()
    require('started=1' in text and 'ready=1' in text and 'config=1' in text and 'init=1' in text,
            'firmware not initialized')
    report=dict()
    for key in ('commands','errors','irq_faults','dropped','bad_time','backwards','bad_fifo',
                'records','header_wp','packet_wp','anchors','counter_syncs'):
        report[key]=int(re.search(r'\b'+key+r'=(\d+)\b',text)[1])
    report['advertised_types']=[int(n) for n in re.findall(r'^type=(\d+) supported=1',text,re.M)]
    if a.applications:
        report['applications']=sorted((motion(f) for f in a.applications.glob('sensor-*.log')),
                                      key=lambda m:m['type'])
        require(report['applications'],'empty application records')
    if a.idle:
        report['screen_off']=delta(*a.idle)
    if a.fusion:
        report['fusion']=fusion(a.fusion)
    if 'timeouts=' in text:
        for key in ('timeouts','late','rejected','retries','recovered','wake_errors'):
            report[key]=int(re.search(r'\b'+key+r'=(\d+)\b',text)[1])
    print(json.dumps(report,indent=2))
