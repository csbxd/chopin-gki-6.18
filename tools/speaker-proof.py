"""Compare an ordinary app's position with ALSA, AudioFlinger and AFE activity."""
import json
from pathlib import Path
import re
import sys


def check(condition, message):
    if not condition:
        raise SystemExit(message)


def inspect(folder):
    def text(file):
        return (folder/file).read_text()

    def sample(file):
        lines = text(file).splitlines()
        check(any(l.startswith('active=1 stopping=0 ') for l in lines), 'guard')
        irq, = (l for l in lines if l.endswith('asys-isr'))
        counts = list(map(int, irq.split()[1:9]))
        pids = [int(l) for l in lines if l.isdecimal() and int(l)>1]
        check(len(counts)==8 and len(pids)==2, 'missing AFE or audio processes')
        return sum(counts), pids

    before, first = sample('pre')
    after, last = sample('post')
    check(after>before and first==last and 'Enforcing' in text('post').splitlines(),
          'stalled audio, restarted process or wrong SELinux mode')
    result = text('app')
    check(result.rstrip().endswith('INSTRUMENTATION_CODE: -1'), 'app failed')
    values = dict(re.findall(r'^INSTRUMENTATION_RESULT: (\w+)=(.+)$', result, re.M))
    check(values['route']=='built-in speaker' and values['applicationUid']=='true'
          and int(values['headFrames'])==48000 and int(values['stampDelta'])>=24000
          and int(values['timestamps'])>=2, 'app route or playback position')
    logs = text('proof')
    for line in ('DL1 start 48000 Hz 4 bytes/frame', 'DL1 stopped after '):
        check('ChopinPCM: '+line in logs, 'missing '+line)
    dump = text('flinger')
    check('AUDIO_DEVICE_OUT_SPEAKER' in dump and 'AUDIO_OUTPUT_FLAG_PRIMARY' in dump
          and 'numTracks=1 writeErrors=0 underruns=0 overruns=0' in dump,
          'check AudioFlinger output')
    frames = int(re.search(r'Chopin I2S3 48000 Hz 4 bytes/frame, active=0 total=(\d+)', dump)[1])
    check(frames>=48000, 'insufficient output')
    return dict(application_uid=True, output=values['route'], rate_hz=48000,
                app_frames=int(values['headFrames']), elapsed_ms=int(values['elapsedMs']),
                advancing_timestamps=int(values['timestamps']),
                timestamp_delta_frames=int(values['stampDelta']), afe_irq_delta=after-before,
                services_unchanged=True, mixer_errors=0, mixer_underruns=0,
                hal_frames_including_standby_delay=frames, returned_to_standby=True,
                acoustic_confirmation=False, microphone_tested=False)


if __name__ == '__main__':
    print(json.dumps(inspect(Path(sys.argv[1])), indent=2))
