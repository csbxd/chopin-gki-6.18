"""Kleaf staging of the bring-up drivers. Requires a clean common/ tree."""
from contextlib import contextmanager
from pathlib import Path
import subprocess
import os

@contextmanager
def stage_board(common):
    clocks = common / 'drivers/clk/mediatek'
    fw = common / "drivers/firmware"
    fb = fw / "chopin-bootfb.c"
    disp_bus = common / "include/linux/chopin-disp-bus.h"
    fw_make = fw / "Makefile"
    battery = common / "drivers/power/supply/chopin-battery.c"
    touch = common / 'drivers/input/touchscreen/chopin-touch.c'
    idle = common / 'drivers/cpuidle/chopin-idle.c'
    idle_make = idle.parent / 'Makefile'
    idle_created = False
    session = fw / 'chopin-session.c'
    session_created = False
    touch_make = touch.parent / 'Makefile'
    touch_created = False
    frame = touch.parent / 'chopin-touch-frame.h'
    frame_created = False
    battery_make = battery.parent / "Makefile"
    driver = clocks / 'clk-chopin.c'
    debug = common / 'drivers/interconnect/debugfs-client.c'
    config = clocks / 'Kconfig'
    make = clocks / 'Makefile'
    pristine = {f: f.read_bytes() for f in (config, make, debug, fw_make, battery_make, touch_make, idle_make)}
    source = Path(__file__).resolve().parents[1] / 'chopin/clk-chopin.c'
    with driver.open('xb') as target:
        target.write(source.read_bytes())
        if os.getenv("VARIANT") == "trial":
            target.write(b"\n")
            target.write((source.parent / "trial.c").read_bytes())
    patches = [source.parents[1] / "patches" / name for name in ("chopin-usb-sleep.patch","chopin-media-irq.patch","chopin-rtc.patch","chopin-spi.patch","chopin-keys.patch","chopin-ufs-fix.patch","chopin-tcpm-psy.patch","f2fs-shutdown.patch","mt6893-lvts.patch","bootfb.patch","phy-chopin.patch","chopin-udc-name.patch","mitee-static.patch")]
    modular = os.getenv('CHOPIN_GUESTS') == 'layout'
    obj = 'obj-m' if modular else 'obj-$(CONFIG_COMMON_CLK_CHOPIN)'
    if modular:
        # Android selects the real controller name in its private vendor overlay.
        patches = [patch for patch in patches if patch.name != "chopin-udc-name.patch"]
        if os.getenv('CHOPIN_CAM_MM') == '1':
            patches.append(source.parents[1] / 'patches/chopin-m4u.patch')
    if os.getenv("VARIANT") == "trial":
        patches.append(source.parents[1] / "patches/tee-progress.patch")
    bridge = common / "drivers/ufs/core/ufs-mitee-readonly.h"
    staged = False
    active = False
    fb_created = False
    bus_created = False
    battery_created = False
    bl_remap = battery.parent / 'chopin-bl-remap.h'
    bl_remap_created = False
    usb_created = False
    usb_detect = battery.parent / 'chopin-usb-detect.c'
    try:
        with idle.open('xb') as target:
            idle_created = True
            target.write((source.parent / idle.name).read_bytes())
        with idle_make.open('a') as target:
            print(f"\n{obj} += chopin-idle.o", file=target)
        with touch.open('xb') as target:
            touch_created = True
            target.write((source.parent / touch.name).read_bytes())
        with frame.open('xb') as target:
            frame_created = True
            target.write((source.parent / frame.name).read_bytes())
        with touch_make.open('a') as target:
            print(f"\n{obj} += chopin-touch.o", file=target)
        with battery.open('xb') as target:
            battery_created = True
            target.write((source.parent / "battery.c").read_bytes())
        with bl_remap.open('xb') as target:
            bl_remap_created = True
            target.write((source.parent / bl_remap.name).read_bytes())
        with usb_detect.open('xb') as target:
            usb_created = True
            target.write((source.parent / 'usb-detect.c').read_bytes())
        with battery_make.open('a') as target:
            print(f"\n{obj} += chopin-battery.o chopin-usb-detect.o", file=target)
        with session.open('xb') as target:
            session_created = True
            target.write((source.parent / session.name).read_bytes())
        with disp_bus.open('xb') as target:
            bus_created = True
            target.write((source.parent / disp_bus.name).read_bytes())
        with fb.open('xb') as target:
            fb_created = True
            target.write((source.parent / "bootfb.c").read_bytes())
        with fw_make.open('a') as target:
            print(f"\nobj-$(CONFIG_COMMON_CLK_CHOPIN) += chopin-bootfb.o\n{obj} += chopin-session.o", file=target)
            if os.getenv("CHOPIN_UNSAFE_NO_THERMAL_LIMIT") == "1":
                print("CFLAGS_chopin-session.o += -DCHOPIN_UNSAFE_NO_THERMAL_LIMIT=1", file=target)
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
        split_clocks = modular and os.getenv('CHOPIN_CCF') == '1'
        with config.open('a') as f:
            print(f"""
config COMMON_CLK_CHOPIN
	bool "MT6893 UFS, USB and LVTS gates for chopin"
	depends on ARCH_MEDIATEK
	select COMMON_CLK_MEDIATEK{' if m' if split_clocks else ''}""", file=f)
        if split_clocks:
            # clk-mtk calls into gate/mux, both of which call back into
            # clk-mtk. Keep this graph in one board module.
            sources='clk-mtk.o clk-pll.o clk-gate.o clk-apmixed.o clk-cpumux.o reset.o clk-mux.o'
            prefix='obj-$(CONFIG_COMMON_CLK_MEDIATEK) += '
            makefile=make.read_text()
            if makefile.count(prefix+sources)!=1:
                raise ValueError('unexpected MediaTek clock Makefile')
            make.write_text(makefile.replace(prefix+sources,prefix+'chopin-ccf.o\nchopin-ccf-y := '+sources))
        with make.open('a') as f:
            print(f"\n{obj} += clk-chopin.o", file=f)
        # Android's read-only debugfs rejects the optional writable test client.
        debug.write_text(debug.read_text().replace(
            '#define INTERCONNECT_ALLOW_WRITE_DEBUGFS\n', ''))
        yield
    finally:
        for f, data in pristine.items():
            f.write_bytes(data)
        driver.unlink()
        if idle_created:
            idle.unlink()
        if frame_created:
            frame.unlink()
        if touch_created:
            touch.unlink()
        if usb_created:
            usb_detect.unlink()
        if battery_created:
            battery.unlink()
        if bl_remap_created:
            bl_remap.unlink()
        if session_created:
            session.unlink()
        if fb_created:
            fb.unlink()
        if bus_created:
            disp_bus.unlink()
        if staged:
            bridge.unlink()
        if active:
            subprocess.run(["git","apply","-R",*patches],cwd=common,check=True)
