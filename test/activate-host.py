"""Simulate a single USB enumeration loss during the supervised admission path."""
from contextlib import redirect_stdout
import io
import os
from pathlib import Path
import runpy
import subprocess
from types import SimpleNamespace
from unittest.mock import patch

api=runpy.run_path(str(Path(__file__).resolve().parents[1]/'tools/activate-host.py'))
boot='12345678-1234-4000-8000-123456789abc'
args=SimpleNamespace(activate=True,observed=False)


def run(mode):
    calls=[]

    def shell(cmd):
        if cmd.startswith('cat '):
            calls.append('identity')
            if mode=='reset' and 'validated' in calls:
                return '0000'+boot[4:]
            return boot
        assert cmd=='echo activate >/sys/firmware/chopin_session'
        calls.append('write')
        if mode=='write':
            raise subprocess.CalledProcessError(255,'adb')

    def validate(_):
        calls.append('validated')
        if mode=='check':
            raise SystemExit('failed check')
        if mode=='access':
            raise subprocess.CalledProcessError(1,'adb',stderr='Permission denied')
        if mode=='lost' or mode in ('temporary','offline','reset') and calls.count('validated')==1:
            raise subprocess.CalledProcessError(1 if mode=='offline' else 255,'adb',
                                                stderr="adb: device 'test' not found")

    def reconnect(cmd, check, timeout):
        assert check and timeout==8 and cmd==['adb','-s','test','wait-for-device']
        calls.append('reconnect')

    def sample(expect):
        assert expect==1
        calls.append('sample')
        if mode=='sample':
            raise subprocess.CalledProcessError(255,'adb')

    with patch.dict(os.environ,ANDROID_SERIAL='test'), patch.object(subprocess,'run',reconnect), \
         patch.dict(api['admit'].__globals__,shell=shell,validate_boot=validate,sample=sample):
        try:
            with redirect_stdout(io.StringIO()):
                api['admit'](args)
        except (SystemExit,subprocess.CalledProcessError):
            assert mode not in ('normal','temporary','offline')
        else:
            assert mode in ('normal','temporary','offline')
    assert calls.count('write')==int(mode in ('normal','temporary','offline','write','sample'))
    assert calls.count('reconnect')==dict(temporary=1,offline=1,reset=1,lost=2).get(mode,0)
    assert calls.count('validated')==dict(temporary=2,offline=2,lost=3).get(mode,1)


for scenario in ('normal','temporary','offline','reset','check','access','lost','write','sample'):
    run(scenario)
print('9 simulated admission paths, including ADB reconnect and single-write checks, passed')
