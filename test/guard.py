"""Exercise the phone guard with artificial sysfs values, never calling reboot."""
from pathlib import Path
import tempfile
import subprocess
import sys

sys.path.insert(0, str(Path(__file__).resolve().parents[1]/'tools'))
from chopin_thermal import hal_config, overlay

base, late = hal_config(), hal_config(late_warnings=True)
if len({s['Name'] for s in base['Sensors']}) != 17:
    raise SystemExit("sensor count")
for zone in base['Sensors']:
    if zone['HotThreshold'] != ['NaN', 65, 70, 75, 80, 85, 90]:
        raise SystemExit('base levels')
    zone['HotThreshold'][1:3] = [71, 73]
if base != late or overlay().count("temperature = <90000>;") != 17:
    raise SystemExit('unexpected thermal policy change')
print('17 LVTS warning profiles OK')

source = (Path(__file__).resolve().parents[1]/'tools/thermal-guard.sh').read_text()
with tempfile.TemporaryDirectory() as tmp:
    root = Path(tmp)
    def value(name, n):
        path = root/name
        path.parent.mkdir(parents=True,exist_ok=True)
        path.write_text(str(n)+'\n')
    for i in range(17):
        value(f'sys/class/thermal/thermal_zone{i}/type', f'lvts-{i}')
        value(f'sys/class/thermal/thermal_zone{i}/temp', 45000)
    guard = source[source.index('limit=132'):].replace('/sys/',tmp+'/sys/').replace(
        '/proc/uptime', tmp+'/uptime').replace('/system/etc/init/bootanim.rc', tmp+'/rc')
    guard = guard.replace('  reboot\n', '  exit 1\n').replace('  sync\n','').replace(
        '  sleep 1\n','  exit 0\n')
    if 'reboot' in guard or 'stop_trial hot' not in guard:
        raise SystemExit('unexpected guard script')
    value('rc','    timeout_period 420')
    cases = [(83999,429,389,0,''), (84000,429,389,1,'hot'),
             (83999,430,389,1,'battery'), (42000,350,390,1,'timeout'),
             (0,385,200,1,'sensor'), (45000,0,200,1,'battery')]
    for chip, cell, up, rc, cause in cases:
        value('sys/class/thermal/thermal_zone16/temp',chip)
        value('sys/class/power_supply/battery/temp',cell)
        value('uptime',f'{up}.70 0.00')
        proc = subprocess.run(['sh','-s','--','--extended-trial'], input=guard,
                              capture_output=True, text=True, timeout=3)
        if proc.returncode != rc or (cause and f'stop {cause}' not in proc.stdout):
            raise SystemExit(f'guard test failed: {chip}/{cell}/{up} {proc.stdout}')
    print('guard boundaries OK',len(cases))
