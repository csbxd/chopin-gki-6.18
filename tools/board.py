"""Kleaf staging of the bring-up drivers. Requires a clean common/ tree."""
from contextlib import contextmanager
from pathlib import Path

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
    try:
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
