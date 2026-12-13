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

def overlay():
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
            lines.append(f'''        lvts-{name} {{
            polling-delay = <500>;
            polling-delay-passive = <250>;
            thermal-sensors = <&lvts_{domain} {index}>;
            trips {{
                monitor {{
                    temperature = <65000>;
                    hysteresis = <2000>;
                    type = "passive";
                }};
                critical {{
                    temperature = <90000>;
                    hysteresis = <5000>;
                    type = "critical";
                }};
            }};
        }};''')
    return '\n'.join(lines + ['    };', '};', ''])

def verify(tree, get, require):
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
            trip = zone + '/trips/critical'
            require(get(tree, trip, 'temperature', 'u') == '90000' and
                    get(tree, trip, 'type') == 'critical', name + ' trip')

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
