"""Exercise the phone guard with artificial sysfs values, never calling reboot."""
from pathlib import Path
import tempfile
import subprocess
import sys

sys.path.insert(0, str(Path(__file__).resolve().parents[1]/'tools'))
from chopin_thermal import apply_rom_trips, hal_config, overlay, verified_samples, SOURCE_LIMITS

levels=['NaN']*3+[85,90,100,117]
vendor=dict(Sensors=[dict(Type=t,Multiplier=.001,HotThreshold=levels.copy())
                     for t in ('CPU','GPU','NPU')])
profile=apply_rom_trips(hal_config(),vendor)
assert len(profile['Sensors'])==17
assert all(z['HotThreshold']==levels for z in profile['Sensors'])
assert overlay(rom_trips=True).count('temperature = <117000>;')==17
assert overlay(rom_trips=True).count('temperature = <57000>;')==17
vendor['Sensors'][0]['HotThreshold'][-1]=118
try:
    apply_rom_trips(hal_config(),vendor)
except ValueError:
    pass
else:
    raise AssertionError('wrong ROM table accepted')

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
    usb = (1,1,'Charging')
    off = (0,0,'Discharging')
    # Compile only the actual native admission logic against the same fixtures.
    here = Path(__file__).resolve().parent
    pm = (here/'suspend.h').read_text()
    native = (here/'scan-dwell.h').read_text()
    stub = '''#include <stdio.h>
#include <string.h>
#define trial_wdt 1
#define pm_ms(clock) 0
#define ioctl(...) 0
'''
    stub += pm[pm.index('static long pm_number'):pm.index('static long pm_ms')]
    stub += native[native.index('static int check_environment'):native.index('static int observe_display')]
    stub += 'int main(void) { return check_environment() != 0; }\n'
    (root/'case.c').write_text(stub.replace('/sys/',tmp+'/sys/'))
    subprocess.run(['cc','-Wall','-Werror',root/'case.c','-o',root/'native'],check=True)
    cases = [(83999,449,389,usb,''), (84000,449,389,usb,'hot'),
             (83999,450,389,usb,'powered'), (42000,350,390,usb,'timeout'),
             (0,385,200,usb,'sensor'), (45000,0,200,usb,'battery'),
             (83999,499,389,off,''), (83999,500,389,off,'battery'),
             (60000,450,100,(1,1,'Discharging'),'powered'),
             (60000,459,100,(0,0,'Full'),'powered'),
             (60000,460,100,(0,1,'Discharging'),'powered'),
             (60000,460,100,(0,0,'Charging'),'powered'),
             (60000,460,100,('?',0,'Discharging'),'powered'),
             (60000,460,100,(0,0,None),'powered')]
    for chip, cell, up, supply, cause in cases:
        for prop, n in zip(('usb/online','usb/present','battery/status'),supply):
            name = 'sys/class/power_supply/'+prop
            if n is None:
                (root/name).unlink()
            else:
                value(name, n)
        value('sys/class/thermal/thermal_zone16/temp',chip)
        value('sys/class/power_supply/battery/temp',cell)
        value('uptime',f'{up}.70 0.00')
        proc = subprocess.run(['sh','-s','--','--extended-trial'], input=guard,
                              capture_output=True, text=True, timeout=3)
        if proc.returncode != int(bool(cause)) or (cause and f'stop {cause}' not in proc.stdout):
            raise SystemExit(f'guard test failed: {chip}/{cell}/{up} {proc.stdout}')
        if not cause:
            assert verified_samples(proc.stdout)[0][3] == (500 if supply == off else 450)
        if cause != 'timeout':
            result = subprocess.run([root/'native'], capture_output=True, timeout=3)
            if result.returncode != int(bool(cause)):
                raise SystemExit(f'native guard test failed: {chip}/{cell}/{supply}')
    log = SOURCE_LIMITS + '\n1.0 61000 491 500\n2.0 64000 449 450\n'
    assert len(verified_samples(log)) == 2
    for bad in ['450 450','500 500','499 501','449','0 450']:
        try:
            verified_samples(log.replace('449 450',bad))
        except ValueError:
            continue
        raise SystemExit('accepted invalid log '+bad)
    print('guard boundaries OK',len(cases))
