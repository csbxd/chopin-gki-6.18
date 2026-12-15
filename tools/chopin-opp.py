"""Check the exact handoff and stock PP OPP requirements before a 6.18 run.

The input contains only the stock /proc/cpufreq/MT_CPU_DVFS_* directory
headings and their cpufreq_oppidx records. Use on the characterized phone.
"""
import argparse
import json
from pathlib import Path
import re


def verify(text):
    source=(Path(__file__).resolve().parents[1]/'chopin/chopin-cpu.c').read_text()
    table=source.split(' big_table[] = {',1)[1].split('};',1)[0]
    targets=[(int(f)*1000,int(s)*6250) for f,s in re.findall(r'OPP\((\d+), (\d+)\)',table)]
    if len(targets)!=13 or targets[0]!=(730000,650000) or targets[-1]!=(2600000,887500):
        raise ValueError('unexpected target table')
    for a,b in zip(targets,targets[1:]):
        if a[0]>=b[0] or a[1]>b[1]:
            raise ValueError('non-monotonic transitions')
    rows={}
    maxima={'L':targets[-1],'B':targets[-1],'LL':(2000000,818750),'CCI':(1700000,850000)}
    for domain,top in maxima.items():
        data=text.split('/proc/cpufreq/MT_CPU_DVFS_'+domain+'\n',1)[1].split('/proc/cpufreq/',1)[0]
        pairs=[(int(f),int(v)*10) for f,v in re.findall(r'^\s*\d+\s+\((\d+), (\d+)\)',data,re.M)]
        if len(pairs)!=16 or len(set(f for f,_ in pairs))!=16 or max(pairs)!=top:
            raise ValueError('unknown 26G26G calibration')
        if domain in ('LL','CCI'):
            run=int(re.search(r'^#define SP_RUN (\d+)$',source,re.M)[1])*6250
            if run!=900000 or any(v+50000>run for _,v in pairs):
                raise ValueError('SP handoff does not cover both stock domains')
            continue
        rows[domain]=sorted(pairs)
    result=[]
    for f,uv in targets:
        needs=[next(v for x,v in row if x>=f) for row in rows.values()]
        if uv<max(needs) or uv>887500 or uv%6250:
            raise ValueError('outside measured envelope at '+str(f))
        result.append(dict(kHz=f,processor_uV=uv,sram_uV=uv+100000,
                           highest_required_uV=max(needs)))
    return result


if __name__=='__main__':
    parser=argparse.ArgumentParser(description=__doc__)
    parser.add_argument('readings',type=Path,nargs='+')
    reports=[verify(p.read_text()) for p in parser.parse_args().readings]
    if any(r!=reports[0] for r in reports):
        raise ValueError('stock readings disagree')
    print(json.dumps(reports[0],indent=2))
