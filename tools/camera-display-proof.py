"""Check the K10A scanout timeline before, during and after CAM isolation."""
from pathlib import Path
import argparse
import json
import re


def check(ok, message):
    if not ok:
        raise ValueError(message)


def parse_stage(data, prefix):
    lines = [s for s in data.splitlines() if s.startswith(prefix)]
    check(len(lines) == 1, f"missing or repeated {prefix}")
    return dict(pair.split('=', 1) for pair in lines[0].split())


def analyze(data):
    stages = re.split(r'^\[(\w+)\] ', data, flags=re.M)
    names = ['motion', 'before', 'cycle', 'during', 'probe', 'after', 'end']
    check(stages[1::2] == names, 'incomplete probe')
    result = {}
    for name, part in zip(names, stages[2::2]):
        state = parse_stage(part, 'available=')
        check(state['available'] == '1' and state['stopped'] == '0', 'display stopped')
        check(state['bad'] == state['failures'] == '0', 'display handoff failed')
        rate = parse_stage(part, 'target_hz=')
        check(rate['active_hz'] == '120', 'unexpected panel rate')
        check(parse_stage(part, 'safe=')['dsi_errors'] == '0', 'DSI failure')
        bands = parse_stage(part, 'bands=')
        # This counter starts at boot. Keep its original value and test the
        # *increment* across the recorded workload separately.
        irq = parse_stage(part, 'irq=')
        queue = parse_stage(part, 'owner=')
        check(queue['owner'] == '1' and queue['cancelled'] == '0', 'lost compositor')
        power = parse_stage(part, 'power=')
        check(power['status'] == '0', 'CAM power fault')
        check(parse_stage(part, 'parent_khz=')['fault'] == '0', 'sensor fault')
        check(parse_stage(part, 'active=')['stopping'] == '0', 'inactive session')
        result[name] = dict(uptime_s=float(part.split()[0]), irq=int(irq['irq']),
                            completed=int(queue['completed']), missed=int(bands['missed']),
                            band_timeouts=int(bands['band_timeouts']),
                            cycles=int(power['cycles']), cam_on=bool(int(power['power'])),
                            mm_request_hex=parse_stage(part, 'interconnect=')['interconnect'].split(',')[2])
    for first, second in zip(names, names[1:]):
        before, after = result[first], result[second]
        check(after['uptime_s'] > before['uptime_s'], 'non-monotone uptime')
        check(after['irq'] > before['irq'], f'no frame interrupts after {first}')
        check(after['completed'] > before['completed'], f'no new frames after {first}')
        check(after['band_timeouts'] == before['band_timeouts'], f'new copy timeout after {first}')
    last = stages[-1]
    power = parse_stage(last, 'power=')
    rx = parse_stage(last, 'armed=')
    check(power['power'] == '0' and power['stage'] == '0' and power['checked'] == '1',
          'CAM remained powered or untested')
    check(rx['armed'] == '0' and rx['active'] == '0,0', 'receiver still armed')
    check(result['end']['cycles'] > result['cycle']['cycles'], 'no actual HAL power cycle')
    check(result['end']['mm_request_hex'] == '3f', 'missing original failure signature')
    check(parse_stage(last, 'parent_khz=')['vio_on'] == '0', 'sensor still powered')
    return dict(stages=result, completed_delta=result['end']['completed']-result['motion']['completed'],
                completed_after_stop=result['end']['completed']-result['after']['completed'],
                panel_hz=120, display_stopped=False, dsi_errors=0, cam_released=True,
                no_band_timeouts_since_boot=result['end']['band_timeouts'] == 0,
                new_band_timeouts=result['end']['band_timeouts']-result['motion']['band_timeouts'],
                camera_devices=int(re.search(r'Number of camera devices: (\d+)', data)[1]),
                camera_devices_normal=int(re.search(r'Number of normal camera devices: (\d+)', data)[1]),
                camera_streaming_tested=False)


if __name__ == '__main__':
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('capture', type=Path)
    print(json.dumps(analyze(parser.parse_args().capture.read_text()), indent=2))
