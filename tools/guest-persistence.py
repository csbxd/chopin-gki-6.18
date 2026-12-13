"""Check existing Alpine lab filesystems across orderly B/A restarts."""
import argparse
import json
import os
from pathlib import Path
import re
import secrets
import subprocess as sp

os.umask(0o077)
p=argparse.ArgumentParser()
p.add_argument('action', choices=['create','check','clean'])
p.add_argument('receipt', type=Path)
args=p.parse_args()
helpers={'vm':'guest-console.py','ds':'container-exec.sh'}
if args.action=='create':
    token=secrets.token_hex(12)
    expected={}
    with args.receipt.open('x') as f:
        json.dump(dict(token=token,expected={}), f)
else:
    proof=json.loads(args.receipt.read_text())
    token=proof['token']
    expected=proof['expected']
    if not re.fullmatch('[a-f0-9]{24}',token):
        raise SystemExit('unexpected test path')

for role, program in helpers.items():
    name='/root/tests/chopin-persist-'+token
    tool=Path(__file__).with_name(program)
    pre=f'd={name}; umask 077; '
    if args.action=='create':
        cmd='mkdir "$d" && dd if=/dev/urandom of="$d/block" bs=65536 count=16 2>/dev/null && sync && '
    else:
        cmd='test -d "$d" && test ! -L "$d" && test ! -L "$d/block" && '
    cmd+='test "$(wc -c <"$d/block")" -eq 1048576 && sha256sum "$d/block"'
    output=sp.check_output([tool,pre+cmd],text=True,timeout=18).strip()
    m=re.fullmatch(r'([0-9a-f]{64})  '+re.escape(name+'/block'),output)
    if not m:
        raise SystemExit('bad digest receipt')
    if args.action=='create':
        expected[role]=m[1]
        args.receipt.write_text(json.dumps(dict(token=token,expected=expected)))
    elif expected[role]!=m[1]:
        raise SystemExit('changed guest file')
    if args.action=='clean':
        sp.run([tool,pre+'test ! -L "$d" && test ! -L "$d/block" && rm "$d/block" && rmdir "$d" && test ! -e "$d"'],
               check=True,timeout=18,stdout=sp.DEVNULL)
    print(role,1048576,args.action,'OK')
if len(set(expected.values()))!=2:
    raise SystemExit('not independent guest files')
