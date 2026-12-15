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
present = '--present' in sys.argv[3:]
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

# HWC2OnFbAdapter predates composer 2.3. Its only output has no
# brightness control or per-display hardware features.
hal = Path('composer-passthrough/2.3/HwcHal.h')
base23 = Path('hardware/interfaces/graphics/composer/2.3/utils/passthrough/include')
source = (base23/hal).read_text()
start = source.index('        if (!BaseType2_1::initDispatch(HWC2_FUNCTION_GET_DISPLAY_CAPABILITIES,')
end = source.index('        this->initOptionalDispatch(HWC2_FUNCTION_GET_DISPLAY_IDENTIFICATION_DATA',start)
source = source[:start]+'''        mDispatch.getDisplayCapabilities = [](hwc2_device_t*, hwc2_display_t id,
                                                uint32_t* count, uint32_t*) -> int32_t {
            if (id != 0) return HWC2_ERROR_BAD_DISPLAY;
            *count = 0;
            return HWC2_ERROR_NONE;
        };
        mDispatch.setDisplayBrightness = [](hwc2_device_t*, hwc2_display_t id, float) -> int32_t {
            return id ? HWC2_ERROR_BAD_DISPLAY : HWC2_ERROR_UNSUPPORTED;
        };
''' + source[end:]
(out/hal).parent.mkdir(parents=True,exist_ok=True)
(out/hal).write_text(source)
cc.insert(cc.index('-I'+str(base23)), '-I'+str(out))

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
body = body.replace(obj,str(out/'service.o'))
extra = []
if present:
    # Keep AOSP's single-display HWC adapter. During callback delivery use the
    # timestamp from the RDMA0 interrupt, independent of when userspace ran.
    path = Path('hardware/interfaces/graphics/composer/2.1/utils/hwc2onfbadapter')
    impl = (path/'HWC2OnFbAdapter.cpp').read_text()
    impl = impl.replace('#include <algorithm>', '''#include <algorithm>
#include <android-base/unique_fd.h>
#include <fcntl.h>
#include <sys/ioctl.h>
#include "chopin-present.h"''')
    start = impl.index('    std::unique_lock<std::mutex>', impl.index('::VsyncThread::vsyncLoop()'))
    impl = impl[:start] + '''    android::base::unique_fd pulseFd(open(K10A_PRESENT_NODE, O_RDONLY | O_CLOEXEC));
    bool seenHardware = false;
    int64_t last = 0;
''' + impl[start:]
    start = impl.index('        // adjust mNextVsync')
    end = impl.index('        lock.lock();', start)
    impl = impl[:start] + '''        bool fire = false;
        if (pulseFd.ok()) {
            k10a_pulse pulse{};
            if (!ioctl(pulseFd.get(), K10A_VSYNC, &pulse) &&
                int64_t(pulse.monotonic_ns) > last && int64_t(pulse.monotonic_ns) <= now()) {
                mNextVsync = pulse.monotonic_ns;
                if (!seenHardware) {
                    ALOGI("K10A physical VSync, period=%u", pulse.period_ns);
                    seenHardware = true;
                }
                fire = true;
            } else if (errno != EINTR) {
                ALOGW("K10A VSync unavailable: %d", errno);
                pulseFd.reset();
            }
        }
        if (!fire) {
            int64_t t = now();
            if (mNextVsync < t) {
                int64_t n = (t - mNextVsync + mPeriod - 1) / mPeriod;
                mNextVsync += mPeriod * n;
            }
            fire = sleepUntil(mNextVsync);
        }
        if (fire) last = mNextVsync;

''' + impl[end:]
    impl = impl.replace('        if (fire) {', '        if (fire && mStarted && mCallbackEnabled) {')
    (out/'HWC2OnFbAdapter.cpp').write_text(impl)
    compile_adapter = list(cc)
    compile_adapter[-1] = str(out/'HWC2OnFbAdapter.cpp')
    compile_adapter.insert(-1, '-I'+str(Path(__file__).resolve().parents[1]/'chopin'))
    swap(compile_adapter,'-o','HWC2OnFbAdapter.o')
    swap(compile_adapter,'-MF','HWC2OnFbAdapter.d')
    extra.append(compile_adapter)
    lib, = [x for x in body.split() if x.endswith('/libhwc2onfbadapter.so')]
    body = body.replace(lib, str(out/'HWC2OnFbAdapter.o'))
(out/'hwc.rsp').write_text(body)
link[link.index(rsp)]='@'+str(out/'hwc.rsp')
original=swap(link,'-o','hwc.unstripped')
if swap(strip,'-i','hwc.unstripped')!=original:
    raise SystemExit('HWC strip path mismatch')
swap(strip,'-o','android.hardware.graphics.composer@2.3-service')
swap(strip,'-d','hwc.d')
for step in (cc, *extra, link, strip):
    env = os.environ.copy()
    while '=' in step[0]:
        k,v=step.pop(0).split('=',1)
        env[k]=v
    subprocess.run(step,env=env,check=True)
