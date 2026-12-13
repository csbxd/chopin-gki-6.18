"""Create a read-only Android vendor overlay from matching AOSP build products."""
from pathlib import Path
import sys
import shutil
import subprocess

names, hwc, dest = (Path(a).resolve() for a in sys.argv[1:4])
vk, _, mapper, allocsvc, alloclib = map(Path, names.read_text().splitlines())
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
for lib in (vk,mapper,alloclib):
    target=root/"lib64/hw"/lib.name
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
    shutil.copyfile(dest.parent/"compat"/partition/"libui.so",libroot/"libui.so")
    (libroot/"libui.so").chmod(0o644)

def edit(name, changes):
    text = (vendor/name).read_text()
    for a,b in changes:
        if text.count(a)!=1:
            raise SystemExit(f"Expected one {a} in {name}")
        text=text.replace(a,b)
    (root/name).write_text(text)
    (root/name).chmod(0o644)

edit("build.prop", [
    ("ro.hardware.egl=meow\n","ro.hardware.egl=angle\nro.hardware.gralloc=default\n"),
    ("ro.hardware.vulkan=mali\n","ro.hardware.vulkan=pastel\n"),
])
edit("etc/vintf/manifest.xml", [
    ("@4.0::IMapper/default","@2.0::IMapper/default"),
    ("@4.0::IAllocator/default","@2.0::IAllocator/default"),
])
edit("etc/init/android.hardware.graphics.allocator@4.0-service-mediatek.rc", [
    ("allocator@4.0::IAllocator","allocator@2.0::IAllocator"),
])
# Match the Android vendor file contexts and AOSP's SwiftShader HAL label.
contexts = dest/"file_contexts"
contexts.write_text(Path("out/soong/.intermediates/system/sepolicy/file_contexts.concat.tmp/android_common/gen/file_contexts.concat.tmp").read_text() + "\n" +
    Path("device/google/cuttlefish/shared/swiftshader/sepolicy/file_contexts").read_text())
subprocess.run(["out/host/linux-x86/bin/mkfs.erofs","--all-root",
    "--file-contexts="+str(contexts),
    "--mount-point=/","-T0",dest/"graphics.erofs",root.parent],check=True)
