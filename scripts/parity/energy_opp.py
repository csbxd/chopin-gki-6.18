#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-only
"""Check the characterized CPU EM against a 4.14 MT6893 tree and a saved live DTB.

Uses fdtget and Python's standard library. No device access or kernel build.
"""
import argparse
from pathlib import Path
import re
from subprocess import check_output


def numbers(text):
    return list(map(int, re.findall(r'\d+', text)))


def field(text, name):
    return int(re.search(rf'^#define\s+{name}\s+(\d+)', text, re.M)[1])


def read_devinfo(dtb):
    raw = check_output(['fdtget', '-tbx', dtb, '/chosen', 'atag,devinfo'], text=True)
    data = bytes(int(b, 16) for b in raw.split())
    count = int.from_bytes(data[:4], 'little')
    if count < 140 or len(data) != 4 * (count + 1) or data[4 * (7 + 1)] != 0x10:
        raise ValueError('expected a 26G26G MT6893 devinfo record')
    return data[4:]


def dynamic(upower, name):
    table = upower.split(f'struct upower_tbl upower_tbl_{name}_26G26G = {{')[1]
    pairs = re.findall(r'\.volt = (\d+), \.dyn_pwr = (\d+)', table.split('.lkg_idx')[0])
    if len(pairs) != 16 or any(int(v) % 625 for v, _ in pairs):
        raise ValueError(f'malformed UPOWER table for {name}')
    return [(int(v) // 625, int(p)) for v, p in pairs]  # 10 µV to 6.25 mV


def spower(data, name):
    # First the voltage axis in mV, then one temperature and 14 values per row.
    values = numbers(data.split(f'#define {name} {{')[1].split('}')[0])
    if values[:14] != list(range(500, 1151, 50)) or values[14::15] != list(range(20, 126, 5)):
        raise ValueError(f'bad SPOWER axes for {name}')
    return {values[i]: values[i + 1:i + 15] for i in range(14, len(values), 15)}


def leakage(data, name, instances, fuse_mw):
    # mtk_spower_make_table compares cluster totals, then interpolates per core.
    typical, slow = (spower(data, f'{name}_Core_{n}') for n in (1, 2))
    upper, lower = (row[30][8] * instances >> 10 for row in (typical, slow))
    if not lower < fuse_mw < upper:
        raise ValueError(f'{name} is outside the characterized TT/SS bracket')
    # C integer division truncates the negative correction toward zero.
    return [a - (upper - fuse_mw) * (a - b) // (upper - lower)
            for a, b in zip(typical[45][1:9], slow[45][1:9])]


def main():
    cli = argparse.ArgumentParser(description=__doc__)
    cli.add_argument('legacy_kernel', type=Path, help='root of the MT6893 4.14 source tree')
    cli.add_argument('dtb', type=Path, help='saved flattened device tree with atag,devinfo')
    args = cli.parse_args()
    devinfo = read_devinfo(args.dtb)
    base = args.legacy_kernel / 'drivers/misc/mediatek/base/power'
    headers = base / 'include/leakage_table_v2'
    config = (headers / 'mtk_static_power_mt6893.h').read_text()
    data = (headers / 'mtk_spower_data_mt6893.h').read_text()
    fuses = (base / 'leakage_table_v2/mtk_static_power_mt6893.c').read_text()
    currents = numbers(fuses.split('int devinfo_table[] = {')[1].split('}')[0])
    upower = (base / 'include/upower_v2/mtk_unified_power_data_mt6893.h').read_text()
    if field(config, 'V_OF_FUSE_CPU') != 900 or field(config, 'T_OF_FUSE') != 30:
        cli.error('unexpected CPU calibration conditions')

    reference, anchors = [], []
    for bank, table, core in [('LL', 'l', 'CA53L'), ('L', 'bl', 'CA73BL'), ('B', 'b', 'CA73B')]:
        word = field(config, f'DEVINFO_IDX_{bank}')
        shift = field(config, f'DEVINFO_OFF_{bank}')
        code = devinfo[4 * word + shift // 8]
        count = field(config, f'DEFAULT_{bank}_CORE_INSTANCE')
        fuse_mw = currents[code] * 900 // 1000
        reference.extend(dynamic(upower, table))
        anchors.extend(leakage(data, core, count, fuse_mw))

    source = Path(__file__).resolve().parents[2] / 'drivers/rust/hw/src/cpufreq/energy.rs'
    rust = source.read_text()
    for name, expected in [('REFERENCE', [v for pair in reference for v in pair]),
                           ('LEAKAGE', anchors)]:
        actual = numbers(rust.split(f'const {name}:')[1].split('= [')[1].split('];')[0])
        if actual != expected:
            cli.error(f'{name} mismatch in {source}')
    print('PASS: 48 UPOWER reference pairs and 24 calibrated SPOWER anchors (45 C, per-core µW)')


if __name__ == '__main__':
    main()
