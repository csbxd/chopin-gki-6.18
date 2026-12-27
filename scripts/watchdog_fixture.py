#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-only
"""Check retained watchdog evidence only against its exact arm64 Image."""
import gzip
import re
import sys
from pathlib import Path


def verify(image, logs):
    for offset, expected in (
        (0x1cd4028, '55844122b9649def318289eab05deb425ed32e47'),
        (0x278d28 + 0x17c, '4bfddf880bff0737'),  # ldar w11,[x10] / tbnz
        (0xf6aac + 0x174, '49fddf88e9fe0737'),   # ldar w9,[x10] / tbnz
    ):
        if image[offset:offset+len(expected)//2] != bytes.fromhex(expected):
            raise ValueError(f'build ID or instruction mismatch at {offset:#x}')
    for text, expected in zip(logs, [['6'], ['2', '6']], strict=True):
        assert re.findall(r'hard LOCKUP on cpu (\d+)', text) == expected
        assert re.findall(r'Sending NMI from CPU \d+ to CPUs (\d+):', text)[0] == expected[0]
    sync = set()
    pre_send = set()
    for segment in logs[1].split('watchdog: BUG: soft lockup - CPU#')[1:]:
        cpu = int(segment.split()[0])
        stack = segment.split('Call trace:')[0]
        if 'pc : smp_call_function_many+0x17c/0x394' in stack:
            regs = re.search(r'x11: (\w+) x10: (\w+) x9 : (\w+)', stack)
            assert int(regs[1], 16) == 0x11 and int(regs[3], 16) == 2
            sync.add((cpu, regs[2]))
        if 'pc : smp_call_function_single+0x174/0x1cc' in stack:
            assert re.search(r'x3 : 0{16}', stack) and re.search(r'x9 : 0{15}1', stack)
            pre_send.add(cpu)
    assert len(sync) == 2 and {cpu for cpu, _ in sync} == {1, 5}
    assert len({ptr for _, ptr in sync}) == 2 and pre_send == {7}


if __name__ == '__main__':
    a = bytearray(gzip.open(sys.argv[1]).read())
    texts = [(Path(sys.argv[2]) / name).read_text(errors='replace')
             for name in ('console-ramoops-0.log', 'dmesg_clean_now.log')]
    verify(a, texts)
    for off in (0x1cd4028, 0x278ea4, 0xf6c20):
        a[off] ^= 1
        try:
            verify(a, texts)
        except ValueError:
            pass
        else:
            raise AssertionError('accepted wrong build or instruction')
        a[off] ^= 1
    print('PASS watchdog_fixture: [6], [2,6], two synchronous CPU2 waits, CPU7 pre-send, 3 negatives')
