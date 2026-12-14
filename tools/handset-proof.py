"""Summarize real I/O without publishing identifiers, logs, samples or NCI bytes."""
import json
from pathlib import Path
import re
import sys


def check(ok, label):
    if not ok:
        raise ValueError(label)


def fields(data, prefix):
    return [dict((k, int(v)) for k,v in re.findall(r'(\w+)=(\d+)', line))
            for line in data.splitlines() if line.startswith(prefix)]


def interrupts(data, tag):
    row, = [line for line in data.splitlines() if line.endswith(tag)]
    return sum(map(int,row.split()[1:9]))


def nfc(data):
    row, = fields(data, 'rx=')
    check('Nfc is enabled' in data and 'running' in data and row['open']==1, 'NFC inactive')
    check(min(row['tx'], row['rx'])>0 and row['timeouts']==0, 'NFC traffic or timeout')
    check(row['rx_nack']+row['tx_nack']==row['errors'], 'other NFC errors')
    check(row['groups']==row['resumed'], 'unresolved NFC transfer sequence')
    row.update(eint=interrupts(data,'chopin-st21'), dma_irq=interrupts(data,'11d03000.i2c7'))
    check(row['eint']>0 and row['dma_irq']>0, 'no NFC interrupt')
    row.update(enabled=True, external_tag_tested=False, payment_tested=False)
    return row


def haptics(path):
    result = {}
    check('DRIVER=chopin-aw8697' in (path/'pre').read_text(), 'wrong haptic driver')
    for name in ('short','click'):
        data = (path/name).read_text()
        a, b = fields(data,'starts=')
        check(b['idle']==1 and b['faults']==0 and 'running' in data.splitlines(), 'AW8697 state')
        check(b['starts']==a['starts']+1 and b['stops']==a['stops']+1, 'effect did not run')
        check('/dev/input/event' in data and 'finished' in data, 'no framework activity')
        result[name] = dict(started=True, stopped=True, idle=True,
                            faults=b['faults'], hardware_done_delta=b['done']-a['done'])
    return dict(chip_id='0x97', firmware_readback_bytes=3618, effects=result, tactile_confirmation=False)


def audio(folder):
    def read(name):
        return (folder/name).read_text()
    data = read('app')
    values = dict(re.findall(r'^INSTRUMENTATION_RESULT: (\w+)=(.+)$', data, re.M))
    check(values['ordinaryApp']=='true' and data.rstrip().endswith('INSTRUMENTATION_CODE: -1'),
          'app test failed')
    keys = ('capturedFrames','elapsedMs','clipped','nonzero','rmsDbfs','settledDbfs',
            'streamGainDb','testPeakDbfs','leftAboveQuietDb','rightAboveQuietDb',
            'leftAboveOtherWindowDb','rightAboveOtherWindowDb')
    result = {k:int(values[k]) for k in keys}
    check(result['capturedFrames']==76800 and result['clipped']<80 and
          result['nonzero']>24000 and 1400 < result['elapsedMs'] < 3500, 'invalid samples')
    check(min(result[k] for k in keys[-4:])>=8 and result['testPeakDbfs']<=-34,'tone contrasts')
    pre, post = read('pre'), read('post')
    def pids(text):
        return [int(line) for line in text.splitlines() if line.isdecimal() and int(line)>1]
    check(len(pids(pre))==2 and pids(pre)==pids(post) and 'Enforcing' in post.splitlines(),
          'audio service restart or SELinux')
    result['afe_irq_delta']=interrupts(post,'asys-isr') - interrupts(pre,'asys-isr')
    check(result['afe_irq_delta']>0,'no AFE traffic')
    logs = read('proof')
    for token in ('UL1 start 48000 Hz mono','DL1 start 48000 Hz','UL1 standby after','DL1 stopped after'):
        check(token in logs,'missing '+token)
    flinger = read('flinger')
    check('numTracks=1 writeErrors=0 underruns=0 overruns=0' in flinger,'output errors')
    check('Chopin UL1 48000 Hz mono active=0' in flinger, 'capture still active')
    result.update(input='built-in mic', output='built-in speaker', test_hz=[900,1350],
                  ordinary_app=True, recording_saved=False, subjective_quality_tested=False)
    return result


if __name__=='__main__':
    status,motor,mic = map(Path,sys.argv[1:])
    print(json.dumps(dict(st21=nfc(status.read_text()), motor=haptics(motor),
                          acoustic=audio(mic)), indent=2))
