"""Validate a private merged test DTB and reject a mismatched camera subgraph."""
import argparse
from pathlib import Path
import subprocess
import sys

sys.path.insert(0,str(Path(__file__).resolve().parents[1]/'tools'))
from camera_board import verify_camera, verify_memory

parser=argparse.ArgumentParser(description=__doc__)
parser.add_argument('live',type=Path)
parser.add_argument('merged',type=Path)
parser.add_argument('--memory', action='store_true')
args=parser.parse_args()
overrides={}
cache={}


def check(ok,msg):
    if not ok:
        raise ValueError(msg)


def read(tree,node,prop,fmt='s'):
    key=(tree,node,prop,fmt)
    if key not in cache:
        cache[key]=subprocess.check_output(['fdtget','-t',fmt,tree,node,prop],text=True).strip()
    return overrides.get(key,cache[key])


def verify():
    verify_camera(args.merged,args.live,read,check)
    if args.memory:
        verify_memory(args.merged,args.live,read,check)

verify()
for (t,node,prop,fmt),value in cache.copy().items():
    overrides[t,node,prop,fmt]='unmatched' if fmt=='s' else '999999'
    try:
        verify()
    except ValueError:
        pass
    else:
        raise AssertionError('accepted mismatch '+node+' '+prop)
    finally:
        overrides.clear()
print('Verified live and merged camera configuration and',len(cache),'negative cases')
