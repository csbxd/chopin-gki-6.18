"""Build the standalone EGL probe with trusted matching Android libui commands."""
import os
from pathlib import Path
import shlex
import subprocess
import sys

if len(sys.argv) != 3:
    raise SystemExit("Run from the AOSP root with libui.commands and softpipe/egl paths")
tests = Path(__file__).resolve().parents[1] / 'test'
out = Path(sys.argv[2]).resolve()
clang = Path(os.environ['NDK']) / 'toolchains/llvm/prebuilt/linux-x86_64/bin/aarch64-linux-android35-clang'
commands = [shlex.split(c) for c in Path(sys.argv[1]).read_text().splitlines()]
cc, = [c for c in commands if c and c[-1].endswith('/GraphicBufferMapper.cpp')
       and '-D__ANDROID_VENDOR__' not in c]
if cc[0].startswith('PWD='):
    cc.pop(0)
cc = [x.replace('android29', 'android35') for x in cc]
cc[-1] = str(tests / 'egl-linear.cpp')
obj = out.parent / 'egl-linear.o'
cc[cc.index('-o') + 1] = str(obj)
cc[cc.index('-MF') + 1] = str(obj.with_suffix('.d'))
subprocess.run(cc + ['-fno-lto', '-fno-sanitize=all'], check=True)
subprocess.run([clang, '-Wall', '-Wextra', '-Werror', '-O2', tests / 'egl-import.c', obj,
                '-Lout/target/product/chopin/system/lib64', '-lui', '-lutils', '-lcutils',
                '-l:libc++.so', '-L' + str(out), '-lEGL_mesa', '-lGLESv2_mesa', '-lnativewindow',
                '-ldl', '-Wl,--allow-shlib-undefined', '-o', out / 'egl-import'], check=True)
