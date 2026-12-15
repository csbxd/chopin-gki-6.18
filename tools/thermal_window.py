"""Development workload admission. Reads state only. Never changes device thresholds."""
import argparse
import json
import time
from dataclasses import dataclass

PROFILES = ("scroll","boot","sustained")

@dataclass
class Reading:
    seconds: float
    cell: int
    limit: int
    chip: int

def decide(rows, profile):
    if not rows or profile not in PROFILES:
        raise ValueError("missing sample or unexpected workload")
    current=rows[-1]
    allowed=all(r.limit in (450,500) and 0<r.cell<r.limit and 0<r.chip<117000
                for r in rows)
    return dict(work=profile, cell_deciC=current.cell, guard_deciC=current.limit,
                peak_milliC=current.chip, allowed=allowed)

def assess(profile,shell):
    slot=shell('getprop ro.boot.slot_suffix')
    if (slot not in ('_a','_b') or shell('getprop ro.product.device')!='chopin' or
            shell('getprop sys.boot_completed')!='1' or shell('getenforce')!='Enforcing'):
        raise ValueError('wrong device or incomplete boot')
    rows=[]
    if slot=='_a':
        s=dict(item.split('=',1) for item in shell('cat /sys/firmware/chopin_session').split())
        up=float(shell('cat /proc/uptime').split()[0])
        if (s['active']!='1' or s['stopping']!='0' or s['zones']!='17' or
                int(s['level'])<=10 or not 0<=up-int(s['last'])<3):
            raise ValueError('host guard unavailable')
        rows.append(Reading(up,int(s['cell']),int(s['limit']),int(s['peak'])))
    else:
        cell,chip=shell('cat /sys/class/power_supply/battery/temp; '
                        'for f in /sys/class/thermal/thermal_zone*/type; do '
                        'if [ "$(cat "$f")" = mtktscpu ]; then cat "${f%/*}/temp";break;fi;done').split()
        rows.append(Reading(time.monotonic(),int(cell),450,int(chip)))
    return decide(rows,profile)

if __name__=='__main__':
    from hostctl import shell
    parser=argparse.ArgumentParser()
    parser.add_argument('profile',choices=sorted(PROFILES))
    result=assess(parser.parse_args().profile,shell)
    print(json.dumps(result))
    raise SystemExit(0 if result['allowed'] else 2)
