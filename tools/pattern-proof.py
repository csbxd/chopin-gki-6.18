"""Compare the synthetic scroll/Pattern activity with Android and active fb0.

Do not save pixels. Read the legacy buffer only when it is being scanned.
"""
import json
import os
import struct
import subprocess

adb = ['adb', '-s', os.environ['ANDROID_SERIAL'], 'exec-out']
def command(s):
    return subprocess.check_output([*adb,s], timeout=8)

def guard():
    check = command('test "$(getprop ro.product.device)" = chopin && '
                    'test "$(getprop ro.boot.slot_suffix)" = _a && '
                    'dumpsys window | grep mCurrentFocus | '
                    'grep -q "org.chopinlab.scroll/.*Pattern" && echo pattern')
    if check.strip() != b'pattern':
        raise RuntimeError("test activity not focused")

def compare(pixels, stride, bgra):
    if len(pixels) != 2400 * stride:
        raise RuntimeError('unexpected buffer dimensions')
    exact,close,swapped,left,right = 0,0,0,0,0
    worst=0
    for j in range(12):
        for i in range(12):
            ref=(29 + 13*i, 34 + 11*j, 49 + 8*((i*5+j*3)%13))
            off=(j*200+100)*stride+(i*90+45)*4
            rgb=tuple(pixels[off:off+3])
            if bgra:
                rgb=rgb[::-1]
            error=max(abs(a-b) for a,b in zip(rgb,ref))
            worst=max(error,worst)
            exact+=rgb==ref
            close+=error<=3
            swapped+=rgb[::-1]==ref and ref[0]!=ref[2]
            left+=i<6 and error<=3
            right+=i>=6 and error<=3
    return dict(points=144,exact=exact,within_three=close,red_blue_swapped=swapped,
                left=left,right=right,worst_channel_error=worst)

guard()
screen=command("screencap")
if struct.unpack_from('<III',screen) not in ((1080,2400,1),(1080,2400,2)):
    raise RuntimeError("expected RGBA/X 1080x2400")
start=len(screen)-1080*2400*4
if start not in (12,16):
    raise RuntimeError("unknown screencap header")
out={'composite':compare(screen[start:],4320,False)}
del screen
guard()
if b'left=7,1,4352,' in command('head -1 /sys/firmware/chopin_scanout'):
    out['legacy_scanout']=compare(command('dd if=/dev/graphics/fb0 bs=4352 count=2400 2>/dev/null'),
                                   4352,True)
guard()
print(json.dumps(out,indent=2))
