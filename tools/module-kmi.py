"""Classify real ARM64 module imports against the pinned Android GKI symbol set."""
import argparse
import hashlib
import json
from pathlib import Path
import runpy
import subprocess

KMI=runpy.run_path(str(Path(__file__).with_name('kmi-check.py')))


def check(ok, why):
    if not ok:
        raise ValueError(why)


def classify(reference, dist, inventory):
    audit=KMI['compare'](reference,dist)
    check(not audit['mismatches'],'board KMI does not match')
    board,_=KMI['load'](dist)
    base,_=KMI['load'](reference)
    stable=set((reference/'abi_symbollist.raw').read_text().splitlines())
    required=json.loads(inventory.read_text())['modules']
    check(required,'empty module set')
    rows={}
    for name,expected in sorted(required.items()):
        check(Path(name).name==name and name.endswith('.ko'),'invalid module path')
        path=dist/name
        blob=path.read_bytes()
        check(hashlib.sha256(blob).hexdigest()==expected and blob.endswith(b'~Module signature appended~\n'),
              'different or unsigned module: '+name)
        imports={}
        for row in subprocess.check_output(['modprobe','--show-modversions',path],text=True).splitlines():
            crc,symbol=row.split()
            check(symbol in board and symbol not in imports and board[symbol][0]==int(crc,16),
                  f'{name}: incompatible import {symbol}')
            imports[symbol]=board[symbol][3]
        check(len(imports)>1,'missing module version records')
        outside=set(imports)-stable
        core={s for s in outside if imports[s]=='vmlinux'}
        peer=outside-core
        providers={Path(imports[s]).name+'.ko' for s in peer}
        check(not providers-required.keys(), 'additional non-KMI provider missing for '+name)
        rows[name]=dict(total=len(imports),stable=len(imports)-len(outside),
                        outside_kmi_core=sorted(core),
                        outside_kmi_peer_imports=len(peer),peer_providers=sorted(providers))
    extra=set(board)-set(base)
    new_core={s for s in extra if board[s][3]=='vmlinux'}
    used=set().union(*(r['outside_kmi_core'] for r in rows.values()))
    return dict(required_symbols=audit['required'],module_count=len(rows),
                stable_only=sum(r['total']==r['stable'] for r in rows.values()),
                no_additional_core_imports=sum(not set(r['outside_kmi_core']) & new_core
                                              for r in rows.values()),
                core_imports_outside_kmi=sorted(used),new_core_exports=sorted(new_core),
                new_core_imports_by_first_stage=sorted(used & new_core),
                new_module_exports=len(extra-new_core),modules=rows)


if __name__=='__main__':
    p=argparse.ArgumentParser(description=__doc__)
    for key in ('reference','dist','inventory'):
        p.add_argument(key,type=Path)
    p.add_argument('--stable-only',action='append',default=[],metavar='MODULE.ko',
                   help='fail if this module imports anything outside the official KMI')
    a=p.parse_args()
    report=classify(a.reference,a.dist,a.inventory)
    for name in a.stable_only:
        row=report['modules'][name]
        check(row['total']==row['stable'],name+' relies on non-KMI symbols')
    print(json.dumps(report,indent=2))
