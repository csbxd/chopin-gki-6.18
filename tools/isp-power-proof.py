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


def analyze(data, both=False, images=False):
    parts = re.split(r'^\[(\w+)\] ', data, flags=re.M)
    routed = 'ready' in parts[1::2]
    names = ['started', 'before'] + (['ready'] if routed else []) + ['complete', 'after', 'end']
    check(parts[1::2] == names, 'incomplete sample')
    check(routed or not both or images, 'missing dual controller test')
    check(not images or not routed, 'unexpected RAW setup inside image test')
    both = both or images
    count, stage, probes = (64, 50, 5) if both else (41, 30, 3)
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
        if routed or images:
            ports = one(section, 'routes=')
            done = name in ('complete', 'after', 'end')
            check(ports['refs'] == ports['error'] == '0', 'unfinished RAW route')
            check([int(ports[k]) for k in ('routes', 'ports', 'stage')] ==
                  ([1, count, stage] if done or images else [0, 0, 0]), 'wrong route count or stage')
            counters = one(section,'bus=')
            current = 9 if images and done else probes if done or images else 1
            check([int(counters[k]) for k in ('tests','maps','pages')] ==
                  [current, current, 4*current], 'incomplete buffer map')
            if images:
                im = one(section,'dip_verified=')
                check([int(im[k]) for k in ('dip_verified','stage','result','cycles','active','ports',
                                             'refs','owned')] ==
                      ([1,0,0,2,0,30,0,0] if done else [0]*8), 'DIP resources or status')
                check(im['start']=='0,0' and im['isolate']==('300,c000' if done else '0,0'),
                      'DIP start or isolation')
                bus=one(section,'img1=')
                check(bus['img1']==bus['img2']=='1112' and bus['mux']=='1,1','image clock or power')
            if both:
                for i in range(2):
                    pipe = one(section, f'pipe={i} ')
                    check(pipe['matched'] == pipe['enabled'] == '1' and
                          pipe['larb'] == pipe['err'] == pipe['ovlerr'] == '0', 'scanout changed')
                if done or images:
                    observation = one(section, 'display_checked=')
                    check(observation == dict(display_checked='1', gates='0', bus='0', irq='3fff',
                                              table='1', shared='1', direct='1'),
                          'unverified M4U0 state')
                    check(one(section,'probes=') == dict(probes='7' if images and done else '5',
                                                       probe_result='0', geometry='15',
                                                       pm='0'), 'incomplete endpoint checks')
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
    if routed or images:
        report.update(verified_ports=count, route_probes=probes, mapped_pages=4*probes,
                      display_observation=one(last,'display_checked='))
        if images:
            report.update(verified_ports=94, route_probes=7, mapped_pages=36,
                          buffer_checks=9, image_cycles=2, image_ports=30,
                          image_clock_hex=one(last, 'dip_verified=')['clock'])
        if both:
            report['display_direct_paths']=2
            report['new_band_timeouts']=samples['end']['band_timeouts']-samples['started']['band_timeouts']
    return report


if __name__ == '__main__':
    parser=argparse.ArgumentParser(description=__doc__)
    parser.add_argument('capture',type=Path)
    parser.add_argument('--both', action='store_true', help='require both MMUs and all 64 camera ports')
    parser.add_argument('--images', action='store_true', help='verify both additional DIP memory paths')
    args=parser.parse_args()
    print(json.dumps(analyze(args.capture.read_text(), args.both, args.images),indent=2))
