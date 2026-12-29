#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-only
"""Differential tests against a local, trusted 4.14 MT6893 kernel checkout."""
from pathlib import Path
from tempfile import TemporaryDirectory
import argparse
import random
import re
import subprocess

ROOT = Path(__file__).resolve().parents[1]
HW = ROOT / "drivers/rust/hw/src"


def check_gates(drivers):
    text = (drivers / "clk/mediatek/clk-mt6885.c").read_text()
    text = re.sub(r"/\*.*?\*/", "", text, flags=re.S)
    legacy = {}
    for name, parent, bank, bit in re.findall(
            r'GATE\(\w+,\s*"([^"]+)",\s*"([^"]+)",\s*'
            r'infracfg_ao_module_sw_cg_(\d)_regs,\s*(\d+),', text):
        legacy[bank, bit] = (name, parent)
    aliases = {"f26m_sel": "clk26m", "infracfg_ao_ap_dma_pseudo_cg": "chopin_apdma_ps"}
    current = (HW / "clk.rs").read_text()
    checked = set()
    for bank, name, parent, bit in re.findall(
            r'^    (?:guarded\()?(b\d|apdma)\(c"([^"]+)", (None|Some\(c"[^"]+"\)), (\d+)\)',
            current, re.M):
        key = ("4" if bank == "apdma" else bank[1], bit)
        ref, expected = legacy[key]
        expected = aliases.get(expected, expected)
        assert key not in checked and parent == f'Some(c"{expected}")', (ref, name, parent, expected)
        checked.add(key)
    assert len(checked) == 31
    print("PASS 31 infrastructure clock votes matched by register bank and bit")


def check_filter(drivers, tmp):
    text = (drivers / "misc/mediatek/sensor/2.0/mtk_nanohub/mtk_nanohub.c").read_text()
    source = text[text.index("static inline uint64_t arch_counter_to_ns"):
                  text.index("static uint64_t get_filter_output")]
    c = r'''
#include <stdint.h>
#include <stdio.h>
typedef int64_t atomic64_t;
#define atomic64_set(x,y) (*(x)=(y))
#define div_s64(x,y) ((x)/(y))
#define unlikely(x) (x)
#define pr_err(...) ((void)0)
''' + source + r'''
int main(void) {
    unsigned long long now, stamp, ticks;
    while (scanf("%llu %llu %llu",&now,&stamp,&ticks)==3) {
        moving_average_filter(&moving_average_algo, now, stamp + arch_counter_to_ns(ticks));
        printf("%lld\n", (long long)moving_average_algo.output);
    }
}
'''
    rust = '''
#![allow(dead_code)]
#[path="HW/hw_traits.rs"] mod hw_traits;
#[path="HW/scp.rs"] mod scp;
fn main() {
    // The Linux wrapper allocates Hub in zeroed storage. All fields are
    // integers, booleans or arrays of these types.
    let mut hub: scp::Hub = unsafe { std::mem::zeroed() };
    let mut p = [0u8; 112];
    p[2] = 1;
    for line in std::io::stdin().lines() {
        let a: Vec<u64> = line.unwrap().split_whitespace().map(|n| n.parse().unwrap()).collect();
        p[16..24].copy_from_slice(&a[1].to_le_bytes());
        hub.clock(&p, 32, a[1], a[0] as i64, a[2]);
        println!("{}", hub.offset);
    }
}
'''.replace("HW/", str(HW) + "/")
    subprocess.run(["cc", "-O2", "-x", "c", "-", "-o", tmp/"ref"], input=c, text=True, check=True)
    subprocess.run(["rustc", "--edition=2021", "-", "-o", tmp/"current"],
                   input=rust, text=True, check=True)
    rng = random.Random(42)
    now = 120_000_000_000
    rows = []
    for i in range(16384):
        now += rng.choice([1, 9_999_999, 10_000_000, 10_000_001, 30_000_000, 200_000_000]) \
            if i % 500 else 10_000_000_001
        ticks = rng.randrange(13_000_001)
        stamp = now - ticks*1000//13 + rng.randrange(-3_000_000, 3_000_001)
        rows.append(f"{now} {stamp} {ticks}\n")
    data = "".join(rows).encode()
    ref, actual = [subprocess.check_output([tmp/x], input=data).splitlines()
                   for x in ["ref", "current"]]
    assert len(ref) == len(actual) == len(rows)
    for i, (x, y) in enumerate(zip(ref, actual)):
        assert x == y, (i, rows[i], x, y)
    print("PASS 16384 NanoHub clock offsets including timeouts and 10 ms boundaries")


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("legacy", type=Path, help="trusted Linux 4.14 kernel source root")
    root = parser.parse_args().legacy / "drivers"
    check_gates(root)
    with TemporaryDirectory() as directory:
        check_filter(root, Path(directory))
