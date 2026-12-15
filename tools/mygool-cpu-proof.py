"""Compare a matched CPU experiment with the locally retained 142 measurements."""
from pathlib import Path
import argparse
import hashlib
import json
import re
import runpy
import statistics


def check(value,message):
    if not value:
        raise ValueError(message)


def medians(path):
    rows = {}
    for line in path.read_text().splitlines():
        match = re.fullmatch(r'cpu=([047]) round=([0123]) cycles_per_us=([\d.]+) '
                             r'adds_per_us=([\d.]+) copy_MB_s=([\d.]+)',line)
        check(match,'unexpected counter format')
        cpu,trial,*values = match.groups()
        check((cpu,trial) not in rows,'duplicated counter result')
        rows[cpu,trial] = list(map(float,values))
    check(len(rows)==12,'incomplete CPU test')
    result = {}
    for cpu in '047':
        columns = zip(*(rows[cpu,trial] for trial in '123'))
        values = list(map(statistics.median,columns))
        check(min(values)>0 and .95 < values[0]/values[1] < 1.05,'bad cycle count')
        result['cpu'+cpu] = dict(zip(['cycles_per_us','adds_per_us','copy_MB_s'],values))
    return result


def experiment(root,name):
    tools = Path(__file__).resolve().parent
    compare = runpy.run_path(str(tools/'mygool-proof.py'))['reduce']
    base = json.loads((tools.parent/'results/142-mygool.json').read_text())
    binary = hashlib.sha256((root/'render-cpu').read_bytes()).hexdigest()
    check(binary==base['counter_binary'],'changed CPU test binary')
    check(medians(root/'A.cpu')==base['warmed_medians']['gki'],'changed baseline')
    trial = root/(name+'-fixed')
    control = root/(name+'-fixed-control')
    reference = (root/'A-fixed/start.layout').read_bytes()
    for directory in (root/'A-fixed',root/'B-fixed',trial,control):
        for stage in ('start','finish'):
            check((directory/(stage+'.layout')).read_bytes()==reference,'different layout')
        check(not (directory/'cpu').exists(),'unexpected RenderThread pin')
    results = dict(baseline='142-mygool.json',counter_binary=binary,
                   same_fixed_page_and_layout=True,warmed_medians=medians(root/(name+'.cpu')))
    for directory,label in [(trial,'trace'),(control,'control')]:
        capture = compare(directory,(root/'tp').resolve())
        check(capture['slot']=='_a' and capture['view']=='local','wrong device state')
        check(capture['start_view_count']==62 and capture['start_image_views']==0,'wrong view')
        check(('trace' in capture)==(label=='trace'),'trace configuration changed')
        check('frequency' in capture,'missing CPUFreq measurements')
        results[label] = capture
    return results


if __name__=='__main__':
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('directory',type=Path)
    parser.add_argument('sample')
    args = parser.parse_args()
    print(json.dumps(experiment(args.directory,args.sample),indent=2))
