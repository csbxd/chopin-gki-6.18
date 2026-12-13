"""Verify transfers on the two local lab bridges through existing trusted console helpers."""
import argparse
import base64
import concurrent.futures
import ipaddress
import json
import os
import re
from pathlib import Path
import secrets
import shlex
import subprocess
import sys
import time

args = argparse.ArgumentParser()
args.add_argument('--console', type=Path, required=True, help='local DroidVM guest command helper')
args.add_argument('--container', type=Path, required=True, help='local DroidSpaces command helper')
opt = args.parse_args()
commands = {'vm': [sys.executable, str(opt.console)], 'ds': [str(opt.container)]}

def run(role, command):
    r = subprocess.run(commands[role]+[command], text=True, capture_output=True, timeout=14,
                       env=dict(os.environ, WAIT='10'))
    if r.returncode:
        cause = re.search(r'(ConnectionRefusedError|TimeoutError|ConnectionResetError|'
                          r'BrokenPipeError|OSError|ValueError):', r.stderr + r.stdout)
        kind = cause[1] if cause else 'no exception type'
        raise RuntimeError(f'{role} command failed ({r.returncode}, {kind})')
    return r.stdout.strip()

def python(role, src):
    blob = base64.b64encode(src.encode()).decode()
    return run(role, 'python3 -c ' + shlex.quote("import base64;exec(base64.b64decode('"+blob+"'))"))

def addr(role):
    value = run(role, "ip -o -4 addr show dev eth0 | awk '{print $4}'")
    nic = ipaddress.ip_interface(value)
    if nic.version != 4 or not any(nic.network.subnet_of(ipaddress.ip_network(block))
                                   for block in ('10.0.0.0/8','172.16.0.0/12','192.168.0.0/16')):
        raise ValueError('expected an RFC1918 address on the local guest link')
    return str(nic.ip)

def transfer(client, server, peer, port):
    seed = secrets.token_hex(16)
    common = f'''import socket,hashlib,time
peer=({peer!r},{port})
seed=bytes.fromhex({seed!r})
a=hashlib.shake_256(seed+b'A').digest(262144)
b=hashlib.shake_256(seed+b'B').digest(262144)
t=socket.socket()
u=socket.socket(type=socket.SOCK_DGRAM)
for s in (u,t): s.settimeout(5)
def check(got,expected):
 if got!=expected: raise ValueError('payload mismatch')
'''
    server_code = common+'''u.bind(peer)
t.bind(peer)
t.listen(1)
c,_=t.accept()
c.settimeout(4)
reader=c.makefile('rb')
check(reader.read(len(a)),a)
c.sendall(b)
data,src=u.recvfrom(2048)
check(data,a[:1200])
u.sendto(b[:1200],src)
check(reader.read(2),b'OK')
print('SERVER_PASS')
'''
    client_code = common+'''for attempt in range(8):
 try:
  t.connect(peer)
  break
 except ConnectionRefusedError:
  if attempt == 7: raise
  t.close()
  t=socket.socket()
  t.settimeout(4)
  time.sleep(.2)
t.sendall(a)
check(t.makefile('rb').read(len(b)),b)
u.connect(peer)
u.send(a[:1200])
check(u.recv(2048),b[:1200])
t.sendall(b'OK')
print('CLIENT_PASS')
'''
    with concurrent.futures.ThreadPoolExecutor(max_workers=1) as pool:
        future = pool.submit(python, server, server_code)
        time.sleep(1.4 if server=='vm' else .5)
        if future.done():
            future.result()
            raise RuntimeError('listener stopped early')
        resp = python(client, client_code)
        if resp != 'CLIENT_PASS' or future.result() != 'SERVER_PASS':
            raise RuntimeError('no transfer receipt')
    return dict(initiator=client, receiver=server, tcp_bytes_each_way=262144,
                udp_bytes_each_way=1200, full_payload_verified=True)

hosts = {role: addr(role) for role in commands}
if hosts['vm'] == hosts['ds']:
    raise SystemExit('same guest address')
report = []
for client, server in [('vm','ds'), ('ds','vm')]:
    ping = run(client, 'ping -c 2 -W 1 '+hosts[server])
    if '2 packets transmitted, 2 packets received, 0% packet loss' not in ping:
        raise SystemExit(client + ' ping failed')
    report.append(transfer(client, server, hosts[server], 40000+secrets.randbelow(16000)))
    report[-1]['ping_received'] = 2
print(json.dumps(report, indent=2))
