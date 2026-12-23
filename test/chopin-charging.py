"""Compile K10A policy helpers against a simulated BMS and thermal device.

Runs on the host. Does not talk to a phone or send power-delivery requests.
"""

from pathlib import Path
import os
import subprocess
import tempfile

root = Path(__file__).resolve().parents[1]
pmu = (root / "chopin/chopin-pmu.c").read_text()
battery = (root / "chopin/battery.c").read_text()


def between(source, start, end):
    i = source.index(start)
    return source[i:source.index(end, i)]


# Use the production state, limits, decision functions and cooling callbacks.
helpers = [
    "struct k10a_torch {",
    between(pmu, "enum { PPS_IDLE", "u8 duty[2]"),
    "bool dual; };",
    between(pmu, "#define PPS_STEP_MV", "static bool pps_capable("),
    between(pmu, "static int pps_current_limit(", "static bool pps_paused("),
    between(pmu, "static int chopin_jeita(", "static void chg_apply_policy("),
    between(battery, "#define CHOPIN_COOLING_MAX", "static const struct thermal_cooling_device_ops charge_cooling_ops"),
]

with tempfile.TemporaryDirectory() as td:
    path = Path(td)
    (path / "charging-functions.h").write_text("\n".join(helpers))
    exe = path / "test-charging"
    subprocess.run([
        os.environ.get("CC", "cc"), "-std=gnu11", "-O2", "-Wall", "-Werror",
        "-I", td, str(root / "test/chopin-charging.c"), "-o", str(exe),
    ], check=True)
    subprocess.run([str(exe)], check=True)
