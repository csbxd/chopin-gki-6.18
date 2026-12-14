"""Audit the pinned GKI KMI without adjusting symbol versions or the reference list."""
from argparse import ArgumentParser
from pathlib import Path
import hashlib
import json

PIN='6ca78e874beba63a2254c5e59079bd8bed74d1cf58ed99faa3ff08394882f9cd'
BASE='ac8ec13a1bffff4947d02c08ed1730493a679b385e47f6e86b111e4f1732f636'


def load(dist):
    data=(dist/'kernel_aarch64_Module.symvers').read_bytes()
    records={}
    for row in data.decode().splitlines():
        crc,name,provider,export,namespace=row.split('\t')
        if name in records:
            raise ValueError('duplicate symbol '+name)
        records[name]=(int(crc,16),export,namespace,provider)
    return records,hashlib.sha256(data).hexdigest()


def compare(reference,candidate):
    source,base=load(reference)
    board,actual=load(candidate)
    raw=(reference/'abi_symbollist.raw').read_bytes()
    if base!=BASE or hashlib.sha256(raw).hexdigest()!=PIN or raw!=(candidate/'abi_symbollist.raw').read_bytes():
        raise ValueError('expected the unchanged android17-6.18 arm64 list and matching reference dist')
    required=set(raw.decode().splitlines())
    if not required.issubset(source) or len(required)!=10049:
        raise ValueError('incomplete reference')
    changed={s for s in source.keys() & board.keys() if source[s][:3]!=board[s][:3]}
    moved={s for s in source.keys() & board.keys() if source[s][3]!=board[s][3]}
    missing=source.keys()-board.keys()
    failures=required & (changed | missing | moved)
    report=dict(kmi_list_sha256=PIN,reference_symvers_sha256=base,candidate_symvers_sha256=actual,
                required=len(required),present=len(required & board.keys()),crc_changed=len(required & changed),
                moved=len(required & moved),mismatches=sorted(failures),reference_exports=len(source),
                candidate_exports=len(board),extra_exports=sorted(board.keys()-source.keys()),
                outside_kmi=dict(removed=sorted(missing-required),changed=sorted(changed-required),
                                 provider_changed=sorted(moved-required)))
    return report


if __name__=='__main__':
    parser=ArgumentParser(description=__doc__)
    parser.add_argument('reference',type=Path)
    parser.add_argument('candidate',type=Path)
    args=parser.parse_args()
    report=compare(args.reference,args.candidate)
    print(json.dumps(report,indent=2))
    if report['mismatches']:
        raise SystemExit('GKI KMI mismatch')
