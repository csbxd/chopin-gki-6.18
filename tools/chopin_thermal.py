"""Generate the MT6893 LVTS overlay for the measured chopin boot DT."""
import re

SOURCE_LIMITS = 'limits lvts_mC=84000 battery_dC=500 powered_dC=450'


def verified_samples(log):
    """Check every per-sample battery limit, including a change during the run."""
    samples = []
    if SOURCE_LIMITS not in log.splitlines():
        raise ValueError('missing battery policy record')
    for line in log.splitlines():
        if not line.strip() or line in ('guard started', SOURCE_LIMITS) or line.strip() == 'Terminated':
            continue
        match = re.fullmatch(r'(\d+\.\d+) (\d+) (\d+) (450|500)', line)
        if not match:
            raise ValueError('invalid or stopped guard capture')
        chip, cell, cap = map(int, match.groups()[1:])
        if not (0 < chip < 84000 and 0 < cell < cap):
            raise ValueError('trial exceeded recorded temperature limit')
        samples.append((float(match[1]), chip, cell, cap))
    if not samples:
        raise ValueError('empty guard capture')
    return samples


DOMAINS = {
    'ap': ('1100b000', 169, 'vpu0 vpu1 gpu0 gpu1 infra cam md0 md1 md2'.split()),
    'mcu': ('11278000', 170, 'big0 big1 big2 big3 little0 little1 little2 little3'.split()),
}

def overlay(*, rom_trips=False, no_thermal_limit=False):
    # The paired B image uses mtktscpu-sysrst at 117 C, and reports
    # cpu_adaptive_0 from 57 C at a 200 ms interval. Its adaptive power
    # controller is not part of the ACK. Do not fake a cooling device.
    critical = 117000 if rom_trips else 90000
    notice = 57000 if rom_trips else 65000
    poll = 200 if rom_trips else 500
    lines = ['// SPDX-License-Identifier: GPL-2.0-only', '/dts-v1/;', '/plugin/;',
             '&{/therm_ctrl@1100b000} { status = "disabled"; };',
             '&{/eem_fsm@11278000} { status = "disabled"; };',
             '&{/} {', '    #address-cells = <2>;', '    #size-cells = <2>;']
    for domain, (address, irq, _) in DOMAINS.items():
        lines.append(f'''    lvts_{domain}: lvts@{address} {{
        compatible = "mediatek,mt6893-lvts-{domain}";
        reg = <0 0x{address} 0 0xc00>;
        interrupt-parent = <&gic>;
        interrupts = <0 {irq} 4>;
        clocks = <&infracfg_ao 5>;
        #thermal-sensor-cells = <1>;
    }};''')
    lines.append('    thermal-zones {')
    for domain, (_, _, sensors) in DOMAINS.items():
        for index, name in enumerate(sensors):
            crit_block = '' if no_thermal_limit else f'''
                critical {{
                    temperature = <{critical}>;
                    hysteresis = <5000>;
                    type = "critical";
                }};'''
            lines.append(f'''        lvts-{name} {{
            polling-delay = <{poll}>;
            polling-delay-passive = <{min(poll,250)}>;
            thermal-sensors = <&lvts_{domain} {index}>;
            trips {{
                monitor {{
                    temperature = <{notice}>;
                    hysteresis = <2000>;
                    type = "passive";
                }};{crit_block}
            }};
        }};''')
    return '\n'.join(lines + ['    };', '};', ''])

def verify(tree, get, require, *, rom_trips=False, no_thermal_limit=False):
    for domain, (address, irq, sensors) in DOMAINS.items():
        path = '/lvts@' + address
        require(get(tree, path, 'compatible') == 'mediatek,mt6893-lvts-' + domain, path)
        require(get(tree, path, 'reg', 'x') == f'0 {address} 0 c00', 'LVTS resources')
        require(get(tree, path, 'interrupts', 'u') == f'0 {irq} 4', 'LVTS interrupt')
        clock = get(tree, '/infracfg_ao@10001000', 'phandle', 'u')
        require(get(tree, path, 'clocks', 'u') == clock + ' 5', 'LVTS clock')
        phandle = get(tree, path, 'phandle', 'u')
        for index, name in enumerate(sensors):
            zone = '/thermal-zones/lvts-' + name
            require(get(tree, zone, 'thermal-sensors', 'u') == f'{phandle} {index}', name)
            if not no_thermal_limit:
                trip = zone + '/trips/critical'
                require(get(tree, trip, 'temperature', 'u') == ('117000' if rom_trips else '90000') and
                        get(tree, trip, 'type') == 'critical', name + ' trip')
            if rom_trips:
                require(get(tree,zone+'/trips/monitor','temperature','u')=='57000' and
                        get(tree,zone,'polling-delay','u')=='200','CPU monitor mismatch')

def apply_rom_trips(profile, stock):
    """Use the installed ROM's CPU/GPU/NPU severity levels on real LVTS zones."""
    tables={}
    for kind in ('CPU','GPU','NPU'):
        row,=[s for s in stock['Sensors'] if s.get('Type')==kind]
        if row['HotThreshold']!=['NaN']*3+[85,90,100,117] or row['Multiplier']!=.001:
            raise ValueError('unexpected paired ROM thermal table')
        tables[kind]=row['HotThreshold']
    for s in profile['Sensors']:
        s['HotThreshold']=tables.get(s['Type'],tables['CPU'])
        s['HotHysteresis']=[0,0,0,2,2,2,2]
    return profile

def hal_config(*, late_warnings=False):
    # ThermalHelper looks up a watched sensor's name as a zone name too.
    # Keep the initial notification trip separate from the kernel critical trip.
    light, moderate = (71, 73) if late_warnings else (65, 70)
    sensors = []
    for _, _, names in DOMAINS.values():
        for name in names:
            kind = 'UNKNOWN'
            for prefix, sensor_type in [('big', 'CPU'), ('little', 'CPU'),
                                         ('gpu', 'GPU'), ('vpu', 'NPU')]:
                if name.startswith(prefix):
                    kind = sensor_type
            sensors.append(dict(Name='lvts-' + name, Type=kind, Multiplier=0.001,
                                HotThreshold=['NaN', light, moderate, 75, 80, 85, 90],
                                HotHysteresis=[0, 2, 2, 2, 2, 2, 2], VrThreshold='NaN',
                                SendCallback=True, PollingDelay=1000, PassiveDelay=500))
    return dict(Comment='chopin supervised on-die LVTS only', Sensors=sensors, CoolingDevices=[])
