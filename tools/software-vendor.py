"""Create a read-only Android vendor overlay from matching AOSP build products."""
from pathlib import Path
import sys
import shutil
import subprocess
import hashlib

names, hwc, dest = (Path(a).resolve() for a in sys.argv[1:4])
opts = set(sys.argv[4:])
if opts & {"--late-warnings", "--camera-control", "--vm-session"}:
    if not {"--extended-trial", "--watchdogd", "--lvts", "--battery-thermal",
            "--software-display-only"} <= opts:
        raise SystemExit("This experiment requires the monitored extended display profile")
vk, _, mapper, allocsvc, alloclib = map(Path, names.read_text().splitlines())
pan="--g77" in opts
mapper4="--mapper4" in opts
if mapper4 and not pan:
    raise SystemExit("The linear Gralloc4 transport requires the G77 ROM profile")
present="--present" in opts
if present and (not mapper4 or b'K10A physical VSync' not in hwc.read_bytes() or
                b'K10A timed primary ready' not in (dest.parent/'linear/gralloc.default.so').read_bytes()):
    raise SystemExit("K10A present requires the matching HWC, mapper and framebuffer transport")
if "--async-primary" in opts and (
        not present or b"K10A async present" not in hwc.read_bytes() or
        b"K10ACopy" not in (dest.parent/"linear/gralloc.default.so").read_bytes()):
    raise SystemExit("mismatched frame fence components")
if pan and not {"--native-udc","--vm-session","--defer-missing-media"} <= opts:
    raise SystemExit("G77 build requires the modular ROM profile")
egl_src=dest.parent/"egl" if pan else dest.parents[1]/"softpipe/egl"
if pan:
    code=(egl_src/"libgallium_dri.so").read_bytes()
    if b'panfrost' not in code or b'G77' not in code or b'softpipe' not in code:
        raise SystemExit("G77 or fallback driver absent")
    if b'/dev/dma_heap/system' not in (dest.parent/"linear/gralloc.default.so").read_bytes():
        raise SystemExit("DMA heap gralloc required")
out = Path("out/target/product/chopin")
vendor = out/"vendor"
root = dest/"tree"/"vendor"
root.mkdir(parents=True, exist_ok=False)
root.parent.chmod(0o755)
(root.parent/"system/lib64").mkdir(parents=True)
(root.parent/"system").chmod(0o755)
(root.parent/"system/lib64").chmod(0o755)
for d in ("bin/hw","etc/init","etc/vintf","lib64/hw"):
    (root/d).mkdir(parents=True)
for d in [root,*root.rglob("*")]:
    d.chmod(0o755)
shutil.copytree(vendor/"lib64/hw",root/"lib64/hw",symlinks=True,dirs_exist_ok=True)
egl = root/"lib64/egl"
egl.mkdir()
egl.chmod(0o755)
libraries=["libEGL_mesa.so","libGLESv1_CM_mesa.so","libGLESv2_mesa.so","libgallium_dri.so"]
if pan:
    libraries.append("libdrm_chopin.so")
for name in libraries:
    shutil.copyfile(egl_src/name,egl/name)
    (egl/name).chmod(0o644)
if mapper4:
    graphics=dest.parent/"graphics4"
    mapper=graphics/"android.hardware.graphics.mapper@4.0-impl-mediatek.so"
    allocsvc=graphics/"android.hardware.graphics.allocator@4.0-service-mediatek"
    link = root/"lib64/hw"/mapper.name
    if (not link.is_symlink() or str(link.readlink()) != "/vendor/lib64/hw/mt6893/"+mapper.name or
            (link.parent/"mt6893").is_symlink() or
            not (link.parent/"mt6893"/mapper.name).is_file() or
            b'HIDL_FETCH_IMapper' not in mapper.read_bytes() or
            b'/dev/dma_heap/system' not in allocsvc.read_bytes()):
        raise SystemExit("Expected a paired Mapper and Allocator 4.0")
for lib in ([mapper] if mapper4 else [mapper,alloclib])+[dest.parent/"linear"/"gralloc.default.so"]:
    target=root/"lib64/hw"/lib.name
    if mapper4 and lib == mapper:
        target=target.parent/"mt6893"/lib.name
    if target.is_symlink(): raise ValueError("refusing to overwrite symlink")
    shutil.copyfile(lib,target)
    target.chmod(0o644)
for exe in (hwc,allocsvc):
    # Keep the installed rc and SELinux filename contract.
    name = exe.name if exe == hwc else "android.hardware.graphics.allocator@4.0-service-mediatek"
    target = root/"bin/hw"/name
    shutil.copyfile(exe,target)
    target.chmod(0o755)

for partition in ("system","vendor"):
    libroot=root.parent/partition/"lib64"
    source=(out/partition/"lib64" if mapper4 else dest.parent/"compat"/partition)/"libui.so"
    shutil.copyfile(source,libroot/"libui.so")
    (libroot/"libui.so").chmod(0o644)

if "--g77-scratch" in opts:
    original=out/"system/lib64/libhwui.so"
    hwui=dest.parent/"hwui/libhwui.so"
    if (not present or hashlib.sha256(original.read_bytes()).hexdigest() !=
            "85c2c9f6aab1fdd7415f540acbe0a4e5aedce4271422c459e53d4e039f22da1c" or
            hashlib.sha256(hwui.read_bytes()).hexdigest() !=
            "4cce28e2451791322e2517b69ea2c99a846d7c20f8680653e28289992ae21136"):
        raise SystemExit("Not the paired arm64 G77 scratch texture trial")
    target=root.parent/"system/lib64/libhwui.so"
    shutil.copyfile(hwui,target)
    target.chmod(0o644)

def edit(name, changes):
    text = (vendor/name).read_text()
    for a,b in changes:
        if text.count(a)!=1:
            raise SystemExit(f"Expected one {a} in {name}")
        text=text.replace(a,b)
    (root/name).write_text(text)
    (root/name).chmod(0o644)

edit("build.prop", [
    ("ro.hardware.egl=meow\n","ro.hardware.egl=mesa\nro.hardware.gralloc=default\n"),
    ("ro.hardware.vulkan=mali\n",""),
    ("ro.surface_flinger.supports_background_blur=1\n","ro.surface_flinger.supports_background_blur=0\n"),
    ("ro.hwui.use_vulkan=\n","ro.hwui.use_vulkan=false\n"),
])
if "--frame-durations" in opts:
    # VsyncConfiguration::WorkDuration is mutually exclusive with both
    # platform and vendor phase offsets. Keep early, GL and late in step.
    if not present:
        raise SystemExit("hardware scan timing is required")
    timing=root/"build.prop"
    data=timing.read_text()
    for key,value in {
        "debug.sf.high_fps_early_gl_phase_offset_ns":-12666667,
        "debug.sf.high_fps_early_phase_offset_ns":-12666667,
        "debug.sf.high_fps_late_app_phase_offset_ns":-8000000,
        "debug.sf.high_fps_late_sf_phase_offset_ns":-12666667,
        "ro.surface_flinger.vsync_event_phase_offset_ns":8400000,
        "ro.surface_flinger.vsync_sf_event_phase_offset_ns":-10933333,
    }.items():
        line=f"{key}={value}\n"
        if data.count(line)!=1:
            raise SystemExit("unexpected high refresh configuration "+key)
        data=data.replace(line,"")
    for f in [timing,*[out/part/"build.prop" for part in ("system","system_ext","product","odm")]]:
        if not f.is_file():
            continue
        content=data if f==timing else f.read_text()
        if any(line.startswith(("debug.sf.","ro.surface_flinger.")) and
               ("phase_offset" in line or ".duration=" in line) for line in content.splitlines()):
            raise SystemExit("conflicting display properties in "+str(f))
    timing.write_text(data+"\ndebug.sf.use_phase_offsets_as_durations=true\n"
                           "debug.sf.late.sf.duration=10900000\n"
                           "debug.sf.late.app.duration=11400000\n")
edit("etc/vintf/manifest.xml", [] if mapper4 else [
    ("@4.0::IMapper/default","@2.0::IMapper/default"),
    ("@4.0::IAllocator/default","@2.0::IAllocator/default"),
])
edit("etc/init/android.hardware.graphics.allocator@4.0-service-mediatek.rc", [] if mapper4 else [
    ("allocator@4.0::IAllocator","allocator@2.0::IAllocator"),
])
if "--native-udc" in opts:
    # The vendor init service originally expects the legacy MUSB name. Select
    # the device name assigned by the unmodified USB core on this DT instead.
    name=Path("etc/init/hw/init.mt6893.usb.rc")
    data=(vendor/name).read_bytes()
    old=b'setprop sys.usb.controller "musb-hdrc"'
    if ("--vm-session" not in opts or data.count(old)!=2 or
            hashlib.sha256(data).hexdigest() !=
            "3d4c9e23e7ad4b95b9bcfa86f32a14e03343d44dd4771fde464cf7c7a90078cd"):
        raise SystemExit("unexpected MT6893 USB init profile")
    (root/name).parent.mkdir()
    (root/name).parent.chmod(0o755)
    (root/name).write_bytes(data.replace(old,b'setprop sys.usb.controller "11201000.mtu3_0"'))
    (root/name).chmod(0o644)
    subprocess.run(["out/host/linux-x86/bin/host_init_verifier",root/name],check=True)
if present:
    name="etc/ueventd.rc"
    ueventd=(vendor/name).read_bytes()
    if hashlib.sha256(ueventd).hexdigest() != "e504bf7543eb4bc0350d7c683cb9f1cacc2661985d8e930becc164e541b7ef08":
        raise SystemExit("unknown vendor ueventd configuration")
    (root/name).write_bytes(ueventd + b"""
subsystem chopin_display
    devname uevent_devpath
    dirname /dev/graphics
""")
    (root/name).chmod(0o644)
if "--battery-thermal" in sys.argv[4:] and "--lvts" not in sys.argv[4:]:
    raise SystemExit("battery zone requires the supervised thermal profile")
if "--lvts" in sys.argv[4:]:
    import json
    from chopin_thermal import hal_config
    config = root / "etc/thermal_info_config.json"
    if not (vendor / "etc/thermal_info_config.json").is_file():
        raise SystemExit("Missing MediaTek thermal HAL configuration")
    profile = hal_config(late_warnings="--late-warnings" in opts)
    if "--rom-trips" in opts:
        from chopin_thermal import apply_rom_trips
        if "--late-warnings" in opts or "--battery-thermal" not in opts:
            raise SystemExit("Use one complete thermal profile")
        apply_rom_trips(profile,json.loads((vendor/"etc/thermal_info_config.json").read_text()))
    if "--battery-thermal" in sys.argv[4:]:
        stock = json.loads((vendor / "etc/thermal_info_config.json").read_text())
        cell, = [row for row in stock["Sensors"] if row["Type"] == "BATTERY"]
        # Use the real power_supply zone with the original ROM thresholds.
        if cell.get("Multiplier") != 0.001 or len(cell.get("HotThreshold", [])) != 7:
            raise SystemExit("unexpected vendor battery temperature configuration")
        profile["Sensors"].append(dict(Name="battery", ZoneName="battery", Type="BATTERY",
            HotThreshold=cell["HotThreshold"], VrThreshold=cell["VrThreshold"],
            Multiplier=cell["Multiplier"], SendCallback=True, PollingDelay=1000, PassiveDelay=500))
        profile["Comment"] = "chopin supervised LVTS and BQ27Z561"
    config.write_text(json.dumps(profile, indent=2) + "\n")
    config.chmod(0o644)
if "--no-lineage-charge" in sys.argv[4:]:
    # The default extension blocks before registration if the downstream
    # charging switch does not exist. Advertise only the standard Health HAL.
    import xml.etree.ElementTree as ET
    base = "vendor.lineage.health-service.default"
    rc = Path("etc/init") / (base + ".rc")
    manifest = Path("etc/vintf/manifest") / (base + ".xml")
    tree = ET.parse(vendor / manifest)
    hal, = tree.findall("hal")
    if (hal.findtext("name") != "vendor.lineage.health" or
        set(x.text for x in hal.findall("fqname")) !=
        {"IChargingControl/default", "IFastCharge/default"} or
        (vendor/rc).read_text().count("service vendor.lineage_health ") != 1):
        raise SystemExit("unexpected Lineage charging extension")
    tree.getroot().remove(hal)
    (root / manifest).parent.mkdir(mode=0o755, exist_ok=True)
    (root / manifest).parent.chmod(0o755)
    tree.write(root / manifest)
    (root / rc).write_text("# No downstream charging extension in this kernel profile.\n")
    for file in (root / manifest, root / rc):
        file.chmod(0o644)
if "--extended-trial" in sys.argv[4:] and "--watchdogd" not in sys.argv[4:]:
    raise SystemExit("Extended trial requires watchdogd")
if "--watchdogd" in sys.argv[4:]:
    if "--lvts" not in sys.argv[4:]:
        raise SystemExit("watchdog handoff requires on-die monitoring")
    init = Path("system/etc/init/bootanim.rc")
    source = (out/init).read_bytes()
    if (hashlib.sha256(source).hexdigest() !=
            "d7854acbd566ba7985fefa5aa87602c42814ed5a7ea5904d2628ac4f9444f77f" or
            not (out/"system/bin/watchdogd").is_file()):
        raise SystemExit("unexpected init or watchdog profile")
    rc = root.parent / init
    rc.parent.mkdir(parents=True)
    rc.parent.chmod(0o755)
    rc.parent.parent.chmod(0o755)
    snippet = Path(__file__).resolve().parents[1]/"chopin/watchdogd.rc"
    block = snippet.read_bytes()
    if "--extended-trial" in sys.argv[4:]:
        if block.count(b"timeout_period 150\n") != 1 or "--battery-thermal" not in sys.argv[4:]:
            raise SystemExit("Expected stock watchdog service and battery thermal monitor")
        block = block.replace(b"timeout_period 150\n", b"timeout_period 420\n")
    if "--vm-session" in opts:
        if block.count(b"    timeout_period 420\n") != 1 or "--camera-control" in opts:
            raise SystemExit("Unexpected session profile")
        block = block.replace(b"    timeout_period 420\n", b"")
        block = block.replace(b"reboot,trial-timeout", b"reboot,host-watchdog")
    if mapper4:
        # Android's MTK C2 store requests these nonsecure names even for
        # software decoders. The aliases retain the normal device policy.
        block += b"""
on init
    symlink system /dev/dma_heap/mtk_mm
    symlink system-uncached /dev/dma_heap/mtk_mm-uncached
    restorecon /dev/dma_heap/mtk_mm /dev/dma_heap/mtk_mm-uncached
"""
    rc.write_bytes(source + b"\n" + block)
    rc.chmod(0o644)
    subprocess.run(["out/host/linux-x86/bin/host_init_verifier", rc], check=True)
if "--software-display-only" in sys.argv[4:]:
    # No DDP picture quality ioctls exist on the simpledrm scanout.
    import xml.etree.ElementTree as ET
    manifest = root/"etc/vintf/manifest.xml"
    tree = ET.parse(manifest)
    pq, = [hal for hal in tree.findall('hal')
           if hal.findtext("name") == "vendor.mediatek.hardware.pq"]
    if pq.findtext("fqname") != "@2.13::IPictureQuality/default":
        raise SystemExit("unknown PQ adapter")
    tree.getroot().remove(pq)
    tree.write(manifest)
    service = "etc/init/vendor.mediatek.hardware.pq@2.2-service.rc"
    if (vendor/service).read_text().count("service pq-2-2 ") != 1:
        raise SystemExit("unknown PQ service")
    (root/service).write_text("# No MTK picture quality device on simpledrm.\n")
    (root/service).chmod(0o644)
if "--mic" in opts and "--speaker" not in opts:
    raise SystemExit("UL1 capture requires primary playback")
if "--speaker" in opts:
    if not pan:
        raise SystemExit("speaker HAL expects the G77 ROM profile")
    import xml.etree.ElementTree as ET
    hw=Path("lib/hw/audio.primary.mt6893.so")
    policy=Path("etc/audio_policy_configuration.xml")
    original=(vendor/policy).read_bytes()
    if (hashlib.sha256((vendor/hw).read_bytes()).hexdigest()!=
            "99fb5d99177419faf8aa65da208404929e39e9188d3ef90bf229f5e2134d5e14" or
            hashlib.sha256(original).hexdigest()!=
            "8fcec318e8bd4d1997b995f1eb7ddb71afa241c199707179ee29dd90a0e24359"):
        raise SystemExit("unexpected audio HAL or routing policy")
    data=(dest.parent/"audio"/hw.name).read_bytes()
    if data[:6]!=b'\x7fELF\x01\x01' or data[18:20]!=b'\x28\x00' or b'libtinyalsa.so' not in data:
        raise SystemExit("not the arm32 ALSA primary HAL")
    (root/hw).parent.mkdir(parents=True)
    (root/"lib").chmod(0o755)
    (root/hw).parent.chmod(0o755)
    (root/hw).write_bytes(data)
    (root/hw).chmod(0o644)
    primary=(Path(__file__).resolve().parents[1]/"chopin/speaker-policy.xml").read_bytes()
    begin=original.index(b'<module name="primary"')
    end=original.index(b'</module>',begin)+len(b'</module>')
    updated=original[:begin]+primary+original[end:]
    if len(ET.fromstring(updated).findall("./modules/module[@name='primary']"))!=1:
        raise SystemExit("unexpected audio routing modules")
    (root/policy).write_bytes(updated)
    (root/policy).chmod(0o644)
    if "--mic" in opts:
        if b'UL1 start 48000 Hz mono' not in data:
            raise SystemExit('missing MT6359 capture backend')
        p=ET.fromstring(primary)
        ET.SubElement(p.find('attachedDevices'),'item').text='Built-In Mic'
        port=ET.SubElement(p.find('mixPorts'),'mixPort',name='primary input',role='sink')
        mic=ET.SubElement(p.find('devicePorts'),'devicePort',tagName='Built-In Mic',
                          type='AUDIO_DEVICE_IN_BUILTIN_MIC',role='source')
        for q in (port,mic):
            ET.SubElement(q,'profile',name='',format='AUDIO_FORMAT_PCM_16_BIT',
                          samplingRates='48000',channelMasks='AUDIO_CHANNEL_IN_MONO')
        ET.SubElement(p.find('routes'),'route',type='mix',sink='primary input',
                      sources='Built-In Mic')
        mic_policy=root/'etc/audio_policy_chopin_capture.xml'
        dual=original[:begin]+ET.tostring(p,encoding='utf-8')+original[end:]
        ET.fromstring(dual)
        mic_policy.write_bytes(dual)
        mic_policy.chmod(0o644)
if "--defer-missing-media" in opts:
    if "--vm-session" not in opts:
        raise SystemExit("media device matching needs the supervised ROM overlay")
    # The boot-time decision runs in first-stage init. Keep the Android
    # framework services running and preserve the factory B system.
    for name,sha,flag in [
        ("vpud","5581b6720e17b522a1ea5a1d1a9b7089c85f4672615bf73a087a821e4d323044","disabled"),
        ("camerahalserver","58238c8cb6721287952f1f2874cc7ea6b88b3135809118a6308001b83577f821","disabled"),
        ("miteelog","e9c38081b0bd5d0ea788ff0d6c1f33de0a349795bb66b7fa5ea46f4b3af989e4","oneshot")
    ]:
        file=Path("etc/init")/(name+".rc")
        rc=(vendor/file).read_bytes()
        if hashlib.sha256(rc).hexdigest()!=sha or not rc.startswith(b'service '+name.encode()+b' '):
            raise SystemExit("unrecognized "+name+" service")
        (root/file).write_bytes(rc.replace(b'\n',b'\n    '+flag.encode()+b'\n',1).rstrip()+b'\n')
        (root/file).chmod(0o644)
        subprocess.run(["out/host/linux-x86/bin/host_init_verifier",root/file],check=True)
if "--camera-control" in opts:
    service = "etc/init/camerahalserver.rc"
    original = (vendor/service).read_bytes()
    if (hashlib.sha256(original).hexdigest() !=
            "58238c8cb6721287952f1f2874cc7ea6b88b3135809118a6308001b83577f821" or
            original.count(b"    class main\n") != 1):
        raise SystemExit("unexpected camera service")
    (root/service).write_bytes(original.replace(
        b"    class main\n", b"    class main\n    disabled\n    oneshot\n"))
    (root/service).chmod(0o644)
    subprocess.run(["out/host/linux-x86/bin/host_init_verifier", root/service], check=True)
# Use only the existing Android file contexts for Mesa.
contexts = dest/"file_contexts"
contexts.write_text(Path("out/soong/.intermediates/system/sepolicy/file_contexts.concat.tmp/android_common/gen/file_contexts.concat.tmp").read_text())
subprocess.run(["out/host/linux-x86/bin/mkfs.erofs","--all-root",
    "--file-contexts="+str(contexts),
    "--mount-point=/","-T0",dest/"graphics.erofs",root.parent],check=True)
