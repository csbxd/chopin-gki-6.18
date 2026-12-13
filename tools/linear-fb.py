"""Build gralloc.default for a fixed single-buffer simpledrm display.

Run in the matching AOSP tree. The input is the trusted Ninja commands for
gralloc.o, framebuffer.o, the unstripped library and the stripped library.
"""
from pathlib import Path
import os
import shlex
import subprocess
import sys

commands, out = (Path(x).resolve() for x in sys.argv[1:3])
cc1, cc2, ld, strip = map(shlex.split, commands.read_text().splitlines())
out.mkdir(parents=True, exist_ok=True)
src = Path('hardware/libhardware/modules/gralloc')
gr = (src/'gralloc.cpp').read_text()
# The allocator process never owns fb0. Only HWC maps the single scanout.
a = gr.index('static int gralloc_alloc_framebuffer_locked(')
b = gr.index('static int gralloc_alloc_buffer(', a)
gr = gr[:a] + gr[b:]
a = gr.index('    int err;\n    if (usage & GRALLOC_USAGE_HW_FB)')
b = gr.index('    if (err < 0)', a)
gr = gr[:a] + '''    if (usage & GRALLOC_USAGE_PROTECTED) return -EINVAL;
    if (usage & GRALLOC_USAGE_HW_FB) {
        if (width != 1080 || height != 2400 ||
            (format != HAL_PIXEL_FORMAT_RGBA_8888 && format != HAL_PIXEL_FORMAT_RGBX_8888))
            return -EINVAL;
        usage = (usage & ~GRALLOC_USAGE_HW_FB) | GRALLOC_USAGE_SW_READ_OFTEN;
    }
    int err = gralloc_alloc_buffer(dev, size, usage, pHandle);
''' + gr[b:]
(out/'gralloc.cpp').write_text(gr)
fb = (src/'framebuffer.cpp').read_text()
a = fb.index('    if (hnd->flags & private_handle_t::PRIV_FLAGS_FRAMEBUFFER)')
b = fb.index('\n}', a)
fb = fb[:a] + '''    constexpr size_t pixels = 1080u * 2400u;
    constexpr size_t bytes = pixels * 4;
    if (!m->framebuffer || !m->framebuffer->base || m->info.xres != 1080 ||
        m->info.yres != 2400 || m->info.bits_per_pixel != 32 ||
        m->finfo.line_length != 4320 || m->finfo.smem_len < bytes ||
        m->info.xoffset || m->info.yoffset || m->info.green.offset != 8 ||
        !((m->info.red.offset == 16 && m->info.blue.offset == 0) ||
          (m->info.red.offset == 0 && m->info.blue.offset == 16)) ||
        hnd->flags || hnd->offset || hnd->size < (int)bytes || !ashmem_valid(hnd->fd) ||
        ashmem_get_size_region(hnd->fd) < (int)bytes)
        return -EINVAL;
    // Never use a virtual address supplied by a different process.
    void* mapping = mmap(nullptr, bytes, PROT_READ, MAP_SHARED, hnd->fd, 0);
    if (mapping == MAP_FAILED) return -errno;
    auto* dst = reinterpret_cast<uint32_t*>(m->framebuffer->base);
    const auto* src = static_cast<const uint32_t*>(mapping);
    if (m->info.red.offset == 16) {
        for (size_t i = 0; i < pixels; i++) {
            uint32_t p = src[i];
            dst[i] = (p & 0xff00ff00u) | ((p & 255u) << 16) | ((p >> 16) & 255u);
        }
    } else {
        memcpy(dst, src, bytes);
    }
    munmap(mapping, bytes);
    static bool posted = false;
    if (!posted) {
        ALOGI("chopin fb posted 1080x2400 red=%u", m->info.red.offset);
        posted = true;
    }
    return 0;''' + fb[b:]
a = fb.index('            int format = (m->info.bits_per_pixel')
b = fb.index('            const_cast<uint32_t&>', a)
fb = fb[:a] + '            int format = HAL_PIXEL_FORMAT_RGBA_8888;\n' + fb[b:]
(out/'framebuffer.cpp').write_text(fb)

def replace(args, flag, path):
    i = args.index(flag) + 1
    old = args[i]
    args[i] = str(out/path)
    return old

rsp = next(x for x in ld if x.startswith('@'))
text = Path(rsp[1:]).read_text()
for cc, name in [(cc1, 'gralloc'), (cc2, 'framebuffer')]:
    assert cc[-1] == str(src/(name+'.cpp'))
    cc[-1] = str(out/(name+'.cpp'))
    old = replace(cc, '-o', name+'.o')
    replace(cc, '-MF', name+'.d')
    assert text.count(old) == 1
    text = text.replace(old, str(out/(name+'.o')))
(out/'gralloc.rsp').write_text(text)
ld[ld.index(rsp)] = '@'+str(out/'gralloc.rsp')
unstripped = replace(ld, '-o', 'gralloc.unstripped')
if replace(strip, '-i', 'gralloc.unstripped') != unstripped:
    raise SystemExit('Mismatched strip input')
replace(strip, '-o', 'gralloc.default.so')
replace(strip, '-d', 'gralloc-strip.d')
for cmd in (cc1, cc2, ld, strip):
    env = os.environ.copy()
    while '=' in cmd[0]:
        k, v = cmd.pop(0).split('=', 1)
        env[k] = v
    subprocess.run(cmd, env=env, check=True)
