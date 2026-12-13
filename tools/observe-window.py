"""Wait for the real Android trial uptime. A USB disconnect is not an end time."""
import os
import re
import subprocess as sp
import sys
import time

SAMPLE = """getprop ro.boot.slot_suffix
uname -r
getprop init.svc.watchdogd
getprop sys.boot_completed
cat /proc/uptime
cat /sys/power/wake_lock | tr ' ' '\\n' | grep -Fx chopin-lab
"""


def parse(text):
    rows = text.splitlines()
    if rows and rows[0] == '_b':
        raise RuntimeError('control slot is already running')
    if len(rows) < 5 or not re.fullmatch(r'\d+\.\d+ \d+\.\d+', rows[4]):
        return None
    if (rows[0] != '_a' or not rows[1].startswith('6.18.67-android17-6-')
            or rows[2:4] != ['running', '1'] or 'chopin-lab' not in rows[5:]):
        raise RuntimeError('trial supervision not confirmed')
    return float(rows[4].split()[0])


def monitor(serial, end):
    start = last = time.monotonic()
    previous = 0
    while time.monotonic() - start < end + 30:
        try:
            p = sp.run(['adb', '-s', serial, 'shell', '-T', SAMPLE],
                       capture_output=True, text=True, timeout=4)
            reading = parse(p.stdout) if p.returncode == 0 else None
        except sp.TimeoutExpired:
            reading = None
        if reading is None:
            if time.monotonic() - last > 22:
                raise RuntimeError('USB absent beyond the reconnect window')
            time.sleep(.35)
            continue
        if reading < previous:
            raise RuntimeError('trial uptime decreased')
        previous = reading
        last = time.monotonic()
        print(p.stdout, end='', flush=True)
        if reading >= end:
            return
        time.sleep(2)
    raise RuntimeError('no valid end sample')


if __name__ == '__main__':
    if sys.argv[1:] not in (['120'], ['360']):
        raise SystemExit('usage: observe-window.py 120|360')
    monitor(os.environ['ANDROID_SERIAL'], int(sys.argv[1]))
