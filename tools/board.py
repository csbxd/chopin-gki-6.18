"""Kleaf staging of the bring-up drivers. Requires a clean common/ tree."""
from contextlib import contextmanager
from pathlib import Path
import subprocess
import os

@contextmanager
def stage_board(common):
    clocks = common / 'drivers/clk/mediatek'
    driver = clocks / 'clk-chopin.c'
    debug = common / 'drivers/interconnect/debugfs-client.c'
    config = clocks / 'Kconfig'
    make = clocks / 'Makefile'
    pristine = {f: f.read_bytes() for f in (config, make, debug)}
    source = Path(__file__).resolve().parents[1] / 'chopin/clk-chopin.c'
    with driver.open('xb') as target:
        target.write(source.read_bytes())
        if os.getenv("VARIANT") == "trial":
            target.write(b"\n")
            target.write((source.parent / "trial.c").read_bytes())
    patches = [source.parents[1] / "patches" / name for name in ("phy-chopin.patch","chopin-udc-name.patch","mitee-static.patch")]
    if os.getenv("VARIANT") == "trial":
        patches.append(source.parents[1] / "patches/tee-progress.patch")
    bridge = common / "drivers/ufs/core/ufs-mitee-readonly.h"
    staged = False
    active = False
    try:
        if os.getenv("VARIANT") in ("chopin", "trial"):
            with bridge.open('xb') as target:
                staged = True
                body = (source.parent / bridge.name).read_text()
                if os.getenv("VARIANT") == "chopin":
                    body = body.replace("pr_info_ratelimited", "pr_debug_ratelimited")
                target.write(body.encode())
            patches.append(source.parents[1] / "patches/ufs-mitee.patch")
        subprocess.run(["git","apply",*patches], cwd=common,check=True)
        active = True
        with config.open('a') as f:
            print("""
config COMMON_CLK_CHOPIN
	bool "MT6893 UFS and USB gates for chopin"
	depends on ARCH_MEDIATEK
	select COMMON_CLK_MEDIATEK""", file=f)
        with make.open('a') as f:
            print("\nobj-$(CONFIG_COMMON_CLK_CHOPIN) += clk-chopin.o", file=f)
        # Android's read-only debugfs rejects the optional writable test client.
        debug.write_text(debug.read_text().replace(
            '#define INTERCONNECT_ALLOW_WRITE_DEBUGFS\n', ''))
        yield
    finally:
        for f, data in pristine.items():
            f.write_bytes(data)
        driver.unlink()
        if staged:
            bridge.unlink()
        if active:
            subprocess.run(["git","apply","-R",*patches],cwd=common,check=True)
