"""Build a dedicated AOSP HWC2OnFbAdapter service from a built Android tree.

Supply the three trusted Soong commands and a staging directory. The source tree,
the vendor service and the original response files are never modified.
"""
import os
from pathlib import Path
import shlex
import subprocess
import sys

commands, out = map(lambda s: Path(s).resolve(), sys.argv[1:3])
cc, link, strip = map(shlex.split, commands.read_text().splitlines())
hdr = Path('composer-passthrough/2.1/HwcLoader.h')
folder = Path('hardware/interfaces/graphics/composer/2.1/utils/passthrough/include')
text = (folder / hdr).read_text()
start = text.index('        int error = hw_get_module(HWC_HARDWARE_MODULE_ID, &module);')
end = text.index('        if (error) {\n            ALOGE', start)
text = text[:start] + '''        // This device profile has an LK framebuffer and no vendor DDP driver.
        int error = hw_get_module(GRALLOC_HARDWARE_MODULE_ID, &module);
''' + text[end:]
(out / hdr).parent.mkdir(parents=True, exist_ok=True)
(out / hdr).write_text(text)
cc.insert(cc.index('-I'+str(folder)), '-I'+str(out))

def swap(cmd, opt, file):
    i = cmd.index(opt)+1
    old = cmd[i]
    cmd[i] = str(out/file)
    return old

obj = swap(cc, '-o', 'service.o')
swap(cc, '-MF', 'service.d')
rsp = next(x for x in link if x.startswith('@'))
body = Path(rsp[1:]).read_text()
if body.count(obj)!=1:
    raise SystemExit('HWC object path mismatch')
(out/'hwc.rsp').write_text(body.replace(obj,str(out/'service.o')))
link[link.index(rsp)]='@'+str(out/'hwc.rsp')
original=swap(link,'-o','hwc.unstripped')
if swap(strip,'-i','hwc.unstripped')!=original:
    raise SystemExit('HWC strip path mismatch')
swap(strip,'-o','android.hardware.graphics.composer@2.3-service')
swap(strip,'-d','hwc.d')
for step in (cc, link, strip):
    env = os.environ.copy()
    while '=' in step[0]:
        k,v=step.pop(0).split('=',1)
        env[k]=v
    subprocess.run(step,env=env,check=True)
