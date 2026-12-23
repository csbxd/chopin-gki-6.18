"""Reduce Android local media measurements to codec and frame counters."""
import json
import re
import sys
from pathlib import Path

root = Path(sys.argv[1])
pre, post = [(root/name).read_text().splitlines() for name in ('pre', 'post')]
if (len(pre) != 5 or len(post) != 7 or pre[1:] != post[1:5] or
        not all(re.fullmatch(r'[1-9]\d*', pid) for pid in pre[1:]) or
        not all(row[0].startswith('active=1 stopping=0 ') for row in [pre, post]) or
        post[-2:] != ['0', 'Enforcing']):
    raise SystemExit('unstable services or inactive host')
report = (root/'result').read_text()
values = dict(re.findall(r'^INSTRUMENTATION_RESULT: (\w+)=(.+)$', report, re.M))
if values.get('mode') != 'default' or 'INSTRUMENTATION_CODE: -1' not in report:
    raise SystemExit('expected a successful default-codec run')
tracks = {}
for key in ('avc', 'vp9', 'aac', 'hevc', 'av1', 'hd60'):
    data = {k[len(key)+1:]: v for k,v in values.items() if k.startswith(key+'_')}
    if not data:
        continue
    if (not re.fullmatch(r'[a-zA-Z0-9_.-]+',data['codec']) or data['complete'] != 'true' or
            data['hardware'] not in ('false','true')):
        raise SystemExit('unverified codec track')
    row = dict(codec=data['codec'], hardware=data['hardware']=='true', buffers=int(data['buffers']),
               elapsed_ms=int(data['elapsedMs']))
    if key == 'aac':
        row['pcm_bytes'] = int(data['bytes'])
        if row['pcm_bytes'] < 360000:
            raise SystemExit('short AAC')
    else:
        loops=int(data.get('loops','1'))
        expected=(720 if key=='hd60' else 60)*loops
        if not 1<=loops<=30 or data['changed']!='true' or row['buffers']!=expected or int(data['rendered'])*6<expected*5:
            raise SystemExit('incomplete video track')
        row.update(rendered_callbacks=int(data['rendered']), late_over_50ms=int(data['late']),
                   pattern_changed=True)
    tracks[key] = row
if not tracks:
    raise SystemExit('no tracks')
print(json.dumps(dict(selection='default', stable_services=True, video_source_fps=60 if 'hd60' in tracks else 30,
                      selinux='Enforcing', tracks=tracks), indent=2))
