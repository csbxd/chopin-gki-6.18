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
dma_heap = '--dma-heap' in sys.argv[3:]
cached = '--cached' in sys.argv[3:]
mapper4 = '--mapper4' in sys.argv[3:]
present = '--present' in sys.argv[3:]
fenced = '--async-primary' in sys.argv[3:]
if fenced and not present:
    raise SystemExit('the async adapter needs K10A display timing')
if present and not mapper4:
    raise SystemExit('--present requires the Gralloc4 transport')
if mapper4 and not cached:
    raise SystemExit('--mapper4 requires cached DMA-BUF')
if cached and not dma_heap:
    raise SystemExit('--cached needs --dma-heap')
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
if dma_heap:
    gr = '#include <linux/dma-heap.h>\n#include <sys/ioctl.h>\n' + gr
    a = gr.index('    fd = ashmem_create_region("gralloc-buffer", size);')
    b = gr.index('    if (err == 0)', a)
    gr = gr[:a] + '''    int heap = open("/dev/dma_heap/system-uncached", O_RDONLY | O_CLOEXEC);
    if (heap < 0) return -errno;
    struct dma_heap_allocation_data req = {};
    req.len = size;
    req.fd_flags = O_RDWR | O_CLOEXEC;
    if (ioctl(heap, DMA_HEAP_IOCTL_ALLOC, &req)) err = -errno;
    close(heap);
    if (err) return err;
    fd = req.fd;
''' + gr[b:]
    gr = gr.replace('const size_t tileWidth = 2;', '''if (width < 1 || height < 1 || width > 32768 || height > 32768)
        return -EINVAL;
    const size_t tileWidth = bytesPerPixel == 3 ? 64 : 64 / bytesPerPixel;''')
    gr = gr.replace('const size_t tileHeight = 2;', 'const size_t tileHeight = 16;')
    gr = gr.replace('    if (usage & GRALLOC_USAGE_PROTECTED)',
                    '    if (size > INT32_MAX - 65536u) return -EINVAL;\n    if (usage & GRALLOC_USAGE_PROTECTED)')
    if 'ashmem_create_region(' in gr or '64 / bytesPerPixel' not in gr:
        raise ValueError('unexpected AOSP allocation path')
if cached:
    gr=gr.replace('/dev/dma_heap/system-uncached','/dev/dma_heap/system')
if mapper4:
    # Mesa's portable Android loader uses gralloc0 only to ask for offsets
    # with usage=0. All actual CPU access is through the Gralloc4 mapper.
    gr = '#include "wire.h"\n' + gr
    pos = gr.index('struct private_module_t HAL_MODULE_INFO_SYM = {')
    gr = gr[:pos] + '''static int describe_yuv(gralloc_module_t const*, buffer_handle_t h,
                        int usage, int, int, int, int, android_ycbcr* out) {
    chopin::Wire w;
    chopin::Layout l;
    if (!out || usage || !chopin::readWire(h, w, l) || !l.chromaStride ||
        !chopin::validSize(h->data[0], l)) return -EINVAL;
    *out = {};
    out->ystride = l.stride;
    out->cstride = l.chromaStride;
    out->chroma_step = chopin::semiPlanar(l) ? 2 : 1;
    out->cr = reinterpret_cast<void*>(uintptr_t(l.vOffset));
    out->cb = reinterpret_cast<void*>(uintptr_t(l.uOffset));
    return 0;
}

static int release_yuv(gralloc_module_t const* mod, buffer_handle_t h) {
    chopin::Wire w;
    chopin::Layout l;
    if (chopin::readWire(h, w, l) && l.chromaStride) return 0;
    return gralloc_unlock(mod, h);
}

''' + gr[pos:]
    gr = gr.replace('.unlock = gralloc_unlock,',
                    '.unlock = release_yuv,\n        .lock_ycbcr = describe_yuv,')
    if gr.count('.lock_ycbcr = describe_yuv,') != 1:
        raise SystemExit('unknown gralloc0 interface')
    if fenced:
        pos = gr.index('struct private_module_t HAL_MODULE_INFO_SYM = {')
        gr = gr[:pos] + 'extern int k10aPerform(const gralloc_module_t*, int, ...);\n' + gr[pos:]
        gr = gr.replace('.unlock = release_yuv,',
                        '.unlock = release_yuv,\n        .perform = k10aPerform,')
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
if dma_heap:
    fb = '#include <linux/dma-buf.h>\n#include <sys/ioctl.h>\n' + fb
    a = fb.index('        hnd->flags || hnd->offset || hnd->size')
    b = fb.index('    static bool posted = false;', a)
    fb = fb[:a] + '''        hnd->flags || hnd->offset || hnd->size < (int)bytes)
        return -EINVAL;
    // The GPU aligns RGBA rows to 64 bytes. simpledrm fb0 is tightly packed.
    constexpr size_t stride = 1088;
    constexpr size_t rows = 2400;
    constexpr size_t mapped = stride * rows * 4;
    if (hnd->size < (int)mapped || lseek(hnd->fd, 0, SEEK_END) < (off_t)mapped ||
        lseek(hnd->fd, 0, SEEK_SET) != 0) return -EINVAL;
    void *mapping = mmap(nullptr, mapped, PROT_READ, MAP_SHARED, hnd->fd, 0);
    if (mapping == MAP_FAILED) return -errno;
    struct dma_buf_sync op = {};
    op.flags = DMA_BUF_SYNC_READ | DMA_BUF_SYNC_START;
    if (ioctl(hnd->fd, DMA_BUF_IOCTL_SYNC, &op)) {
        int result = -errno;
        munmap(mapping, mapped);
        return result;
    }
    auto* dst = reinterpret_cast<uint32_t*>(m->framebuffer->base);
    const auto* src = static_cast<const uint32_t*>(mapping);
    for (size_t y = 0; y < rows; ++y, src += stride, dst += 1080) {
        if (m->info.red.offset == 16) {
            for (size_t x = 0; x < 1080; ++x) {
                uint32_t px = src[x];
                dst[x] = (px & 0xff00ff00u) | ((px & 255u) << 16) | ((px >> 16) & 255u);
            }
        } else {
            memcpy(dst, src, 1080 * 4);
        }
    }
    op.flags = DMA_BUF_SYNC_READ | DMA_BUF_SYNC_END;
    int result = ioctl(hnd->fd, DMA_BUF_IOCTL_SYNC, &op) ? -errno : 0;
    munmap(mapping, mapped);
    if (result) return result;
''' + fb[b:]
    fb=fb.replace('m->finfo.line_length != 4320 || m->finfo.smem_len < bytes',
                  '(m->finfo.line_length != 4320 && m->finfo.line_length != 4352) ||\n'
                  '        m->finfo.smem_len < m->finfo.line_length * 2400u')
    fb=fb.replace('dst += 1080)', 'dst += m->finfo.line_length / 4)')
if cached:
    # simpledrm exposes a delayed shadow framebuffer. Commit the completed
    # frame instead of waiting for the HZ / 20 writeback timer.
    fb = fb.replace('    static bool posted = false;', '''    static bool warned = false;
    if (m->finfo.line_length == 4320 && fsync(m->framebuffer->fd) && !warned) {
        ALOGW("chopin fb sync failed: %d", errno);
        warned = true;
    }
    static bool posted = false;''')
    mapper = (src/'mapper.cpp').read_text()
    begin = mapper.index('    // this is called when a buffer is being locked')
    end = mapper.index('    if (private_handle_t::validate',begin)
    mapper = mapper[:begin]+mapper[end:]
    op='''    if (!(hnd->flags & private_handle_t::PRIV_FLAGS_FRAMEBUFFER)) {
        struct dma_buf_sync op = {};
        op.flags = DMA_BUF_SYNC_RW | DMA_BUF_SYNC_ACTION;
        int ret;
        do { ret = ioctl(hnd->fd, DMA_BUF_IOCTL_SYNC, &op); }
        while (ret < 0 && errno == EINTR);
        if (ret < 0) return -errno;
    }
'''
    lock=mapper.index('    *vaddr = (void*)hnd->base;',mapper.index('int gralloc_lock('))
    mapper=mapper[:lock]+op.replace('SYNC_ACTION','SYNC_START')+mapper[lock:]
    begin=mapper.index('    // we\'re done with a software buffer')
    end=mapper.index('    if (private_handle_t::validate',begin)
    mapper=mapper[:begin]+mapper[end:]
    unlock=mapper.index('    return 0;',mapper.index('int gralloc_unlock('))
    mapper=mapper[:unlock]+'    private_handle_t* hnd = (private_handle_t*)handle;\n'+op.replace(
        'SYNC_ACTION','SYNC_END')+mapper[unlock:]
    (out/'mapper.cpp').write_text('#include <linux/dma-buf.h>\n#include <sys/ioctl.h>\n'+mapper)
if mapper4:
    fb = '#include "wire.h"\n' + fb
    start = fb.index('    if (private_handle_t::validate(buffer)', fb.index('static int fb_post('))
    end = fb.index('    private_module_t* m', start)
    fb = fb[:start] + '''    size_t frame_bytes = 0;
    chopin::Wire w;
    chopin::Layout l;
    if (chopin::readWire(buffer, w, l) && chopin::validSize(buffer->data[0], l) &&
        w.desc.width == 1080 && w.desc.height == 2400 && l.stride == 1088 &&
        (w.desc.format == chopin::RGBA || w.desc.format == chopin::RGBX)) {
        frame_bytes = l.pixels;
    } else if (buffer && buffer->numFds >= 1 && buffer->data[0] >= 0) {
        // Native Arm Mali Gralloc4 private_handle_t: data[0] is the primary DMA-BUF fd!
        // Verify size >= 1088 * 2400 * 4 (10,444,800 bytes) for linear 1080x2400 RGBA/RGBX scanout.
        struct stat st{};
        if (fstat(buffer->data[0], &st) == 0 && st.st_size >= 1088LL * 2400LL * 4LL) {
            frame_bytes = 1088u * 2400u * 4u;
        }
    }
    if (!frame_bytes)
        return -EINVAL;
    private_handle_t frame(buffer->data[0], frame_bytes, 0);
    const private_handle_t* hnd = &frame;
''' + fb[end:]
if present:
    pos = fb.index('static int fb_post(')
    fb = fb[:pos] + '#include "scanout.inc"\n\n' + fb[pos:]
    if fenced:
        fb = fb.replace('#include "scanout.inc"',
                        '#include "scanout.inc"\n#include "frame-queue.inc"')
    pos = fb.index('    float fps  = refreshRate')
    fb = fb[:pos] + '''    if (info.xres == 1080 && info.yres == 2400 &&
        finfo.line_length == 4352 && info.red.offset == 16) {
        displayQueue.connect();
        if (displayQueue.fd >= 0) refreshRate = displayQueue.rate;
    }
''' + fb[pos:]
    pos = fb.index('    for (size_t y = 0; y < rows;')
    fb = fb[:pos] + '''    if (displayQueue.fd >= 0) {
        int err = displayQueue.submit(src, dst);
        op.flags = DMA_BUF_SYNC_READ | DMA_BUF_SYNC_END;
        if (ioctl(hnd->fd, DMA_BUF_IOCTL_SYNC, &op) && !err) err = -errno;
        munmap(mapping, mapped);
        if (err) ALOGE("K10A present failed: %d", err);
        return err;
    }
''' + fb[pos:]
    pos = fb.index('    if (int(info.width) <= 0')
    fb = fb[:pos] + '''    // CSOT K10A's active area, rounded to framebuffer millimetres.
    info.width = 70;
    info.height = 152;
''' + fb[pos:]
(out/'framebuffer.cpp').write_text(fb)

def replace(args, flag, path):
    i = args.index(flag) + 1
    old = args[i]
    args[i] = str(out/path)
    return old

rsp = next(x for x in ld if x.startswith('@'))
text = Path(rsp[1:]).read_text()
sources=[(cc1, 'gralloc'), (cc2, 'framebuffer')]
if cached:
    # All three objects use the same flags in this pinned Soong module.
    mapper_cmd=[s.replace('/gralloc.o','/mapper.o').replace('/gralloc.cpp','/mapper.cpp')
                for s in cc1]
    sources.append((mapper_cmd,'mapper'))
for cc, name in sources:
    if mapper4:
        cc.insert(-1, '-I' + str(Path(__file__).resolve().parents[1]/'chopin/graphics'))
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
for cmd in [row[0] for row in sources]+[ld,strip]:
    env = os.environ.copy()
    while '=' in cmd[0]:
        k, v = cmd.pop(0).split('=', 1)
        env[k] = v
    subprocess.run(cmd, env=env, check=True)
