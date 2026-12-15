"""Compare paired MTK scalar queries and visible planes on empty test buffers."""
import argparse
import json
from pathlib import Path


def check(condition, reason):
    if not condition:
        raise ValueError(reason)


def load(path):
    records = {}
    for line in path.read_text().splitlines():
        if not line.startswith('width='):
            continue
        fields = dict(item.split('=', 1) for item in line.split())
        size = int(fields['width']), int(fields['height'])
        fmt, usage = int(fields['format'],16), int(fields['usage'],16)
        if not usage & 0x60000:
            continue
        key = (*size, fmt, usage)
        check(key not in records and fields['result']=='0',f'failed allocation {key}')
        planes = [tuple(map(int,fields[f'p{i}'].split(',')))
                  for i in range(int(fields.get('planes',0)))]
        result = dict(width=size[0],height=size[1],requested=fmt,usage=usage,
                      stride=int(fields['stride']),data_slot=int(fields['data_slot']),
                      planes=planes,
                      queries={str(i):int(fields['q'+str(i)],16)
                               for i in [10,11,12,13,14,15,16,17,18,19,20,52]})
        check(result['data_slot']==1 and result['queries']['16']==fmt, f'bad format or fd {key}')
        check(int(fields['bytes1'])>=result['queries']['14'],f'insufficient allocation {key}')
        if fmt in (35,0x32315659):
            check(len(planes)==3,f'no planes for {key}')
        records[key]=result
    check(len(records)==8,'expected eight camera allocations')
    return records


if __name__=='__main__':
    parser=argparse.ArgumentParser(description=__doc__)
    parser.add_argument('reference',type=Path)
    parser.add_argument('candidate',type=Path)
    args=parser.parse_args()
    ref, cur=load(args.reference),load(args.candidate)
    check(ref.keys()==cur.keys(),'allocation sets do not match')
    for key in ref:
        check(ref[key]==cur[key],f'camera field mismatch for {key}')
    print(json.dumps(dict(allocations=list(cur.values()), matched=len(cur),
                          frames_captured=0, extra_queries_per_buffer=12),indent=2))
