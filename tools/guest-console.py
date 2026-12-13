#!/usr/bin/env python3
"""Run one command on the lab VM's serial console, with a bounded wait."""
import os
import re
import secrets
import select
import subprocess
import sys
import time

if len(sys.argv) != 2:
    sys.exit("usage: guest-console.py COMMAND")
if len(sys.argv[1].encode()) > 1800 or '\n' in sys.argv[1] or '\r' in sys.argv[1]:
    sys.exit('Serial command exceeds one bounded line. Send a checked file in pieces.')
adb = ['adb', '-s', os.environ['ANDROID_SERIAL']]
if subprocess.check_output(adb + ['shell', 'getprop', 'ro.product.device'],
                           text=True, timeout=5).strip() != 'chopin':
    sys.exit('wrong device')
cli = '/data/data/cn.classfun.droidvm/bin/droidvm'
proc = subprocess.Popen(adb + ['shell','-tt',cli,'console','Alpine-KVM','serial1'],
                        stdin=subprocess.PIPE, stdout=subprocess.PIPE, stderr=subprocess.STDOUT)
token = secrets.token_hex(8)
start, end = 'begin'+token, 'end'+token
# Markers are not present literally in the echoed command.
line = (r"printf '\nbegin%s\n' "+token+'; ( '+sys.argv[1]+' ); status=$?; '+
        r"printf '\nend%s %s\n' "+token+' "$status"\r')
try:
    time.sleep(.45)
    proc.stdin.write(line.encode())
    proc.stdin.flush()
    until = time.monotonic() + min(60, int(os.environ.get('WAIT','12')))
    buf = b''
    while time.monotonic() < until:
        if not select.select([proc.stdout], [], [], .3)[0]:
            continue
        part = os.read(proc.stdout.fileno(),65536)
        if not part:
            break
        buf = (buf + part)[-2097152:]
        out = buf.decode(errors='replace').replace('\r','')
        tail = out.partition(start+'\n')
        match = re.search(r'\n'+end+r' (\d+)\n',tail[2])
        if match:
            print(tail[2][:match.start()])
            sys.exit(int(match[1]))
    sys.exit('No completion marker from Alpine-KVM')
finally:
    try:
        proc.stdin.write(b'\x1d')
        proc.stdin.flush()
    except BrokenPipeError:
        pass
    proc.stdin.close()
    try:
        proc.wait(timeout=2)
    except subprocess.TimeoutExpired:
        proc.terminate()
        proc.wait(timeout=2)
