"""Compile the K10A Gralloc4 service, passthrough mapper and native smoke test.

Run inside the corresponding Android tree. Supply the trusted directory of
Soong commands used for legacy-ui, compose-fb and linear-fb, then an output
directory outside the product. No Android build outputs are overwritten.
"""
from pathlib import Path
import os
import shlex
import subprocess
import sys

commands, out = (Path(x).resolve() for x in sys.argv[1:3])
out.mkdir(parents=True, exist_ok=True)
source = Path(__file__).resolve().parent.parent / 'chopin/graphics'

def lines(name):
    return list(map(shlex.split, (commands/(name+'.commands')).read_text().splitlines()))

def rsp(cmd):
    return next(t for t in cmd if t.startswith('@'))

def args(cmd):
    return shlex.split(Path(rsp(cmd)[1:]).read_text())

def run(cmd):
    env = os.environ.copy()
    while '=' in cmd[0]:
        k, v = cmd.pop(0).split('=', 1)
        env[k] = v
    subprocess.run(cmd, env=env, check=True)

def replace(cmd, opt, path):
    cmd[cmd.index(opt)+1] = str(out/path)

ui = lines('libui')
index, = [i for i, c in enumerate(ui) if '-c' in c and 'android_vendor_arm64' in ' '.join(c)]
compiler, ui_link = ui[index:index+2]
if not compiler[-1].endswith('/GraphicBufferMapper.cpp'):
    raise SystemExit('unexpected libui compile command')
shared = [s for s in args(ui_link) if Path(s).name in {
    'libgralloctypes.so', 'liblog.so', 'libsync.so', 'libutils.so', 'libcutils.so',
    'libhidlbase.so', 'libc++.so', 'libc.so', 'libm.so', 'libdl.so',
    'android.hardware.graphics.mapper@4.0.so', 'android.hardware.graphics.allocator@4.0.so'}]
if len(shared) != 12:
    raise SystemExit('unexpected vendor graphics library set')

def build(name, filename, library=False):
    cc = list(compiler)
    cc[-1] = str(source/(name+'.cpp'))
    replace(cc, '-o', name+'.o')
    replace(cc, '-MF', name+'.d')
    run(cc)
    ld, strip = lines('gralloc' if library else 'hwc')[-2:]
    if library:
        ld[ld.index('-Wl,-soname,gralloc.default.so')] = '-Wl,-soname,' + filename
    deps = [x for x in args(ld) if x.endswith('.a') or x.startswith('-Wl,')]
    deps[:0] = [x for x in args(ui_link) if 'libclang_rt.ubsan_minimal-' in x]
    data = [str(out/(name+'.o')), *deps, '-Wl,--as-needed', *shared]
    response = out/(name+'.rsp')
    response.write_text(shlex.join(data))
    ld[ld.index(rsp(ld))] = '@'+str(response)
    replace(ld, '-o', name+'.unstripped')
    run(ld)
    replace(strip, '-i', name+'.unstripped')
    replace(strip, '-o', filename)
    replace(strip, '-d', name+'-strip.d')
    run(strip)

if len(sys.argv) == 3 or 'allocator' in sys.argv[3:]:
    build('allocator', 'android.hardware.graphics.allocator@4.0-service-mediatek')
if len(sys.argv) == 3 or 'mapper' in sys.argv[3:]:
    build('mapper', 'android.hardware.graphics.mapper@4.0-impl-mediatek.so', True)
if len(sys.argv) == 3 or 'check' in sys.argv[3:]:
    build('check', 'graphics-check')
