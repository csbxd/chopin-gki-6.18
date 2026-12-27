#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-only
"""Fail closed on a non-leaf temperature callback or VDO teardown edge."""
from pathlib import Path
from subprocess import check_output
import re
import sys
import struct


def disassemble(path):
    text = check_output(['llvm-objdump', '-drC', '--no-show-raw-insn', path], text=True)
    labels = re.split(r'^[0-9a-f]+ <(.+)>:\n', text, flags=re.M)
    return dict(zip(labels[1::2], labels[2::2]))


def edges(body):
    targets = set(re.findall(r'R_AARCH64_(?:CALL|JUMP)26\s+(\S+)', body))
    for name in re.findall(r'\s(?:bl|b)\s+0x[0-9a-f]+ <(.+?)>', body):
        targets.add(name.split('+0x')[0])
    return targets


def walk(funcs, root):
    pending = [root]
    seen = set()
    while pending:
        name = pending.pop()
        if name not in seen:
            seen.add(name)
            pending.extend(edges(funcs.get(name, '')))
    return seen


def thermal(path):
    funcs = disassemble(path)
    symbols = check_output(['llvm-nm', '-C', path], text=True)
    for name, data in [('cpu_temp', 'CPU_TEMP_MC'), ('battery_temp', 'BATT_TEMP_MC')]:
        root, = [n for n in funcs if n.endswith('::' + name)]
        reachable = walk(funcs, root)
        # No calls whatsoever. This includes tail calls, unresolved relocations
        # and sleepable APIs other than the two known thermal lookups.
        assert reachable == {root}, (root, sorted(reachable - {root})[:20])
        code = re.split(r'^\s*[0-9a-f]+:.*\.word', funcs[root], flags=re.M)[0]
        ops = re.findall(r'^\s*[a-f0-9]+:\s+([a-z]\w*)\b', code, re.M)
        assert ops == 'paciasp stp mov adrp add mov ldar str ldp autiasp ret'.split(), (root, ops)
        assert re.search(r'mov\s+w0, wzr', code)
        load = re.search(r'ldar\s+(w\d+), \[x\d+\]', code)
        assert load and re.search(r'str\s+' + load[1] + r', \[x1\]', code)
        symbol = re.search(r'^([0-9a-f]+) d .*::' + data + r'\b', symbols, re.M)
        assert symbol and re.findall(r'R_AARCH64_\w+\s+(\S+)', code) == [
            '.data+' + hex(int(symbol[1], 16))] * 2
        print('PASS', root, data, 'LDAR, store to *out, return 0, no calls or branches')


def display(path):
    funcs = disassemble(path)
    # Resolve the only indirect sites using the DDK's kCFI type hash.
    section = check_output(['llvm-objcopy', '--dump-section', '.text=-', path, '/dev/null'])
    targets = set()
    for line in check_output(['llvm-nm', path], text=True).splitlines():
        parts = line.split()
        if len(parts) != 3 or parts[1] not in ('t', 'T'):
            continue
        offset = int(parts[0], 16)
        if offset >= 4 and struct.unpack_from('<I', section, offset - 4)[0] == 0xac8d9276:
            targets.add(parts[2])
    assert targets == {f'mtk_{unit}_io_cmd' for unit in
                       ('aal', 'dsi', 'ovl', 'postmask', 'rdma', 'wdma')}, targets
    for action in ('enter', 'leave'):
        root = 'mtk_drm_vdo_mode_' + action + '_idle'
        reachable = walk(funcs, root)
        assert {'mtk_crtc_pkt_create', 'cmdq_pkt_flush', 'cmdq_pkt_destroy'} <= edges(funcs[root])
        forbidden = ('mtk_drm_top_clk_', 'mtk_top_clocks_', 'mtk_ddp_comp_clk_unprepare',
                     'mtk_drm_idlemgr_disable_crtc', 'mtk_crtc_ddp_unprepare',
                     'mtk_drm_cmd_mode_', 'top_try_drop', 'clk_disable_unprepare')
        bad = [n for n in reachable if n.startswith(forbidden)]
        assert not bad, (root, bad)
        indirect = sum(len(re.findall(r'\sblr?\s+x\d+', funcs.get(n, ''))) for n in reachable)
        body = funcs[root]
        assert indirect == len(re.findall(r'\sblr\s+x\d+', body)) == 4
        # IRQ_LEVEL_IDLE/ALL twice, VFP idle/default, DSI_LFR_SET.
        expected = [18, 18, 19, 54] if action == 'enter' else [17, 17, 20, 54]
        assert [int(n, 16) for n in re.findall(r'mov\s+w2, #0x(\w+)', body)] == expected
        for site in re.split(r'\sblr\s+x\d+', body)[:-1]:
            assert re.search(r'movk\s+w17, #0x9276\s*.*?movk\s+w17, #0xac8d, lsl #16'
                             r'.*?cmp\s+w16, w17.*?brk', site, re.S)
        print('PASS', root, len(reachable), 'directly reachable symbols, no teardown,',
              indirect, 'kCFI io_cmd calls', expected, 'six matching component handlers')


if __name__ == '__main__':
    for arg in sys.argv[1:]:
        directory = Path(arg)
        print(directory)
        thermal(directory / 'chopin_thermal.ko')
        display(directory / 'chopin_drm.ko')
