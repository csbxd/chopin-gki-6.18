#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-only
"""Compare scheduler, wait and PM imports of boot modules with MT6893 object groups.

The legacy list is output from llvm-nm -A -u run relative to KERNEL_OBJ
on individual .o files under drivers, sound, net and mm/zsmalloc.o.
Do not include built-in.o aggregates. Nested archive member records are ignored.
The module directory contains the unpacked .ko files of one boot ramdisk.
"""
from pathlib import Path
from collections import defaultdict
from subprocess import check_output
import argparse
import csv
import re
import sys

SYMBOL = re.compile(
    r'(?:__)?(?:arm_smccc_(?:smc|hvc)|work_on_cpu.*|smp_call_function.*|'
    r'on_each_cpu.*|irq_(?:force|set)_affinity.*|set_cpus_allowed_ptr|'
    r'sched_setaffinity|sched_setattr.*|sched_setscheduler.*|set_user_nice|'
    r'kthread_bind.*|stop_machine.*|wait_for_completion(?:_.*)?|flush_workqueue|'
    r'flush_work|cancel_(?:delayed_)?work_sync|disable_irq|synchronize_irq|'
    r'irq_set_irq_wake|pm_runtime_(?:enable|disable|resume|suspend)|'
    r'clk_(?:enable|disable|prepare|unprepare|prepare_enable|disable_unprepare))'
)


def prefix(value):
    if value.startswith(('net/', 'mm/', 'sound/')):
        return value
    return 'drivers/' + value.replace('@', 'misc/mediatek/')


def main():
    cli = argparse.ArgumentParser(description=__doc__)
    cli.add_argument('legacy_nm', type=Path)
    cli.add_argument('modules', type=Path)
    args = cli.parse_args()
    refs = {}
    for line in Path(__file__).with_name('legacy-map.txt').read_text().splitlines():
        name, *paths = line.split()
        if name in refs:
            cli.error(f'duplicate map entry {name}')
        refs[name] = () if paths == ['-'] else tuple(map(prefix, paths))
    objects = defaultdict(set)
    for line in args.legacy_nm.read_text().splitlines():
        if line.count(':') != 1:
            continue
        obj, text = line.split(':')
        if obj.endswith('/built-in.o') or not text.strip():
            continue
        objects[obj].add(text.split()[-1])

    modules = {p.stem.replace('-', '_'): p for p in args.modules.glob('*.ko')}
    if refs.keys() != modules.keys():
        cli.error(f'module/map mismatch {sorted(refs.keys() ^ modules.keys())}')
    writer = csv.writer(sys.stdout, delimiter='\t', lineterminator='\n')
    writer.writerow(['module', '4.14 object prefixes', 'objects', '6.18 only', '4.14 only', 'shared'])
    seen = set()
    mapped = 0
    for name in sorted(modules):
        group = sorted(obj for obj in objects if obj.startswith(refs[name]))
        if refs[name] and not group:
            cli.error(f'no 4.14 objects for {name}')
        seen.update(group)
        mapped += bool(group)
        old = {s for obj in group for s in objects[obj] if SYMBOL.fullmatch(s)}
        imports = check_output(['nm', '-u', modules[name]], text=True).splitlines()
        new = {s for line in imports if line.strip() and SYMBOL.fullmatch(s := line.split()[-1])}
        writer.writerow([name, ','.join(refs[name]) or 'N/A', len(group),
                         *[','.join(sorted(group)) or '-' for group in (new-old, old-new, new&old)]])
    print(f'{len(modules)} modules, {mapped} mapped, {len(seen)} distinct objects', file=sys.stderr)


if __name__ == '__main__':
    main()
