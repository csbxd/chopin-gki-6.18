"""Only export display metrics. Raw frames and application output stay private."""
from argparse import ArgumentParser
from pathlib import Path
import json
import re
from PIL import Image
import numpy as np

def require(ok, reason):
    if not ok:
        raise ValueError(reason)

def measure(directory):
    def read(name):
        return (directory/name).read_text()
    stats=read('scroll')
    def value(expr):
        return int(re.search(expr,stats)[1])
    def count(data):
        row=next(line for line in data if 'panfrost-job' in line)
        return sum(map(int,row.split()[1:9]))
    before,after=[read(n).splitlines() for n in ['before','after']]
    require('com.android.settings' in stats and 'Mali-G77' in read('after') and
            after[1] in before and after[2] in before,'wrong app, renderer or service restart')
    delta=count(after)-count(before)
    require(delta>0,'no GPU progress')
    return dict(frames=value(r'Total frames rendered: (\d+)'),jank=value(r'Janky frames: (\d+)'),
                median_ms=value(r'50th percentile: (\d+)ms'),p90_ms=value(r'90th percentile: (\d+)ms'),
                p95_ms=value(r'95th percentile: (\d+)ms'),gpu_irqs=delta,same_compositor_and_framework=True)


def compare(directory):
    foreground=(directory/'focus').read_text()
    require('mCurrentFocus=' in foreground and 'com.android.settings' in foreground,
            'use a private test page with no sensitive content')
    # Compare Android RGBA to the 4352-byte rows actually used by the panel.
    rgb=np.asarray(Image.open(directory/'steady.png').convert('RGB'))
    bgra=np.fromfile(directory/'panel.bin',dtype=np.uint8).reshape(2400,1088,4)
    ok=(rgb==bgra[:,:1080,2::-1]).all(axis=2)
    require(ok.shape==(2400,1080) and float(ok.mean())>0.99,'scanout mismatch')
    return dict(width=1080,height=2400,pitch_bytes=4352,compared_pixels=int(ok.size),
                matching_pixels=int(ok.sum()),interior_rows=[180,2290],
                interior_equal=bool(ok[180:2290].all()))


if __name__=='__main__':
    parser=ArgumentParser()
    parser.add_argument('folder',type=Path)
    parser.add_argument('--panel',action='store_true')
    opts=parser.parse_args()
    result={'settings':measure(opts.folder)}
    if opts.panel:
        result['framebuffer']=compare(opts.folder)
    print(json.dumps(result,indent=2))
