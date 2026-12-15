"""Development workload admission. Reads state only. Never changes device thresholds."""
import argparse
import json
import math
import time
from dataclasses import dataclass

PROFILES = {
    # temperature margin (tenths of a degree), lookahead (seconds)
    "scroll": (8, 10),
    "boot": (10, 25),
    "sustained": (20, 45),
}

@dataclass
class Reading:
    seconds: float
    cell: int
    limit: int
    chip: int

def decide(rows, profile):
    margin, horizon = PROFILES[profile]
    current = rows[-1]
    cap = min(r.limit for r in rows)
    if any(r.limit not in (450,500) or not 0<r.cell<r.limit or not 0<r.chip<84000
           for r in rows):
        raise ValueError('invalid or out-of-range temperature reading')
    span = current.seconds - rows[0].seconds
    # The gauge updates at three second intervals. Ignore a single tenth
    # in the slope, but never discount the actual latest temperature.
    rise = max(0,current.cell-rows[0].cell-1)
    project = current.cell + (math.ceil(rise*horizon/span) if span>0 else 0)
    budget = cap - margin
    if profile=='boot':
        budget=min(budget,440)
    adequate = span >= 6 or current.cell <= cap - 50
    return dict(work=profile, cell_deciC=current.cell, guard_deciC=cap,
                span_s=round(span,2), projection_deciC=project, margin_deciC=margin,
                allowed=adequate and project<budget and current.chip<80000)

def assess(profile,shell):
    slot=shell('getprop ro.boot.slot_suffix')
    if (slot not in ('_a','_b') or shell('getprop ro.product.device')!='chopin' or
            shell('getprop sys.boot_completed')!='1' or shell('getenforce')!='Enforcing'):
        raise ValueError('wrong device or incomplete boot')
    rows=[]
    for _ in range(3):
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
        if len(rows)==1 and rows[0].cell<=rows[0].limit-50:
            break
        if len(rows)<3:
            time.sleep(3.1)
    return decide(rows,profile)

if __name__=='__main__':
    from hostctl import shell
    parser=argparse.ArgumentParser()
    parser.add_argument('profile',choices=sorted(PROFILES))
    result=assess(parser.parse_args().profile,shell)
    print(json.dumps(result))
    raise SystemExit(0 if result['allowed'] else 2)
