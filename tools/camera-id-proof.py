"""Summarize the four sequenced physical camera checks, without raw logs."""
import argparse
import json
from pathlib import Path
import re

probes=[('main','OV64B40',0x6442),('front','OV16A1Q',0x1641),
        ('macro','GC02M1',0x02e0),('wide','IMX355',0x0355)]


def check(value,reason):
    if not value:
        raise ValueError(reason)


def read(path):
    data=path.read_text()
    check('parent_khz=2496000 vio_uv=1800000 vio_on=0 fault=0' in data,
          'clock parent, VCAMIO or cleanup mismatch')
    rows={}
    for slot,clk,tries,stage,sid in re.findall(
            r'^(\w+) clock=(\w+) tests=(\d+) step=(\d+) id=([0-9a-f]+) status=0 cleanup=0$',
            data,re.M):
        check(slot not in rows,'duplicate camera')
        rows[slot]=[clk,int(tries),int(stage),int(sid,16)]
    check(len(rows)==4,'missing or failed sensor read')
    return rows


def proof(directory):
    before=read(directory/'startup.state')
    result=[]
    for i,(slot,model,expected) in enumerate(probes):
        data=read(directory/(slot+'.result'))
        for j,(name,_,sid) in enumerate(probes):
            check(before[name][1:]==[0,0,0],'pre-existing probe')
            values=[1,9,sid] if i>=j else [0,0,0]
            check(data[name]==[before[name][0],*values],'sequence, clock or ID mismatch')
        result.append(dict(slot=slot,model=model,chip_id=f'{expected:04x}',
                           read_count=1,clock_restored=True,rail_cleanup=0))
    check(read(directory/'post.state')==data,'post capture mismatch')
    start=(directory/'initial/state').read_text()
    log=(directory/'initial/log').read_text()
    check('static info: 0 devices' in start and 'pSeninfDrv->init() fail' in log,
          'unexpected camera provider state')
    return dict(sensors=result,parent_kHz=2496000,vcamio_uV=1800000,
                power_off_verified=True,android_devices=0,provider_failure='seninf init',
                streaming_tested=False,images_saved=False)


if __name__=='__main__':
    parser=argparse.ArgumentParser(description=__doc__)
    parser.add_argument('directory',type=Path)
    print(json.dumps(proof(parser.parse_args().directory),indent=2))
