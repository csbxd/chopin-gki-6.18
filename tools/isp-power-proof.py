"""Summarize the K10A RAW domain trial and verify concurrent display progress."""
import argparse
import json
from pathlib import Path
import re


def check(state, why):
    if not state:
        raise ValueError(why)


def one(section, start):
    row, = [x for x in section.splitlines() if x.startswith(start)]
    return dict(pair.split('=', 1) for pair in row.split())


def analyze(data):
    parts = re.split(r'^\[(\w+)\] ', data, flags=re.M)
    routed = 'ready' in parts[1::2]
    names = ['started', 'before'] + (['ready'] if routed else []) + ['complete', 'after', 'end']
    check(parts[1::2] == names, 'incomplete sample')
    samples = {}
    for name, section in zip(parts[1::2], parts[2::2]):
        display = one(section, 'available=')
        fences = one(section,'owner=')
        rate = one(section,'target_hz=')
        memory = one(section,'inspected=')
        check(display['stopped']==display['bad']==display['failures']=='0', 'lost display')
        check(fences['owner']=='1' and fences['cancelled']=='0', 'lost timeline')
        check(rate['active_hz']=='120','wrong panel timing')
        check(memory['verified']=='1' and memory['refs']==memory['live']=='0','memory reference')
        check(one(section,'power=')['power']=='0','CAM still active')
        check(one(section,'active=')['stopping']=='0','host leaving')
        trace = one(section,'progress=')
        if routed:
            ports = one(section, 'routes=')
            done = name in ('complete', 'after', 'end')
            check(ports['refs'] == ports['error'] == '0', 'unfinished RAW route')
            check([int(ports[k]) for k in ('routes', 'ports', 'stage')] ==
                  ([1, 41, 30] if done else [0, 0, 0]), 'wrong route count or stage')
            counters = one(section,'bus=')
            check([int(counters[k]) for k in ('tests','maps','pages')] ==
                  ([3, 3, 12] if done else [1, 1, 4]), 'incomplete buffer map')
            if name == 'ready':
                check(trace['checked'] == '1' and trace['mask'] == '7' and
                      trace['cycles'] == '2', 'power sequence not proven')
        samples[name] = dict(uptime_s=float(section.split()[0]),
                             completed=int(fences['completed']),irq=int(one(section,'irq=')['irq']),
                             band_timeouts=int(one(section,'bands=')['band_timeouts']),
                             cycles=int(trace['cycles']),remaining=int(trace['islands']),
                             result=int(trace['result']),blocked_hex=trace['blocked'])
    for a,b in [('started','before'),('complete','after'),('after','end')]:
        check(all(samples[b][k]>samples[a][k] for k in ('completed','irq','uptime_s')),
              'no display progress at '+b)
    last = parts[-1]
    raw = one(last,'progress=')
    check(raw['checked']=='1' and raw['cycles']=='2' and raw['mask']=='7','missing RAW path')
    check(raw['result']==raw['islands']==raw['progress']=='0' and raw['blocked']=='3f',
          'power or isolation mismatch')
    for i in range(3):
        engine = one(last,f'raw={i} ')
        check(engine['spm']==engine['initial']=='1112' and engine['dma']=='0,0','RAW activity')
        check(not (int(engine['mode'],16)&1 or int(engine['vf'],16)&1),'streaming active')
    report = dict(samples=samples, clocks_released=True, raw_engines=3, frames_captured=0,
                  panel_hz=120, completed_after=samples['end']['completed']-samples['complete']['completed'])
    if routed:
        report.update(verified_ports=41, route_probes=3, mapped_pages=12,
                      display_observation=one(last,'display_checked='))
    return report


if __name__ == '__main__':
    parser=argparse.ArgumentParser(description=__doc__)
    parser.add_argument('capture',type=Path)
    print(json.dumps(analyze(parser.parse_args().capture.read_text()),indent=2))
