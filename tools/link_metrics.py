"""Decode only the selected MT6885 MMSYS link signals sampled by bootfb.c."""
from collections import Counter
import re
from statistics import median

# Keys are bank * 32 + bit in Xiaomi mtk_drm_ddp.c ddp_signal_*_mt6885.
LINKS = {
    96: 'rdma0_in', 104: 'rdma1_in', 91: 'rdma0_out', 99: 'rdma1_out',
    12: 'ccorr0_in', 14: 'ccorr1_in', 2: 'aal0_out', 4: 'aal1_out',
    15: 'dither0_out', 20: 'dither1_out', 19: 'pq0_in', 23: 'pq1_in',
    87: 'merge0_left', 89: 'merge0_right', 45: 'merge0_out',
    88: 'pq0_to_mux', 90: 'pq1_to_mux', 113: 'dsc0_mux',
    30: 'dsc_in0', 118: 'dsc_in1', 25: 'dsc_out', 27: 'dsi0_mux_in',
    156: 'dsi0_mux_out', 173: 'dsi0_in',
}
FIELDS = ('control','irq','width','height','slice_width','slice_height','chunk',
          'mode','shadow','mutex_enable','mutex_sof','mutex_mod','mutex_mod2')
HEADER = re.compile(r'link dsc=(\w+) irq=(\w+) wh=(\w+)/(\w+) slice=(\w+)/(\w+) '
                    r'chunk=(\w+) mode=(\w+) shadow=(\w+) mutex=(\w+)/(\w+)/(\w+)/(\w+) (.*)')


def decode(text):
    rows = [s for s in text.splitlines() if s.startswith('link ')]
    if not rows:
        return None
    match = HEADER.fullmatch(rows[0])
    if not match or len(rows) != 1:
        raise ValueError('incomplete display link snapshot')
    config = dict(zip(FIELDS, (int(x,16) for x in match.groups()[:-1])))
    counts = {}
    for word in match.groups()[-1].split():
        key, values = word.split('=')
        key = LINKS[int(key)]
        v, r, b = map(int, values.split(','))
        if key in counts or not (0 <= b <= min(v,r) <= max(v,r) <= 100 and v+r-b <= 100):
            raise ValueError('invalid link counts')
        counts[key] = [v,r,b]
    if set(counts) != set(LINKS.values()) or config['irq'] > 15:
        raise ValueError('unexpected link record')
    return config, counts


def summarize(series):
    states = {}
    samples = []
    for block in series:
        point = decode(block)
        if not point:
            continue
        config, counts = point
        irq = config.pop('irq')
        if not states:
            states = config
        if config != states:
            raise ValueError('display configuration changed during observation')
        samples.append((float(block.split()[0]),irq,counts))
    if not samples:
        return {}
    return dict(registers=states, triplet=['valid','ready','both'],
                samples=[dict(up_s=t, dsc_irq=irq, counts=c) for t,irq,c in samples])


def compare(report):
    by_time = {s['uptime_s']:s for s in report.get('boot_bus_trace',[])}
    out = {}
    for group in ('sweeping', 'stalled'):
        chosen = []
        flags = Counter()
        for snap in report.get('links',{}).get('samples',[]):
            bus = by_time.get(snap['up_s'])
            if not bus:
                continue
            sweeping = bus['sweeping'] and not bus['dsi_buffer_underrun']
            stalled = (max(bus['maximum_lines']) <= 128 and bus['dsi_buffer_underrun']
                       and bus['dsi_input_unfinished'] and not bus['sweeping'])
            if (sweeping if group == 'sweeping' else stalled):
                chosen.append(snap['counts'])
                flags[snap['dsc_irq']] += 1
        if chosen:
            values = {name:[median(row[name][i] for row in chosen) for i in range(3)]
                      for name in LINKS.values()}
            out[group] = dict(windows=len(chosen), irq_histogram=dict(flags), medians=values)
    return out
