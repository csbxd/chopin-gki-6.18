"""Run only the threshold decision in Android sh with generated test data."""
import json
import os
from pathlib import Path
import re
import subprocess as sp

adb = ['adb', '-s', os.environ['ANDROID_SERIAL'], 'shell', '-T']
def shell(script):
    return sp.run(adb+['sh'], input=script, text=True, capture_output=True,
                  check=True, timeout=8).stdout.strip()

if shell('getprop ro.product.device') != 'chopin':
    raise SystemExit('wrong phone')
src = (Path(__file__).resolve().parents[1]/'tools/thermal-guard.sh').read_text()
decision = src[src.index('  read -r cell'):src.index('  n=0')].replace('/sys/class/power_supply/', '"$tmp"/')
if any(s in decision for s in ('reboot','/sys/', 'sync', '>', 'setprop', 'rm ')):
    raise SystemExit('unexpected decision block')
cases = [
    (449,1,1,'Charging','continue-450'),
    (450,1,1,'Charging','powered'),
    (499,0,0,'Discharging','continue-500'),
    (500,0,0,'Discharging','battery'),
    (450,1,1,'Discharging','powered'),
    (450,0,1,'Discharging','powered'),
    (450,0,0,'Full','powered'),
    (450,0,0,'Unknown','powered'),
    (0,0,0,'Discharging','battery'),
]
tmp = shell('mktemp -d /data/local/tmp/chopin-guardcheck.XXXXXXXX')
if not re.fullmatch(r'/data/local/tmp/chopin-guardcheck\.[A-Za-z0-9]{8}', tmp):
    raise SystemExit('bad scratch directory')
try:
    script = 'set -e\ntmp='+tmp+'\nmkdir "$tmp/usb" "$tmp/battery"\n'
    script += 'stop_trial() { echo "$1"; exit 0; }\n'
    for cell,online,present,status,_ in cases:
        script += f"""echo {cell} >"$tmp/battery/temp"
echo {online} >"$tmp/usb/online"
echo {present} >"$tmp/usb/present"
echo {status} >"$tmp/battery/status"
(
{decision}
echo "continue-$cap"
)
"""
    results = shell(script).splitlines()
    if results != [x[4] for x in cases]:
        raise SystemExit(f'Android decision mismatch {results!r}')
    print(json.dumps(dict(simulated=True, interpreter='Android sh', cases=[
        dict(cell_dC=a, online=b, present=c, status=d, observed=e)
        for (a,b,c,d,_),e in zip(cases, results)]),indent=2))
finally:
    shell(f'tmp={tmp}\nrm -f "$tmp/usb/online" "$tmp/usb/present" "$tmp/battery/temp" '
          '"$tmp/battery/status"\nrmdir "$tmp/usb" "$tmp/battery" "$tmp"')
