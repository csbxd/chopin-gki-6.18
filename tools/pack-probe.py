"""Package a local 8 GiB chopin-only diagnostic. Never distributes LK or DT data."""
import argparse
import gzip
import hashlib
import os
from pathlib import Path
import re
import shlex
import struct
import subprocess
import sys
import tempfile


def run(*args):
    return subprocess.check_output(args, text=True).strip()


def require(condition, message):
    if not condition:
        raise SystemExit(message)


def get(dtb, node, prop, fmt="s"):
    return run("fdtget", "-t", fmt, dtb, node, prop)


def prop(args, name):
    return args[args.index("--" + name) + 1]


def corner_patterns(directory):
    """Extract only the two pinned K10A byte arrays from a local Xiaomi tree."""
    data = {}
    for side, count, header, digest in (
        ('left', 2099, '7274c5fbe1ced4f3d60600061e7ee107ea90f98d7c59ee6cd0d384c0e2665184',
         '745c4356e3fcf92b8a8432fd3762411d0e0e7f4392d81136197a6579a8b84860'),
        ('right', 3388, 'dc1a47eeadd492347c74068b1bc8ed7c13a531ab41bca187b75f736957726b85',
         'c20961a0de253cac25213a92419e6382e89256d0dca33f783d47d09c2021698f')):
        content = (directory/f'mtk_data_hw_roundedpattern_k10a_{side[0]}.h').read_bytes()
        require(hashlib.sha256(content).hexdigest() == header, 'unexpected K10A corner source')
        array = content.decode().split(f'top_rc_pattern_{side[0]}[] = {{')[1].split('}')[0]
        value = bytes(int(x, 16) for x in re.findall(r'0x[0-9a-fA-F]+', array))
        require(len(value) == count and hashlib.sha256(value).hexdigest() == digest,
                'unexpected K10A corner payload')
        data['xiaomi,chopin-corner-'+side] = value
    return data


def main():
    os.umask(0o077)
    p = argparse.ArgumentParser()
    p.add_argument("kernel", type=Path, help="Kleaf Image.gz")
    p.add_argument("--slot", choices=("a","b"), required=True, help="Template and DTBO slot")
    p.add_argument("--host", type=Path, default=Path("local/host"))
    p.add_argument("--dir", type=Path, default=Path("local/diagnostic"))
    p.add_argument("--mode", choices=("nvhe", "protected"), default="nvhe")
    p.add_argument("--ramdisk", type=Path, default=Path("local/probe.cpio.gz"))
    p.add_argument("--io", action="store_true", help="Use the board build with UFS and USB gates")
    p.add_argument("--mitee", action="store_true", help="chopin static MiTEE test variant")
    p.add_argument("--trial-watchdog", action="store_true", help="bounded boot watchdog handoff")
    p.add_argument("--vm-session", action="store_true", help="require guarded KVM host handoff")
    p.add_argument("--rpmb-readonly", action="store_true",
                   help="test the MiTEE supplicant read-only transport")
    p.add_argument("--bootfb",action="store_true",help="use the measured LK scanout on 8 GiB units")
    p.add_argument("--lvts", action="store_true", help="enable MT6893 AP/MCU thermal zones")
    p.add_argument("--power-key", action="store_true", help="test firmware MT6359 key handoff")
    p.add_argument("--gauge", action="store_true", help="enable read-only I2C0 fuel gauge")
    p.add_argument("--touch", action="store_true", help="opt in to CSOT K10A SPI0 touch")
    p.add_argument("--rtc", action="store_true", help="MT6359 alarm with short suspend watchdog")
    p.add_argument("--idle-wfi", action="store_true", help="arm64 WFI and per-CPU tick freeze")
    p.add_argument("--scanout-check", action="store_true", help="sample the LK dual display path")
    p.add_argument("--present", action="store_true", help="use K10A scan-synchronous buffers")
    p.add_argument("--native-drm", action="store_true", help="use native MT6893 MediaTek DRM + K10A panel")
    p.add_argument("--display-hz", type=int, choices=(60,90,120), default=60)
    p.add_argument("--cpu-observe",action="store_true",help="read MT6891 CPU clock and voltage state")
    p.add_argument("--light-check", action="store_true", help="read K10A backlight status over I2C6")
    p.add_argument("--light-control", action="store_true",
                   help="offer bounded LM36273 LED control in a monitored Android trial")
    p.add_argument("--rdma-qos", action="store_true", help="MT6893 direct-link display request policy")
    bus_modes = {"observe": 1, "larb": 2}
    p.add_argument("--display-bus", choices=bus_modes, help="isolate MT6893 display bus handoff")
    p.add_argument("--links", action="store_true", help="sample MT6885 display path handshakes")
    p.add_argument("--mask-relay", action="store_true", help="bypass unowned DRAM corner masks")
    p.add_argument("--corner-patterns", type=Path, help="local K10A pattern header directory")
    p.add_argument("--video-once", action="store_true", help="bounded post-stall video restart")
    p.add_argument("--usb-detect", action="store_true", help="monitor the MT6359 external supply input")
    p.add_argument("--wlan", action="store_true", help="opt in to guarded MT6893 Gen4m Wi-Fi")
    p.add_argument("--first-stage-modules", action="store_true", help="verify separately packaged drivers")
    p.add_argument("--rom", action="store_true", help="K10A volume keys and opt-in G77")
    p.add_argument("--btif", action="store_true", help="Android MT6893 Bluetooth character device")
    p.add_argument("--audio", action="store_true", help="K10A I2S3 and dual CS35L41")
    p.add_argument("--st21", action="store_true", help="K10A ST NFC on IIC7")
    p.add_argument("--haptic", action="store_true", help="AW8697 RAM haptics on the IIC9 AP channel")
    p.add_argument("--mic", action="store_true", help="add the MT6359 DCC mic and UL1")
    p.add_argument("--scp", action="store_true", help="inspect the K10A SCP handoff")
    p.add_argument("--pmu", action="store_true", help="MT6360 status over IIC5")
    p.add_argument("--goodix", action="store_true", help="K10A side fingerprint controls for the original vendor HAL")
    p.add_argument("--camera-id", action="store_true", help="K10A camera sensor identity and power test")
    p.add_argument("--camera-memory", action="store_true", help="MT6893 camera DMA through both M4Us")
    p.add_argument("--torch", action="store_true", help="enable MT6360 dual-channel torch and flash strobe")
    p.add_argument("--hf", action="store_true", help="activate the Android sensor interface")
    p.add_argument("--unsafe-no-thermal-limit", action="store_true",
                   help="DANGEROUS: omit LVTS critical shutdown trips in DTB")
    a = p.parse_args()
    require(not a.rpmb_readonly or a.mitee, "read-only profile requires MiTEE")
    require(not a.trial_watchdog or a.mitee, "watchdog experiment requires the trial profile")
    board = Path(__file__).resolve().parents[1] / "chopin"
    mk = a.host / "system/tools/mkbootimg"
    avb = (sys.executable, a.host / "external/avb/avbtool.py")
    signing_key = a.host / "avb-test.pem"
    a.dir.mkdir(parents=True, exist_ok=True)
    img = a.dir / "boot.img"
    phone = Path("local/phone")
    live = phone / "live.dtb"
    require(get(live, "/", "model") == "MT6891Z/CZA", "unexpected board")
    require(get(live, "/memory", "reg", "x") == "0 40000000 2 0", "RAM mismatch")
    require(get(live, "/reserved-memory/mblock-15-pstore", "reg", "x") ==
            "0 48090000 0 e0000", "pstore mismatch")
    raw = gzip.decompress(a.kernel.read_bytes())
    if a.io:
        ram = gzip.decompress(a.ramdisk.read_bytes())
        if not a.native_drm:
            require((b"/sys/firmware/chopin_session" in ram) == a.vm_session and
                    (b"reboot_on_failure reboot,host-watchdog\n" in ram) == a.vm_session,
                    "session does not match init and watchdog")
    drivers = raw
    if a.first_stage_modules:
        require(a.vm_session and a.io, "need a matching supervised first stage")
        from first_stage_modules import confirm
        drivers += confirm(ram, a.kernel.parent)
    if a.wlan:
        require(a.vm_session and a.power_key and b"xiaomi,chopin-wlan-rails-only" in drivers
                and b"xiaomi,chopin-wlan\x00" in drivers and b"MT6893-CONSYS: probe done" in drivers,
                "need session build with integrated WLAN and MT6359 supplies")
    require(a.st21 == (b"xiaomi,chopin-st21nfc" in drivers), "ST21 DT/module mismatch")
    require(a.scp == (b"xiaomi,chopin-scp\0" in drivers), "SCP DT/module mismatch")
    if a.hf:
        require(a.scp and b"xiaomi,android-sensors" in drivers and b"hf_manager\0" in drivers,
                "missing HF transport")
    require(a.pmu == (b"xiaomi,chopin-mt6360-observe" in drivers), "PMU DT/module mismatch")
    require(a.goodix == (b"xiaomi,chopin-goodix-controls" in drivers), "Goodix module profile")
    require(a.camera_id == (b"xiaomi,chopin-camera-id-v1" in drivers), "camera identification module")
    if a.camera_memory:
        require(a.camera_id and b"xiaomi,k10a-camera-mdp" in drivers and
                b"mediatek,mt6893-iommu-mm" in drivers and b"mediatek,mt6893-smi-larb" in drivers,
                "camera M4U provider and device profile")
    if a.camera_id:
        require(a.st21 and a.haptic and a.rom and a.vm_session and
                b"xiaomi,chopin-camera-io" in drivers and b"chopin_i2c8_wrap" in drivers,
                "sensor power and IIC module set")
    if a.goodix:
        require(a.pmu and a.audio and b'chopin_spi1' in drivers,'Goodix needs the matched SPI1 clock')
    if a.pmu:
        require(a.st21 and b"chopin_i2c5_wrap" in drivers, "missing IIC5 clock")
    if a.torch:
        require(a.pmu and b"xiaomi,k10a-low-torch" in drivers and b"chopin:torch" in drivers,
                "missing torch profile")
    if a.mic:
        require(a.audio and b"mt6359-snd-codec-aif1" in drivers and
                b"mtkaif_chosen_phase[0/1/2]" in drivers, "missing codec or calibration")
    require(a.haptic == (b"xiaomi,chopin-aw8697" in drivers), "AW8697 DT/module mismatch")
    if a.haptic:
        require(a.st21 and b"chopin-iic9-haptics" in drivers and b"chopin_i2c9_wrap" in drivers,
                "AW8697 requires both IIC gates and the AP channel")
    if a.st21:
        require(a.audio and b"chopin_i2c7_wrap" in drivers and b"mediatek,mt8192-i2c" in drivers,
                "IIC7 needs the matching transport and clocks")
    if a.audio:
        require(a.power_key and a.pmu and a.haptic and a.mic and a.hf and
                all(tag in drivers for tag in (b'mt6885mt6359\0', b'SCP_ULTRA_Playback\0',
                    b'elliptic0\0', b'elliptic1\0', b'audio_ipi\0', b'adsp_0\0', b'adsp_1\0',
                    b'accdet\0', b'usip\0')), "stock audio module or transport missing")
        require(a.btif and b"chopin-i2c6-speakers" in drivers and b"infra_ao_audio26m" in drivers,
                "missing speaker transport or gate")
    if a.btif:
        require(a.rom and b"stpbt\x00" in drivers and b"chopin_btif\x00" in drivers,
                "need Android BTIF transport")
        require(get(live,"/btif@1100c000","reg","x")==
                "0 1100c000 0 1000 0 11000d80 0 80 0 11000e00 0 80" and
                get(live,"/btif@1100c000","interrupts","x")=="0 9e 4 0 98 4 0 99 4",
                "unknown BTIF resources")
    if a.rom:
        require(a.first_stage_modules and a.wlan and b"xiaomi,chopin-keypad" in drivers and
                b"xiaomi,chopin-mfg-supplies" in drivers, "incomplete ROM profile")
        for node,field,wanted in [
            ("/kp@10010000","reg","0 10010000 0 1000"),
            ("/kp@10010000","interrupts","0 4a 1"),
            ("/mali@13000000","reg","0 13000000 0 4000"),
            ("/mali@13000000","interrupts","0 16a 4 0 16b 4 0 16c 4 0 16d 4 0 16e 4"),
            ("/g3d_config@13fbf000","reg","0 13fbf000 0 1000"),
            ("/scpsys@10001000","reg","0 10001000 0 1000 0 10006000 0 1000 0 10000000 0 1000"),
        ]:
            require(get(live,node,field,"x")==wanted, "unexpected hardware window "+node)
    if a.vm_session:
        require(a.io and a.mitee and a.rpmb_readonly and (a.corner_patterns or a.native_drm) and
                a.light_control and a.trial_watchdog and a.slot == 'a' and
                b"xiaomi,chopin-vm-session" in drivers and b"chopin-vm-host" in drivers and
                b"timeout_period 420\n" not in ram, "need a complete guarded session")
    patterns = {}
    if a.corner_patterns:
        require(a.links and not a.mask_relay and a.display_bus == "observe" and
                a.slot == 'a' and not a.video_once and b'xiaomi,chopin-corner-left' in drivers and
                b'corners owned=' in drivers, 'need independent corner buffer support')
        patterns = corner_patterns(a.corner_patterns)
    if a.mask_relay:
        require(a.links and a.display_bus == "observe" and not a.video_once and a.slot == 'a' and
                b'xiaomi,chopin-mask-relay' in drivers and b'mask applied=' in drivers,
                'need an independent supervised postmask experiment')
    if a.links:
        require(a.display_bus and b"xiaomi,chopin-links" in drivers and b"link dsc=" in drivers,
                "missing MT6885 link telemetry")
    if a.light_control:
        require(a.light_check and a.slot == "a" and a.trial_watchdog and not a.video_once and
                (a.native_drm or b"chopin-lab 480000000000" in gzip.decompress(a.ramdisk.read_bytes())) and
                b"xiaomi,chopin-light-control" in drivers and b"chopin brightness requested" in drivers,
                "need the monitored K10A brightness build")
    if a.video_once:
        require(a.display_bus == "observe" and a.slot == "a" and a.trial_watchdog
                and b"chopin-lab 480000000000" in gzip.decompress(a.ramdisk.read_bytes())
                and b"xiaomi,chopin-video-once" in drivers and b"chopin video retry" in drivers,
                "video restart needs independent observed Android extended trial")
    if a.display_bus:
        require(a.light_check and a.trial_watchdog and not a.rdma_qos and
                b"xiaomi,chopin-display-bus" in drivers and b"chopin bus readback" in drivers,
                "display bus tests require an independent supervised profile")
    if a.rdma_qos:
        require(a.light_check and b"xiaomi,chopin-rdma-qos" in drivers and
                b"chopin rdma QoS verified" in drivers, "need paired 2L direct-link support")
    if a.light_check:
        require((a.scanout_check or a.native_drm) and b"xiaomi,chopin-i2c6-observe" in drivers and
                b"xiaomi,chopin-iic-wrap-n" in drivers, "missing K10A backlight support")
    if a.scanout_check:
        require(a.idle_wfi and a.touch and a.bootfb and
                b"xiaomi,chopin-scanout-check" in drivers, "need a supervised K10A scanout build")
    if a.native_drm:
        require(not a.present and not a.bootfb and a.camera_memory and a.audio and a.haptic and
                b"chopin_drm" in drivers, "native DRM requires camera M4U, audio, haptic GCE, and chopin_drm.ko")
    require(a.present == (b"xiaomi,chopin-k10a-present\0" in drivers), "display DT/module mismatch")
    require(a.cpu_observe == (b"xiaomi,chopin-cpu-observe\0" in drivers),"CPU DT/module mismatch")
    if a.cpu_observe:
        require((a.present or a.native_drm) and a.vm_session and a.first_stage_modules,"need the monitored ROM")
    if a.display_hz != 60:
        require(a.present and b"xiaomi,k10a-hz\0" in drivers and
                a.slot == "a" and a.vm_session and not a.video_once and not a.rdma_qos,
                "refresh switch requires the K10A video-mode driver")
    if a.present:
        require(a.scanout_check and a.first_stage_modules and a.links and
                a.display_bus == "observe" and a.corner_patterns and
                b"xiaomi,chopin-fixed-scanout" in drivers, "need the K10A fixed framebuffer reservation")
    if a.idle_wfi:
        require(a.rtc and b"xiaomi,retain-usb2-s2idle" in drivers and
                b"xiaomi,chopin-idle-wfi" in drivers and
                b"chopin-wfi" in drivers, "need RTC and WFI profile")
    if a.rtc:
        require(a.usb_detect and a.trial_watchdog and a.slot == "a", "supervised RTC trial only")
        require(b"xiaomi,chopin-alarm-only" in drivers,
                "missing RTC alarm support")
        rtc = "/pwrap@10026000/mt6359-pmic/mt6359_rtc"
        require(get(live, rtc, "compatible") == "mediatek,mt6359-rtc" and
                get(live, rtc, "base", "x") == "580" and
                get(live, rtc, "interrupts", "x") == "40 0", "unexpected MT6359 RTC")
    if a.touch:
        require(a.usb_detect and a.io, "touch requires the supervised USB profile")
        require(b"xiaomi,chopin-touch-spi" in drivers and b"chopin-ts trim=" in drivers,
                "missing SPI0 or Novatek support")
        args = get(live, "/chosen", "bootargs").split()
        require("panel_name=dsi_k10a_42_02_0b_dsc_vdo" in args and
                any(x.startswith("mtk_drm.panel_opt=0x53,0x42,") for x in args),
                "panel does not match CSOT K10A")
    if a.usb_detect:
        require(a.gauge and a.io, "USB detection requires the supervised sink and battery profile")
        require(b"xiaomi,chopin-usb-detect" in drivers, "USB detection support missing")
        require(get(live, "/mt_charger", "compatible") == "mediatek,mt-charger",
                "unexpected charger platform")
    if a.gauge:
        require(a.power_key and a.lvts, "gauge requires the supervised power-key profile")
        iic = "/imp_iic_wrap_c@11008000"
        bus = "/i2c0@11015000"
        fg = bus + "/bq27z561@55"
        manager = "/battery"
        require(get(live, manager, "compatible") == "mediatek,bat_gm30", "unknown battery node")
        require(b"xiaomi,chopin-gauge-pio" in drivers and b"xiaomi,chopin-iic-wrap-c" in drivers,
                "gauge driver missing")
        require(get(live, bus, "compatible") == "mediatek,i2c", "unknown I2C0")
    if a.power_key:
        require(a.lvts, "power key test needs the supervised LVTS profile")
        wrapper = "/pwrap@10026000"
        pmic = wrapper + "/mt6359-pmic"
        key_node = pmic + "/keys"
        for tag in (b"xiaomi,chopin-pwrap", b"xiaomi,press-only-wakeup",
                    b"xiaomi,keep-long-press-reset", b"xiaomi,keep-pmic-irq-enables",
                    b"xiaomi,chopin-scp-eint12"):
            require(tag in drivers, "power key kernel support incomplete")
        require(get(live, wrapper, "compatible") == "mediatek,mt6885-pwrap" and
                get(live, pmic, "compatible") == "mediatek,mt6359-pmic", "unexpected PMIC")
        require(get(live, "/pinctrl", "compatible") == "mediatek,mt6885-pinctrl",
                "unexpected pin controller")
        handles = (get(live, "/pinctrl", "reg_bases", "x") + " " +
                   get(live, "/pinctrl", "reg_base_eint", "x")).split()
        banks = ["gpio@10005000", "iocfg_rm@11c20000", "iocfg_bm@11d10000", "iocfg_lm@11e20000",
                 "iocfg_lb@11e70000", "iocfg_rt@11ea0000", "iocfg_lt@11f20000",
                 "iocfg_tm@11f30000", "apirq@1000b000"]
        require(handles == [get(live, "/" + b, "phandle", "x") for b in banks], "bank order")
        windows = " ".join(get(live, "/" + b, "reg", "x") for b in banks)
    if a.lvts:
        import chopin_thermal
        require(a.io and a.trial_watchdog and a.slot == "a", "LVTS trial profile required")
        for domain in ("ap", "mcu"):
            require(("mediatek,mt6893-lvts-" + domain).encode() in drivers, "LVTS driver missing")
        require(get(live, "/therm_ctrl@1100b000", "interrupts", "x") == "0 a9 4 0 aa 4",
                "unexpected LVTS IRQs")
        require(len(get(live, "/chosen", "atag,devinfo", "x").split()) >= 209,
                "missing LVTS calibration")
    if a.bootfb:
        require(a.io and a.slot=="a", "expected verified LK slot")
        require(b"xiaomi,chopin-bootfb" in drivers, "missing scanout support")
        require(get(live,"/reserved-memory/mblock-17-framebuffer","reg","x") ==
                "0 78d20000 0 27e0000", "unrecognized framebuffer reservation")
        log = (phone / "lk-display.log").read_text(errors="replace")
        for half in (0,540):
            expected=f"off(x={half}, y=0), dst(0, 0, 540, 2400),pitch=4352,fmt=eBGRA8888, addr=7a10c000"
            require(any("layer=0" in l and expected in l for l in log.splitlines()),"LK scanout mismatch")
    if a.mitee:
        require(a.io and a.mode == "nvhe" and a.slot == "a", "use slot A, --io and nVHE")
        require(b"xiaomi,chopin-mitee" in drivers, "MiTEE not built")
        if b"chopin: single Android lab boot" not in drivers:
            require(a.trial_watchdog and a.rpmb_readonly,
                    "chopin development tests require bounded watchdog handoff and the read-only profile")
        require("androidboot.tee_type=1" in get(live,"/chosen","bootargs").split(),
                "unexpected firmware")
        require(get(live,"/reserved-memory/mblock-11-tee-shm","compatible") == "mediatek,tee-shm",
                "missing shared memory reservation")
    require(raw[56:60] == b"ARM\x64" and b"Linux version 6.18." in raw, "bad kernel")
    require(0x40080000 + max(len(raw), struct.unpack_from("<Q", raw, 16)[0])
            < 0x47c80000, "kernel overlaps DTB")
    limit = 21 * 1024 * 1024
    if a.bootfb:
        require("start: 0x51100000, sz: 0x4000000 map:0 name:ramdisk_addr_mb" in log,
                "LK did not report the expected ramdisk window")
        limit = 32 * 1024 * 1024
    if a.native_drm:
        limit = 48 * 1024 * 1024
    require(0 < a.ramdisk.stat().st_size < limit, "oversized diagnostic")
    if a.touch:
        fw = subprocess.check_output(
            ["cpio", "--quiet", "-i", "--to-stdout", "lib/firmware/novatek_nt36672c_k10a_fw02.bin"],
            input=gzip.decompress(a.ramdisk.read_bytes()))
        require(hashlib.sha256(fw).hexdigest() ==
                "110454a1badfb7ac2e434594465fdbc80342200e59580aabf2fb4faacf2bfdff",
                "missing or mismatched private touch firmware")
    with tempfile.TemporaryDirectory(dir=a.dir) as td:
        template = Path(td) / "boot.img"
        template.symlink_to((phone / f"boot_{a.slot}.img").resolve())
        run(*avb, "verify_image", "--image", template, "--key", signing_key)
        info = run(*avb, "info_image", "--image", template)
        rollback = re.search(r"Rollback Index:\s+(\d+)", info)[1]
        unpack = (sys.executable, mk/"unpack_bootimg.py", "--format", "mkbootimg")
        args = shlex.split(run(*unpack, "--boot_img", template, "--out", td))
        expected = dict(header_version=2, pagesize=2048, base=0,
                        kernel_offset=0x40080000, ramdisk_offset=0x51100000,
                        tags_offset=0x47c80000, dtb_offset=0x47c80000)
        for name, value in expected.items():
            require(int(prop(args, name), 0) == value, "wrong " + name)
        dtb = Path(prop(args, "dtb"))
        require(get(dtb, "/", "compatible") == "mediatek,MT6893", "wrong SoC")
        if a.io:
            io = Path(td) / "io.dtbo"
            merged_io = Path(td) / "io.dtb"
            run("dtc", "-@", "-I", "dts", "-O", "dtb", "-o", io, board / "io.dtso")
            overlays = [io]
            if a.display_bus:
                bus_file = Path(td)/"display-bus"
                bus_file.with_suffix(".dts").write_text(
                    "/dts-v1/; /plugin/; &{/} { xiaomi,chopin-display-bus = <" +
                    str(bus_modes[a.display_bus]) + ">; " +
                    ''.join(f"{key} = [{value.hex(' ')}]; " for key,value in patterns.items()) +
                    ("xiaomi,chopin-links; " if a.links else "") +
                    ("xiaomi,chopin-vm-session; " if a.vm_session else "") +
                    ("xiaomi,chopin-mask-relay; " if a.mask_relay else "") +
                    ("xiaomi,chopin-video-once; " if a.video_once else "") + "};\n")
                run("dtc", "-@", "-I", "dts", "-O", "dtb", "-o", bus_file.with_suffix(".dtbo"),
                    bus_file.with_suffix(".dts"))
                overlays.append(bus_file.with_suffix(".dtbo"))
            if a.rdma_qos:
                rdma = Path(td) / "rdma.dtbo"
                run("dtc", "-@", "-I", "dts", "-O", "dtb", "-o", rdma, board / "rdma.dtso")
                overlays.append(rdma)
            if a.light_check:
                light = Path(td) / "light.dtbo"
                run("dtc", "-@", "-I", "dts", "-O", "dtb", "-o", light, board / "light.dtso")
                overlays.append(light)
                if a.light_control:
                    led = Path(td)/"light-control"
                    led.with_suffix(".dts").write_text(
                        "/dts-v1/; /plugin/; &i2c6 { xiaomi,chopin-light-control; };\n")
                    run("dtc", "-@", "-I", "dts", "-O", "dtb", "-o", led.with_suffix(".dtbo"),
                        led.with_suffix(".dts"))
                    overlays.append(led.with_suffix(".dtbo"))
            if a.scanout_check:
                scan = Path(td) / "scan.dtbo"
                run("dtc", "-@", "-I", "dts", "-O", "dtb", "-o", scan, board / "scan.dtso")
                overlays.append(scan)
            if a.present:
                swap = Path(td) / "present.dtbo"
                run("dtc", "-@", "-I", "dts", "-O", "dtb", "-o", swap, board / "present.dtso")
                overlays.append(swap)
            if a.cpu_observe:
                observe = Path(td) / "cpu.dtbo"
                run("dtc","-@","-I","dts","-O","dtb","-o",observe,board/"cpu.dtso")
                overlays.append(observe)
            if a.idle_wfi:
                idle = Path(td) / "idle.dtbo"
                run("dtc", "-@", "-I", "dts", "-O", "dtb", "-o", idle, board / "idle.dtso")
                overlays.append(idle)
            if a.rtc:
                rtc_out = Path(td) / "rtc.dtbo"
                run("dtc", "-@", "-I", "dts", "-O", "dtb", "-o", rtc_out, board / "rtc.dtso")
                overlays.append(rtc_out)
            if a.touch:
                touch = Path(td) / "touch.dtbo"
                run("dtc", "-@", "-I", "dts", "-O", "dtb", "-o", touch, board / "touch.dtso")
                overlays.append(touch)
            if a.usb_detect:
                supply = Path(td) / "usb-detect.dtbo"
                run("dtc", "-@", "-I", "dts", "-O", "dtb", "-o", supply, board / "usb-detect.dtso")
                overlays.append(supply)
            if a.gauge:
                gauge = Path(td) / "gauge.dtbo"
                run("dtc", "-@", "-I", "dts", "-O", "dtb", "-o", gauge, board / "gauge.dtso")
                overlays.append(gauge)
            if a.power_key:
                keys = Path(td) / "keys.dtbo"
                run("dtc", "-@", "-Wno-reg_format", "-Wno-avoid_default_addr_size",
                    "-Wno-unit_address_vs_reg", "-I", "dts", "-O", "dtb", "-o",
                    keys, board / "keys.dtso")
                overlays.append(keys)
            if a.lvts:
                thermal = Path(td) / "thermal.dtso"
                thermal.write_text(chopin_thermal.overlay(rom_trips=a.cpu_observe,
                                                          no_thermal_limit=a.unsafe_no_thermal_limit))
                out = thermal.with_suffix(".dtbo")
                run("dtc", "-@", "-I", "dts", "-O", "dtb", "-o", out, thermal)
                overlays.append(out)
            if a.bootfb:
                fb = Path(td) / "bootfb.dtbo"
                run("dtc","-@", "-I","dts","-O","dtb","-o", fb,board / "bootfb.dtso")
                overlays.append(fb)
            if a.mitee:
                tee = Path(td) / "mitee.dtbo"
                run("dtc", "-@", "-I", "dts", "-O", "dtb", "-o", tee, board / "mitee.dtso")
                overlays.append(tee)
            if a.rpmb_readonly:
                require(b"xiaomi,chopin-mitee-readonly" in raw, "read transport not built")
                rpmb = Path(td) / "rpmb.dtbo"
                run("dtc","-@", "-I","dts","-O","dtb","-o", rpmb, board / "mitee-rpmb.dtso")
                overlays.append(rpmb)
            if a.trial_watchdog:
                watchdog = Path(td) / "watchdog.dtbo"
                run("dtc", "-@", "-I", "dts", "-O", "dtb", "-o", watchdog, board / "watchdog.dtso")
                overlays.append(watchdog)
            if a.wlan:
                radio = Path(td) / "wlan.dtbo"
                run("dtc", "-@", "-I", "dts", "-O", "dtb", "-o", radio, board / "wlan.dtso")
                overlays.append(radio)
            if a.rom:
                rom = Path(td) / "rom.dtbo"
                run("dtc", "-@", "-I", "dts", "-O", "dtb", "-o", rom, board / "rom.dtso")
                overlays.append(rom)
            if a.scp:
                cp = Path(td) / "scp.dtbo"
                run("dtc", "-@", "-I", "dts", "-O", "dtb", "-o", cp, board / "scp.dtso")
                overlays.append(cp)
            if a.hf:
                sensors = Path(td) / "sensors.dtbo"
                run("dtc", "-@", "-I", "dts", "-O", "dtb", "-o", sensors, board / "sensors.dtso")
                overlays.append(sensors)
            if a.pmu:
                pmu = Path(td) / "pmu.dtbo"
                run("dtc", "-@", "-I", "dts", "-O", "dtb", "-o", pmu, board / "pmu.dtso")
                overlays.append(pmu)
                irtx = Path(td) / "irtx.dtbo"
                run("dtc", "-@", "-I", "dts", "-O", "dtb", "-o", irtx, board / "irtx.dtso")
                overlays.append(irtx)
            if a.goodix:
                fp = Path(td) / "goodix.dtbo"
                run("dtc", "-@", "-I", "dts", "-O", "dtb", "-o", fp, board / "goodix.dtso")
                overlays.append(fp)
            if a.camera_id:
                camera = Path(td) / "camera.dtbo"
                run("dtc", "-@", "-I", "dts", "-O", "dtb", "-o", camera, board / "camera-id.dtso")
                overlays.append(camera)
                if a.camera_memory:
                    memory = Path(td) / "camera-memory.dtbo"
                    run("dtc", "-@", "-I", "dts", "-O", "dtb", "-o", memory, board / "camera-memory.dtso")
                    overlays.append(memory)
            if a.torch:
                led = Path(td) / "torch.dtbo"
                run("dtc", "-@", "-I", "dts", "-O", "dtb", "-o", led, board / "torch.dtso")
                overlays.append(led)
            if a.btif:
                bt = Path(td) / "bt.dtbo"
                run("dtc", "-@", "-I", "dts", "-O", "dtb", "-o", bt, board / "bt.dtso")
                overlays.append(bt)
            if a.audio:
                audio = Path(td) / "audio.dtbo"
                run("dtc", "-@", "-I", "dts", "-O", "dtb", "-o", audio, board / "audio.dtso")
                overlays.append(audio)
            if a.mic:
                mic = Path(td) / "mic.dtbo"
                run("dtc", "-@", "-I", "dts", "-O", "dtb", "-o", mic, board / "mic.dtso")
                overlays.append(mic)
            if a.st21:
                st21 = Path(td) / "st21.dtbo"
                run("dtc", "-@", "-I", "dts", "-O", "dtb", "-o", st21, board / "st21.dtso")
                overlays.append(st21)
            if a.haptic:
                motor = Path(td) / "haptic.dtbo"
                run("dtc", "-@", "-I", "dts", "-O", "dtb", "-o", motor, board / "haptic.dtso")
                overlays.append(motor)
            if a.native_drm:
                drm = Path(td) / "native-drm.dtbo"
                run("dtc", "-@", "-I", "dts", "-O", "dtb", "-o", drm, board / "native-drm.dtso")
                overlays.append(drm)
            if a.camera_memory and b"MDP using GCE-M mailbox" in drivers:
                require(b"chopin_gce2" in drivers and b"chopin_mdp_gce" in drivers,
                        "missing paired GCE-M clock or provider")
                mdp = Path(td) / "mdp-gce.dtbo"
                run("dtc", "-@", "-I", "dts", "-O", "dtb", "-o", mdp, board / "mdp-gce.dtso")
                overlays.append(mdp)
            run("fdtoverlay", "-i", dtb, "-o", merged_io, *overlays)
            if a.wlan:
                for prop_name in ("clocks", "clock-names"):
                    run("fdtput", "-d", merged_io, "/consys@18000000", prop_name)
            run("fdtput", "-d", merged_io, "/mtu3_0@11200000", "extcon")
            if a.power_key:
                # Firmware keeps these clocks as-is. Never reinterpret vendor IDs
                # as the small, unrelated gate numbers in the lab driver.
                for prop_name in ("clocks", "clock-names"):
                    run("fdtput", "-d", merged_io, wrapper, prop_name)
            if a.native_drm:
                # Strip driverless APUSYS clock/supply/iommu fw_devlink blockers
                # so chopin_apusys probes all 8 hardware units synchronously in
                # first-stage init (t=5s) without deferred_probe_timeout.
                for prop_name in ("clocks", "clock-names", "vcore-supply",
                                  "vmdla-supply", "vsram_apu-supply", "vvpu-supply"):
                    run("fdtput", "-d", merged_io, "/apusys_power", prop_name)
                for node in ("/m4u@19010000", "/m4u@19015000"):
                    for prop_name in ("clocks", "clock-names"):
                        run("fdtput", "-d", merged_io, node, prop_name)
                for node in ("/apusys_reviser@19021000", "/vpu_core0@19030000",
                             "/vpu_core1@19031000", "/vpu_core2@19032000"):
                    run("fdtput", "-d", merged_io, node, "iommus")
            if a.present:
                run("fdtput","-t","u",merged_io,"/chopin-present","xiaomi,k10a-hz",str(a.display_hz))
            args[args.index("--dtb")+1] = str(merged_io)
            dtb = merged_io
        # Test the actual overlay from the same slot, keeping LK's fixups intact.
        data = (phone / f"dtbo_{a.slot}.img").read_bytes()
        magic, size, hdr, entry, count, off = struct.unpack_from(">6I", data)
        require((magic,hdr,entry,count,off)==(0xd7b7ab1e,32,32,1,32), "unexpected DT table")
        length, start = struct.unpack_from(">2I", data, off)
        require(64 <= start < start+length <= size <= len(data), "DT table size")
        overlay = Path(td) / "board.dtbo"
        overlay.write_bytes(data[start:start+length])
        merged = Path(td) / "merged.dtb"
        run("fdtoverlay", "-i", dtb, "-o", merged, overlay)
        if a.wlan:
            from wlan_dt import verify_wifi
            for tree in (dtb, merged):
                verify_wifi(tree, live, get, require)
        require(("xiaomi,chopin-rdma-qos" in run("fdtget", "-p", merged, "/").split())
                == a.rdma_qos, "incorrect RDMA profile")
        if a.rom:
            for tree in (dtb,merged):
                gpu="/mali@13000000"
                require(get(tree,gpu,"compatible")=="mediatek,mt6893-mali" and
                        get(tree,gpu,"interrupt-names")=="job mmu gpu" and
                        get(tree,gpu,"interrupts","x")=="0 16c 4 0 16b 4 0 16a 4" and
                        get(tree,gpu,"interrupt-parent","x")==get(tree,"/interrupt-controller","phandle","x") and
                        get(tree,"/interrupt-controller","#interrupt-cells","u")=="3",
                        "unexpected graphics IRQ map")
                require(get(tree,"/kp@10010000","compatible")=="xiaomi,chopin-keypad",
                        "unexpected keypad device")
            # The button matrix comes from the factory DTBO, not the base DTB.
            for tree in (live,merged):
                require(get(tree,"/kp@10010000","mediatek,kpd-hw-init-map","u").split()[:2]==["115","114"] and
                        get(tree,"/kp@10010000","mediatek,kpd-key-debounce","u")=="1024",
                        "unexpected volume keys")
        if a.btif:
            bt_bus='/btif@1100c000'
            clock_node=get(merged,'/__symbols__','infracfg_ao')
            clock=get(merged,clock_node,'phandle','u')
            require(get(merged,bt_bus,'clocks','u')==f'{clock} 8 {clock} 10' and
                    get(merged,bt_bus,'clock-names')=='btifc apdmac' and
                    get(merged,bt_bus,'interrupts','x')==get(live,bt_bus,'interrupts','x') and
                    get(merged,bt_bus,'reg','x')==get(live,bt_bus,'reg','x') and
                    get(merged,'/bt@18000000','reg','x')==get(live,'/bt@18000000','reg','x'),
                    'BTIF clock, DMA or IRQ mismatch')
        if a.audio:
            from audio_board import verify_audio
            verify_audio(merged,live,get,require)
            bottom='/i2c6@11F01000/speaker-bus/amplifier@40'
            top='/i2c6@11F01000/speaker-bus/amplifier@42'
            switch='/i2c9@11CB1000/i2c-bus/et7480@42'
            common='/adsp_common@10800000'
            shared='/reserved-memory/reserve-memory-adsp_share'
            for tree in (dtb,merged):
                require(get(tree,'/sound','model')=='mt6885mt6359' and
                        get(tree,'/sound','compatible')=='mediatek,mt6885-mt6359-sound' and
                        get(tree,'/sound','mediatek,platform','u')==
                        get(tree,'/mt6885-afe-pcm@11210000','phandle','u'),
                        'wrong AFE or card')
                require(not {'sound-name-prefix','cirrus,tuning-has-prefix'}.intersection(
                            run('fdtget','-p',tree,bottom).split()) and
                        get(tree,top,'sound-name-prefix')=='RCV' and
                        'cirrus,tuning-has-prefix' in run('fdtget','-p',tree,top).split() and
                        get(tree,bottom,'switch-gpios','u').split()[1:]==['27','0'],
                        'CS35L41 tuning or receiver switch mismatch')
                require(get(tree,switch,'phandle','u')==
                        get(tree,'/chopin-iic5@11f00000/pmu@34/connector','mode-switch','u')==
                        get(tree,pmic+'/accdet','et7480-i2c-handle','u') and
                        get(tree,switch,'pinctrl-names')=='uart_enable uart_disable',
                        'analog accessory switch wiring')
                require(get(tree,common,'memory-region','u')==get(tree,shared,'phandle','u') and
                        get(tree,shared,'size','x')==get(live,shared,'size','x')=='0 5f0000' and
                        get(tree,common,'adsp-rsv-audio','x')==
                        get(live,common,'adsp-rsv-audio','x')=='1a0000' and
                        get(tree,common,'reg','x')==get(live,common,'reg','x'),
                        'ADSP memory or mailbox layout')
        if a.mic:
            from mic_board import verify_mic
            verify_mic(merged,live,get,require)
        if a.st21:
            from periph_board import verify_st21
            verify_st21(merged,live,get,require)
        if a.haptic:
            from periph_board import verify_haptics
            verify_haptics(merged,live,get,require)
        if a.scp:
            from periph_board import verify_scp
            verify_scp(merged,live,get,require)
            hub='/chopin-scp@10500000'
            require(('xiaomi,android-sensors' in run('fdtget','-p',merged,hub).split())==a.hf,
                    'wrong SCP mode')
            if a.hf:
                irq=get(live,'/scp@10700000','interrupts','u').split()
                require(get(merged,hub,'interrupts','u')==' '.join(irq[12:15]+irq[18:21])=='0 438 4 0 440 4'
                        and get(merged,hub,'interrupt-names')=='mbox2 mbox4'
                        and get(merged,hub,'interrupt-parent','u')==get(merged,'/interrupt-controller','phandle','u'),
                        'SCP received mailbox IRQ mismatch')
        if a.camera_id:
            from camera_board import verify_camera
            verify_camera(merged,live,get,require)
        if a.camera_memory:
            from camera_board import verify_memory
            verify_memory(merged,live,get,require,native_drm=a.native_drm)
            if b"MDP using GCE-M mailbox" in drivers:
                gce = "/gce_mbox_m@10318000"
                infra = get(merged,get(merged,"/__symbols__","infracfg_ao"),"phandle","u")
                channel = get(merged,gce,"phandle","u") + " 12 0 1"
                require(get(merged,gce,"status") == "okay" and
                        get(merged,gce,"clocks","u") == f"{infra} 30 {infra} 29" and
                        get(merged,gce,"interrupts","u") == "0 205 4" and
                        get(merged,"/chopin-camera-id","mboxes","u") == channel and
                        get(merged,"/chopin-camera-id","mbox-names") == "mdp",
                        "disabled or misrouted GCE-M on final camera tree")
        if a.pmu:
            from periph_board import verify_pmu
            verify_pmu(merged,live,get,require)
            if a.goodix:
                from periph_board import verify_goodix
                verify_goodix(merged,live,get,require)
            torch_props=run('fdtget','-p',merged,'/chopin-iic5@11f00000/pmu@34').split()
            require(('xiaomi,k10a-low-torch' in torch_props)==a.torch,'torch mode mismatch')
            if a.torch:
                require(get(live,'/mt6360_pmu_dts/fled','fled1_tor_cur','u')=='37500',
                        'K10A FLED1 current mismatch')
        bus_prop = "xiaomi,chopin-display-bus"
        names = run("fdtget", "-p", merged, "/").split()
        require(("xiaomi,chopin-vm-session" in names) == a.vm_session, "session DT mismatch")
        require({k for k in names if k.startswith('xiaomi,chopin-corner-')} == set(patterns),
                "wrong set of corner patterns")
        for prop_name,value in patterns.items():
            require(bytes(int(x,16) for x in get(merged, '/', prop_name, 'bx').split()) == value,
                    "changed corner data in merged device tree")
        require(("xiaomi,chopin-mask-relay" in run("fdtget", "-p", merged, "/").split())
                == a.mask_relay, "unexpected postmask handoff")
        require(("xiaomi,chopin-links" in run("fdtget", "-p", merged, "/").split()) == a.links,
                "unexpected link telemetry profile")
        if a.links:
            for tree in live, merged:
                for j in range(2):
                    node = f'/disp_postmask@14{j}0d000'
                    if patterns:
                        port = get(tree, node, "iommus", "u").split()
                        require(len(port) == 2 and port[1] == str(j*32) and
                                get(tree, node, "mediatek,larb", "u") ==
                                get(tree, f"/smi_larb{j}@1411{8+j}000", "phandle", "u"),
                                'unknown corner memory port')
                    require(get(tree, node, 'reg', 'x') == f'0 14{j}0d000 0 1000' and
                            get(tree, node, 'compatible').split() ==
                            [f'mediatek,disp_postmask{j}', 'mediatek,mt6885-disp-postmask'],
                            'unrecognized postmask path')
                for block, addr, comp in (("dsc_wrap", "14124000", "dsc"),
                                          ("mutex", "14117000", "mutex")):
                    path = f"/disp_{block}@{addr}"
                    require(get(tree, path, "reg", "x") == f"0 {addr} 0 1000" and
                            f"mediatek,mt6885-disp-{comp}" in get(tree, path, "compatible").split(),
                            "unexpected display pipeline")
        require(("xiaomi,chopin-video-once" in run("fdtget", "-p", merged, "/").split())
                == a.video_once, "incorrect video restart profile")
        require((bus_prop in run("fdtget", "-p", merged, "/").split()) ==
                bool(a.display_bus), "incorrect bus profile")
        if a.display_bus:
            require(get(merged, "/", bus_prop, "u") == str(bus_modes[a.display_bus]),
                    "wrong bus mode")
            for tree in live, merged:
                for pipe in range(2):
                    index = 1-pipe
                    node = f"/disp_ovl@14{pipe}01000"
                    larb = f"/smi_larb{index}@1411{8+index}000"
                    ports = get(tree, node, "iommus", "u").split()
                    require(get(tree, larb, "compatible").split() ==
                            [f"mediatek,smi_larb{index}", "mediatek,smi_larb"] and
                            get(tree, larb, "reg", "x") == f"0 1411{8+index}000 0 1000" and
                            get(tree, larb, "mediatek,larb-id", "u") == str(index) and
                            get(tree, node, "mediatek,larb", "u") == get(tree, larb, "phandle", "u")
                            and get(tree, node, "mediatek,smi-id", "u") == str(index) and
                            len(ports) == 4 and ports[0] == ports[2] and
                            ports[1::2] == [str(32*index+p) for p in (6, 3)],
                            "unrecognized MT6893 2L bus path")
        if a.rdma_qos or a.display_bus:
            for tree in (live, merged):
                for pipe in range(2):
                    node = f"/disp_ovl@14{pipe}01000"
                    require(get(tree, node, "compatible").split() ==
                            [f"mediatek,disp_ovl{pipe}_2l", "mediatek,mt6885-disp-ovl"],
                            "unrecognized two-layer path")
                    node = f"/disp_rdma@14{pipe}03000"
                    require(get(tree, node, "compatible").split() ==
                            [f"mediatek,disp_rdma{pipe}", "mediatek,mt6885-disp-rdma"],
                            "unrecognized RDMA engine")
        if a.light_check:
            bus6 = "/i2c6@11F01000"
            require(("xiaomi,chopin-light-control" in run("fdtget", "-p", merged, bus6).split())
                    == a.light_control, "unexpected LED control mode")
            wrapper6 = "/imp_iic_wrap_n@11f02000"
            chip = bus6 + "/i2c_lcd_bias@11"
            for tree in (live, merged):
                if a.light_control:
                    require(get(tree, "/disp_leds/backlight", "label") == "lcd-backlight"
                            and get(tree, "/disp_leds/backlight", "max-brightness", "u") == "2047"
                            and get(tree, "/disp_leds/backlight", "led-bits", "u") == "11",
                            "unrecognized panel brightness profile")
                require(get(tree, bus6, "reg", "x") == "0 11f01000 0 1000 0 11000580 0 80"
                        and get(tree, wrapper6, "reg", "x") == "0 11f02000 0 1000"
                        and get(tree, bus6, "id", "u") == "6"
                        and get(tree, bus6, "scl-gpio-id", "u") == "200"
                        and get(tree, bus6, "sda-gpio-id", "u") == "201"
                        and get(tree, chip, "compatible") == "mediatek,i2c_lcd_bias"
                        and get(tree, chip, "reg", "x") == "11", "unexpected I2C6 routing")
            require(get(merged, bus6, "compatible") == "xiaomi,chopin-i2c6-observe"
                    and get(merged, bus6, "clocks", "x") ==
                    get(merged, wrapper6, "phandle", "x") + " 0", "I2C6 handoff mismatch")
        if a.cpu_observe:
            cpu_bus="/spmi@10027000"
            driver="/chopin-cpu@10027000"
            for cpu,weight in zip(("000","001","002","003","100","101","102","200"),
                                  (314,314,314,314,917,917,917,1024)):
                node="/cpus/cpu@"+cpu
                model="arm,cortex-a55" if weight==314 else "arm,cortex-a78"
                require(get(live,node,"compatible")==get(merged,node,"compatible")==model and
                        get(merged,node,"capacity-dmips-mhz","u")==str(weight),
                        "unexpected scheduler capacity "+node)
            for tree in (live,merged):
                for path,reg in [
                    (cpu_bus,"0 10027000 0 e00 0 10027f00 0 8c 0 10029000 0 100"),
                    (cpu_bus+"/mt6315@6","6 0 b 1"), (cpu_bus+"/mt6315@7","7 0 b 1"),
                    ("/apmixed@1000c000","0 1000c000 0 e00"),
                    ("/mcucfg@0c530000","0 c530000 0 10000"),
                    ("/topckgen@10000000","0 10000000 0 1000"),
                    ("/pwrap@10026000","0 10026000 0 1000 0 10028000 0 1000")]:
                    require(get(tree,path,"reg","x")==reg,"CPU resource mismatch "+path)
                require(get(tree,cpu_bus,"ap_swinf_no","u")=="2" and
                        get(tree,cpu_bus,"swinf_ch_start","u")=="4" and
                        get(tree,cpu_bus,"compatible")=="mediatek,mt6885-pmif","unexpected PMIF model")
            require(get(merged,cpu_bus,"status")=="reserved" and
                    get(merged,driver,"compatible")=="xiaomi,chopin-cpu-observe" and
                    get(merged,driver,"reg","x")=="0 10027000 0 e00" and
                    get(merged,driver,"xiaomi,wrapper","x")==
                    get(merged,"/pwrap@10026000","phandle","x"),"CPU power observation handoff")
            cpu_pmic="/pwrap@10026000/mt6359-pmic"
            cpu_sram=cpu_pmic+"/regulators/ldo_vsram_proc1"
            require("xiaomi,chopin-a78-sram" in run("fdtget","-p",merged,cpu_pmic).split() and
                    "regulator-always-on" in run("fdtget","-p",merged,cpu_sram).split() and
                    get(merged,driver,"sram-supply","x")==get(merged,cpu_sram,"phandle","x") and
                    get(merged,cpu_sram,"regulator-name")=="vsram_proc1" and
                    get(merged,cpu_sram,"regulator-min-microvolt","u")=="750000" and
                    get(merged,cpu_sram,"regulator-max-microvolt","u")=="987500",
                    "unexpected A78 SRAM supply")
        if a.scanout_check:
            require("xiaomi,chopin-scanout-check" in run("fdtget", "-p", merged, "/").split(),
                    "scanout flag missing")
            if a.present:
                require("xiaomi,chopin-fixed-scanout" in run("fdtget","-p",merged,"/").split() and
                        get(merged,"/chopin-present","compatible") == "xiaomi,chopin-k10a-present" and
                        get(merged,"/chopin-present","xiaomi,k10a-hz","u") == str(a.display_hz) and
                        get(merged,"/chopin-present","interrupts","x") == "0 ff 4" and
                        get(merged,"/chopin-present","interrupt-parent","x") ==
                        get(merged,"/interrupt-controller","phandle","x") and
                        all(get(t,"/disp_rdma@14003000","interrupts","x") == "0 ff 4"
                            for t in (live,merged)), "unverified RDMA0 interrupt")
            for tree in (live, merged):
                for node in ("sleep@10006000", "infracfg_ao@10001000", "dispsys_config@14116000",
                             "disp_ovl@14001000", "disp_ovl@14101000",
                             "dsi@1400e000", "disp_ovl@14000000", "disp_ovl@14100000",
                             "disp_rdma@14003000", "disp_rdma@14103000"):
                    require(get(tree, "/" + node, "reg", "x") ==
                            "0 " + node.split("@")[1] + " 0 1000", "scanout resource " + node)
            require(get(merged, "/pinctrl", "reg", "x").startswith("0 10005000 0 1000 "),
                    "unexpected GPIO window")
        if a.idle_wfi:
            require("xiaomi,chopin-idle-wfi" in run("fdtget", "-p", merged, "/").split(),
                    "WFI opt-in missing")
            require("xiaomi,retain-usb2-s2idle" in
                    run("fdtget", "-p", merged, "/mtu3_0@11200000").split(),
                    "USB retention flag missing")
            for tree in (live, merged):
                parent = "/cpus/idle-states"
                for name in run("fdtget", "-l", tree, parent).split():
                    require(get(tree, f"{parent}/{name}", "compatible") in
                            ("mediatek,idle-state", "arm,idle-state"),
                            "unexpected idle-state compatible")
        if a.rtc:
            for tree in (dtb, merged):
                require(get(tree, rtc, "compatible") == "mediatek,mt6358-rtc" and
                        get(tree, rtc, "interrupts", "x") == "40 0" and
                        get(tree, rtc, "base", "x") == "580" and
                        "xiaomi,chopin-alarm-only" in run("fdtget", "-p", tree, rtc).split(),
                        "RTC profile lost")
        if a.touch:
            spi = "/spi0@1100a000"
            ts = spi + "/ts_novatek@0"
            cfg = ts + "/novatek,cfg_1"
            for tree in (live, merged):
                require(get(tree, spi, "compatible") == "mediatek,mt6765-spi" and
                        get(tree, spi, "reg", "x") == "0 1100a000 0 100" and
                        get(tree, spi, "interrupts", "x") == "0 9f 4" and
                        get(tree, spi, "mediatek,pad-select", "x") == "1" and
                        run("fdtget", "-l", tree, spi) == "ts_novatek@0", "unexpected SPI0")
                require(get(tree, ts, "compatible") == "novatek,NVT-ts-spi" and
                        get(tree, ts, "reg", "x") == "0" and
                        get(tree, ts, "spi-max-frequency", "u") == "9600000" and
                        get(tree, ts, "novatek,irq-gpio", "x") ==
                        get(tree, "/pinctrl", "phandle", "x") + " 13 2001" and
                        get(tree, ts, "novatek,swrst-n8-addr", "x") == "3f0fe" and
                        get(tree, ts, "novatek,spi-rd-fast-addr", "x") == "3f310", "Novatek wiring")
                require(get(tree, cfg, "novatek,display-maker", "x") == "42" and
                        get(tree, cfg, "novatek,tp-vendor", "x") == "53" and
                        get(tree, cfg, "novatek,fw-name") == "novatek_nt36672c_k10a_fw02.bin",
                        "CSOT firmware mapping")
            require(get(merged, ts, "interrupt-parent", "x") ==
                    get(merged, "/pinctrl", "phandle", "x") and
                    get(merged, ts, "interrupts", "x") == "13 1 13 0", "touch IRQ mismatch")
            delays = [get(merged, ts, f"spi-cs-{kind}-delay-ns", "u")
                      for kind in ("setup", "hold", "inactive")]
            require(delays == ["121", "106", "106"], "SPI0 CS timing mismatch")
            infra = get(merged, "/__symbols__", "infracfg_ao")
            require(get(merged, spi, "clocks", "x") == get(merged, infra, "phandle", "x") + " 7"
                    and get(merged, spi, "clock-names") == "spi-clk", "SPI0 clock lost")
        if a.usb_detect:
            for tree in (dtb, merged):
                owner = "xiaomi,chopin-pmu-usb" if a.pmu else "xiaomi,chopin-usb-detect"
                require(get(tree, "/mt_charger", "compatible") == owner,
                        "incorrect USB power-supply owner")
                require(get(tree, "/mt_charger", "xiaomi,detect-pmic", "x") ==
                        get(tree, pmic, "phandle", "x"), "invalid PMIC link")
                usb = "/mtu3_0@11200000"
                mode = get(tree, usb, "dr_mode")
                require(mode == "peripheral" or
                        (mode == "otg" and "usb-role-switch" in run("fdtget", "-p", tree, usb).split()
                         and get(tree, usb, "role-switch-default-mode") == "peripheral"),
                        "USB must default to peripheral")
        if a.gauge:
            for tree in (live, merged):
                require(get(tree, iic, "reg", "x") == "0 11008000 0 1000", "unexpected I2C gate")
                require(get(tree, bus, "reg", "x") == "0 11015000 0 1000 0 11000080 0 80",
                        "unexpected I2C0 resources")
                require(get(tree, fg, "reg", "x") == "55" and
                        get(tree, fg, "compatible") == "ti,bq27z561" and
                        get(tree, fg, "bq,charge-full-design", "u") == "5000000", "gauge mismatch")
            require(get(merged, manager, "compatible") == "xiaomi,chopin-gauge-pio", "lost gauge driver")
            require(get(merged, manager, "xiaomi,gauge-bus", "x") == get(merged, bus, "phandle", "x")
                    and get(merged, bus, "status") == "reserved", "bus not exclusively assigned")
            require(get(merged, manager, "clocks", "x") == get(merged, iic, "phandle", "x") + " 0",
                    "unexpected I2C0 clock")
            require(get(merged, manager, "clock-names") == "main", "unexpected I2C0 DMA clock")
        if a.power_key:
            for tree in (dtb, merged):
                for path, name, expected in [
                        ("/pinctrl", "reg", windows),
                        ("/pinctrl", "#interrupt-cells", "4"),
                        ("/pinctrl", "interrupts", "0 d4 4"),
                        (wrapper, "reg", "0 10026000 0 1000 0 10028000 0 1000"),
                        (pmic, "interrupt-parent", get(tree, "/pinctrl", "phandle", "x")),
                        (pmic, "interrupts", "de 4 de 0"),
                        (key_node + "/power-key", "linux,keycodes", "74")]:
                    require(get(tree, path, name, "x") == expected, path + " " + name)
                require(get(tree, wrapper, "compatible") == "xiaomi,chopin-pwrap", "wrapper")
                require(get(tree, pmic, "compatible") == "mediatek,mt6359", "PMIC")
                require(get(tree, "/pinctrl", "compatible") == "mediatek,mt6893-pinctrl", "pio")
                require(get(tree, key_node, "compatible") == "mediatek,mt6359-keys", "power key")
                require("clocks" not in run("fdtget", "-p", tree, wrapper).split(), "wrapper clocks")
                require("xiaomi,keep-long-press-reset" in run("fdtget", "-p", tree, key_node).split(),
                        "firmware reset handling")
                require("wakeup-source" in run("fdtget", "-p", tree, key_node + "/power-key").split(),
                        "wakeup source")
        if a.lvts:
            chopin_thermal.verify(merged, get, require, rom_trips=a.cpu_observe,
                                  no_thermal_limit=a.unsafe_no_thermal_limit)
        if a.bootfb:
            require("xiaomi,chopin-bootfb" in run("fdtget","-p",merged,"/").split(),
                    "overlay did not survive DTBO")
        if a.native_drm:
            root_props = run("fdtget", "-p", merged, "/").split()
            require("xiaomi,chopin-native-drm" in root_props and
                    "xiaomi,chopin-vm-session" in root_props,
                    "native-drm overlay did not survive DTBO")
        if a.mitee:
            for tree in (dtb, merged):
                require(get(tree, "/mitee", "compatible") == "xiaomi,chopin-mitee", "driver mismatch")
                require(get(tree, "/mitee", "method") == "smc", "unexpected transport")
                props = run("fdtget", "-p", tree, "/ufshci@11270000").split()
                require(("xiaomi,chopin-mitee-readonly" in props) == a.rpmb_readonly,
                        "unexpected storage profile")
                binding = "mediatek,mt6589-wdt" if a.trial_watchdog else "mediatek,toprgu"
                require(get(tree, "/toprgu@10007000", "compatible") == binding,
                        "unexpected watchdog binding")
                require("firmware" not in run("fdtget", "-l", tree, "/").split(),
                        "LK must retain its original firmware node creation")
        if a.io:
            for node, compatible in [
                ("/ufshci@11270000","mediatek,mt8183-ufshci"),
                ("/ufs_mphy@11fa0000","mediatek,mt8183-ufsphy"),
                ("/mtu3_0@11200000","mediatek,mtu3")]:
                require(compatible in get(merged,node,"compatible").split(), node)
                require(get(merged,node,"status")=="okay", node)
            for dev, phy in [("/ufshci@11270000","/ufs_mphy@11fa0000"),
                             ("/mtu3_0@11200000","/t-phy@11e40000/usb-phy@0")]:
                require(get(merged,dev,"phys","x").split()[0] ==
                        get(merged,phy,"phandle","x"),dev+" PHY")
        for node, field, value in [
            ("/interrupt-controller", "compatible", "arm,gic-v3"),
            ("/timer", "compatible", "arm,armv8-timer"),
            ("/psci", "method", "smc")]:
            require(get(merged, node, field)==value, node)
        args[args.index("--kernel")+1] = str(a.kernel)
        args[args.index("--ramdisk")+1] = str(a.ramdisk)
        if a.idle_wfi:
            require("cpuidle.off" not in prop(args, "cmdline"), "cpuidle disabled in template")
        idle_option = "" if a.idle_wfi else " cpuidle.off=1"
        args[args.index("--cmdline")+1] += (
            " panic=4 printk.devkmsg=on loglevel=7 mem_sleep_default=s2idle" + idle_option +
            " pd_ignore_unused clk_ignore_unused slub_debug=- page_owner=off kvm-arm.mode=" + a.mode)
        if a.rom:
            # This partial vendor DT does not model every SRAM consumer. Leave
            # unused handoff enables as they were until a consumer takes over.
            args[args.index("--cmdline")+1] += " regulator_ignore_unused"
        if a.trial_watchdog and not a.native_drm:
            args[args.index("--cmdline")+1] += " watchdog.open_timeout=90"
        run(sys.executable, mk/"mkbootimg.py", *args, "--output", img)
        run(*avb, "add_hash_footer", "--image", img, "--partition_name", "boot",
            "--partition_size", str(template.stat().st_size), "--rollback_index", rollback,
            "--key", signing_key, "--algorithm", "SHA256_RSA2048", "--hash_algorithm", "sha256",
            "--prop", "com.android.build.boot.os_version:17")
        print(run(*avb, "verify_image", "--image", img, "--key", signing_key))
        check = shlex.split(run(*unpack, "--boot_img", img, "--out", Path(td)/"check"))
        for part in ("kernel","ramdisk","dtb"):
            require(Path(prop(check,part)).read_bytes() == Path(prop(args,part)).read_bytes(),part)
        require(prop(args,"cmdline") == prop(check,"cmdline"),"cmdline")
        print(hashlib.sha256(img.read_bytes()).hexdigest(), img)


if __name__ == "__main__":
    main()
