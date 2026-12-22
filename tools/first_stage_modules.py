"""Install board modules in a private newc image for Android's first-stage modprobe."""
import argparse
import gzip
import hashlib
import json
import os
from pathlib import Path
import re
import stat
import struct
import subprocess as sp
from guest_modules import BOARD_MODULES, CONNECTION_MODULES, BT_MODULES, GPS_MODULES, FM_MODULES, MODEM_MODULES, VCODEC_MODULES, ST21_MODULES, MOTOR_MODULES
from audio_board import AUDIO_MODULES
from guest_modules import SCP_MODULES, PMU_MODULES, PRESENT_MODULES, CPU_MODULES, GOODIX_MODULES
from guest_modules import CAMERA_MODULES, CAMERA_IOMMU_MODULES

WAVE_NAME = 'lib/firmware/aw8697_haptic.bin'
CCU_NAME = 'lib/firmware/chopin-lib3a.ccu'
CCU_SHA256 = 'f48b4c3b5f538f814029124f63d5e879628d7828e960c6e9cae0ca179480a08e'
WAVE_SHA256 = '7e31b22b591d5f45dcf262529b71fd2b5b3277f98553414b54d3b69d7255d4c4'


def check(value, reason):
    if not value:
        raise ValueError(reason)


def check_camera_tables(dist):
    header = Path(__file__).resolve().parents[1] / 'chopin/chopin-sensor-standby.h'
    mode_text=header.with_name('chopin-sensor-modes.h').read_text()
    sections=re.findall(r'static const u32 mode_(\w+)\[\] = \{([^}]*)\}',mode_text)
    check(len(sections)==16,'missing camera modes')
    for label,section in sections:
        words=[int(x,16) for x in re.findall(r'0x[0-9a-f]{6}',section)]
        min_len = 52 if label.startswith('imx355') else 95
        check(len(words) >= min_len and all(w >> 8 != 0x100 for w in words),'bad mode '+label)
        raw=struct.pack(f'<{len(words)}I',*words)
        for name in ('chopin-camera.ko','chopin-iic9.ko'):
            check(raw in (dist/name).read_bytes(),f'{name} lacks the {label} mode')
    for model, count, digits in [('ov64b40sunny',1805,6), ('ov16a1qofilm',553,6),
                                 ('gc02m1sunny',200,4), ('imx355sunny',37,6)]:
        section=header.read_text().split('init_'+model+'[] = {')[1].split('};')[0]
        words=[int(item,16) for item in re.findall(rf'0x[0-9a-f]{{{digits}}}', section)]
        check(len(words)==count, f'unexpected initialization sequence length for {model}')
        raw=struct.pack(f'<{count}I', *words)
        for name in ('chopin-camera.ko','chopin-iic9.ko'):
            check(raw in (dist/name).read_bytes(), f'{name} lacks the {model} sequence')


def read_cpio(data):
    pos=0
    files={}
    while True:
        hdr=data[pos:pos+110]
        check(hdr[:6]==b'070701' and len(hdr)==110,'not newc')
        size=int(hdr[54:62],16)
        nlen=int(hdr[94:102],16)
        start=(pos+110+nlen+3)&~3
        end=(start+size+3)&~3
        check(nlen>=2 and end<=len(data) and data[pos+109+nlen]==0,'invalid cpio record')
        name=data[pos+110:pos+109+nlen].decode()
        if name=='TRAILER!!!':
            check(not size and not any(data[end:]),'data follows cpio trailer')
            return files,pos,end
        check(name not in files and '\0' not in name,'duplicate or invalid cpio name')
        files[name]=(int(hdr[14:22],16),data[start:start+size])
        pos=end


def entry(inode,name,mode,payload):
    filename=name.encode()+b'\0'
    links=2 if stat.S_ISDIR(mode) else 1
    fields=(inode,mode,0,0,links,0,len(payload),0,0,0,0,len(filename),0)
    raw=b'070701'+b''.join(f'{v:08x}'.encode() for v in fields)+filename
    return raw+bytes(-len(raw)%4)+payload+bytes(-len(payload)%4)


def modules(dist,gpu=False,audio=False):
    config=(dist/'kernel_aarch64_dot_config').read_text().splitlines()
    check(all(k in config for k in ('CONFIG_MODULE_SIG_ALL=y','CONFIG_MODULE_SIG_PROTECT=y',
                                    'CONFIG_MODVERSIONS=y','CONFIG_KVM=y','CONFIG_KSU=y')),
          'not a signed GKI host')
    exports={row[1]:int(row[0],16) for row in (line.split() for line in
             (dist/'kernel_aarch64_Module.symvers').read_text().splitlines())}
    load=[Path(path).name for path in BOARD_MODULES]
    if 'CONFIG_COMMON_CLK_MEDIATEK=m' in config:
        check((dist/'chopin-ccf.ko').is_file(),'missing MediaTek clock support')
        load.insert(0,'chopin-ccf.ko')
    if (dist/'chopin-keypad.ko').is_file():
        load.append('chopin-keypad.ko')
    if gpu:
        if os.getenv('CHOPIN_USE_MALI_KBASE') == '1' and (dist/'chopin_mali.ko').is_file():
            load.extend(('chopin-mfg.ko','chopin_mali.ko'))
        else:
            check('CONFIG_DRM_PANFROST=m' in config,'need the ROM driver profile')
            load.extend(('gpu-sched.ko','chopin-mfg.ko','panfrost.ko'))
    load.extend(('8021q.ko','zsmalloc.ko','zram.ko'))
    native_drm = os.getenv('CHOPIN_NATIVE_DRM') == '1' and (dist/'chopin_drm.ko').is_file()
    if (dist/'chopin_vcodec.ko').is_file():
        load.extend(Path(path).name for path in VCODEC_MODULES)
    stock_audio = audio and (dist/'chopin_audio.ko').is_file()
    if stock_audio:
        # Keep the three CCF providers. The stock module supplies all codecs.
        load.extend(Path(p).name for p in AUDIO_MODULES if p.startswith('drivers/clk/'))
    elif audio:
        check('CONFIG_SND_SOC_CS35L41_I2C=m' in config,'need the audio profile')
        if (dist/'snd-soc-mt6359.ko').is_file():
            check('CONFIG_SND_SOC_MT6359=m' in config, 'need the PMIC codec')
            load.append('snd-soc-mt6359.ko')
        load.extend(Path(path).name for path in AUDIO_MODULES)
    if (dist/'chopin-st21nfc.ko').is_file():
        check(audio and 'CONFIG_I2C_MT65XX=m' in config,'need the audio and IIC7 profile')
        load.extend(Path(path).name for path in ST21_MODULES)
    if (dist/'chopin-aw8697.ko').is_file():
        check('chopin-st21nfc.ko' in load,'missing shared IIC clocks')
        load.extend(Path(path).name for path in MOTOR_MODULES)
    if any((dist/Path(p).name).is_file() for p in CAMERA_IOMMU_MODULES):
        check((dist/'chopin-camera.ko').is_file() and 'CONFIG_MTK_IOMMU=m' in config and
              'CONFIG_MTK_SMI=m' in config, 'camera IOMMU module and configuration mismatch')
        load.extend(Path(p).name for p in CAMERA_IOMMU_MODULES)
    if (dist/'chopin-camera.ko').is_file():
        check_camera_tables(dist)
        check('chopin-iic9.ko' in load and 'chopin-st21nfc.ko' in load,
              'camera identification requires both AP buses')
        load.extend(Path(path).name for path in CAMERA_MODULES)
    if native_drm:
        check(('panfrost.ko' in load or 'chopin_mali.ko' in load) and 'CONFIG_FB_SIMPLE=y' in config,
              'the native DRM profile requires GPU and simplefb')
        check('chopin_vcodec.ko' in load, 'native DRM requires chopin_vcodec CMDQ')
        load.append('chopin_drm.ko')
    if 'CONFIG_MTK_COMBO_WIFI=y' in config:
        load.append('rfkill.ko')
        load.extend(Path(path).name for path in CONNECTION_MODULES)
    if 'CONFIG_MTK_BTIF=m' in config:
        check('CONFIG_UHID=y' in config,'missing Android HID support')
        load.append('bluetooth.ko')
        load.extend(Path(path).name for path in BT_MODULES)
    if (dist/'gps_drv_dl_v010.ko').is_file():
        check('conninfra.ko' in load,'GPS data_link requires conninfra')
        load.extend(Path(path).name for path in GPS_MODULES)
    if (dist/'fmradio_drv_connac2x.ko').is_file():
        check('conninfra.ko' in load,'FM radio requires conninfra')
        load.extend(Path(path).name for path in FM_MODULES)
    if (dist/'chopin-scp.ko').is_file():
        check('chopin-keypad.ko' in load,'SCP requires the ROM profile')
        load.extend(Path(path).name for path in SCP_MODULES)
    if stock_audio:
        check(all(n in load for n in ('chopin-et7480.ko','chopin-scp.ko','chopin-iic9.ko')),
              'stock audio needs the AP switch and Core0 transport')
        load.append('chopin_audio.ko')
    if (dist/'chopin-pmu.ko').is_file():
        check('i2c-mt65xx.ko' in load,'the PMU observer needs a real IIC adapter')
        load.extend(Path(path).name for path in PMU_MODULES)
    if (dist/'chopin-present.ko').is_file() and not native_drm:
        check(('panfrost.ko' in load or 'chopin_mali.ko' in load) and 'CONFIG_FB_SIMPLE=y' in config,
              'the K10A swapchain requires the direct framebuffer profile')
        load.extend(Path(path).name for path in PRESENT_MODULES)
    if (dist/'chopin-cpu.ko').is_file():
        check('chopin-present.ko' in load or native_drm, 'CPU observer needs the display profile')
        load.extend(Path(path).name for path in CPU_MODULES)
    if (dist/'chopin-goodix.ko').is_file():
        check('chopin-pmu.ko' in load,'Goodix requires the shared PMU adapter')
        load.extend(Path(path).name for path in GOODIX_MODULES)
    if (dist/'chopin_modem.ko').is_file():
        load.extend(Path(path).name for path in MODEM_MODULES)
    if (dist/'chopin_apusys.ko').is_file():
        load.append('chopin_apusys.ko')
    inventory={}
    deps={}
    release=None
    known={}
    for name in load:
        path=dist/name
        raw=path.read_bytes()
        check(raw[:6]==b'\x7fELF\x02\x01' and raw[18:20]==b'\xb7\0' and
              raw.endswith(b'~Module signature appended~\n'), 'unsigned or foreign '+name)
        def modinfo(field):
            return sp.check_output(['modinfo','-F',field,path],text=True).strip()
        current=modinfo('vermagic').split()[0]
        release=release or current
        check(release==current and release.startswith('6.18.67-android17-6-'),
              'module release mismatch')
        imports=sp.check_output(['modprobe','--show-modversions',path],text=True).splitlines()
        check(len(imports)>1,'missing symbol versions')
        for record in imports:
            crc,symbol=record.split()
            check(exports.get(symbol)==int(crc,16),f'{name}: incompatible {symbol}')
        deps[name]=[dep.replace('-','_') for dep in modinfo('depends').split(',') if dep]
        known[modinfo('name').replace('-','_')]=name
        inventory[name]=raw
    ordered,lines=order_modules(load,known,deps)
    inventory['modules.load']=('\n'.join(ordered)+'\n').encode()
    inventory['modules.dep']=('\n'.join(lines)+'\n').encode()
    for kind in ('alias','softdep','options','blocklist'):
        inventory['modules.'+kind]=b''
    return release,inventory


def order_modules(load,known,deps):
    """Keep independent probes in board order. Refuse missing and cyclic imports."""
    check(len(known)==len(load) and set(known.values())==set(load),'module name collision')
    ordered=[]
    pending=set()
    lines=[]
    def add(name):
        if name in ordered:
            return
        check(name not in pending,'cyclic dependency on '+name)
        pending.add(name)
        direct=[]
        for symbol in deps[name]:
            check(symbol in known,'unpacked dependency '+symbol+' for '+name)
            direct.append(known[symbol])
            add(known[symbol])
        pending.remove(name)
        ordered.append(name)
        lines.append((name+': '+' '.join(direct)).rstrip())
    for name in load:
        add(name)
    return ordered,lines


def confirm(ram,dist):
    content,_,_=read_cpio(ram)
    release,expected=modules(dist,('lib/modules/panfrost.ko' in content or 'lib/modules/chopin_mali.ko' in content),
                             any('lib/modules/'+n in content for n in ('mt6893-mt6359.ko','chopin_audio.ko')))
    names={n[len('lib/modules/'):]:payload for n,(mode,payload) in content.items()
           if n.startswith('lib/modules/') and stat.S_ISREG(mode)}
    check(names==expected,'packed modules differ from Kleaf dist')
    if b'firmware=chopin-lib3a.ccu' in names.get('chopin-camera.ko', b''):
        check(CCU_NAME in content and stat.S_ISREG(content[CCU_NAME][0]) and
              hashlib.sha256(content[CCU_NAME][1]).hexdigest()==CCU_SHA256, 'CCU firmware mismatch')
    if 'chopin-aw8697.ko' in names:
        check(WAVE_NAME in content and stat.S_ISREG(content[WAVE_NAME][0]) and
              hashlib.sha256(content[WAVE_NAME][1]).hexdigest()==WAVE_SHA256, 'AW8697 wave file mismatch')
    check(b'init.mt6893.usb.rc' in content['system/bin/init'][1] and
          b'setprop sys.usb.controller "11201000.mtu3_0"' in content['chopin-graphics.erofs'][1],
          'missing USB controller overlay')
    image=gzip.decompress((dist/'Image.gz').read_bytes())
    check(b'Linux version '+release.encode()+b' ' in image,'wrong kernel release')
    return b''.join(blob for name,blob in names.items() if name.endswith('.ko'))


def main():
    p=argparse.ArgumentParser(description=__doc__)
    p.add_argument('--gpu', action='store_true', help='load the verified G77 modules before Android')
    p.add_argument('--audio',action='store_true',help='also load the speaker card at boot')
    p.add_argument('--waves',type=Path,help='private matching vendor AW8697 firmware')
    p.add_argument('--ccu',type=Path,help='private matching K10A vendor lib3a.ccu')
    for field in ('dist','ramdisk','output'):
        p.add_argument(field,type=Path)
    args=p.parse_args()
    ram=gzip.decompress(args.ramdisk.read_bytes())
    existing,pos,end=read_cpio(ram)
    check(stat.S_ISDIR(existing['lib'][0]) and not any(
          n=='lib/modules' or n.startswith('lib/modules/') for n in existing),'module path occupied')
    release,files=modules(args.dist,args.gpu,args.audio)
    parts=[ram[:pos],entry(0x70000,'lib/modules',stat.S_IFDIR|0o755,b'')]
    check(bool(args.ccu)==(b'firmware=chopin-lib3a.ccu' in files.get('chopin-camera.ko',b'')),
          'camera controller and private CCU firmware must match')
    if args.ccu:
        check(CCU_NAME not in existing and stat.S_ISDIR(existing['lib/firmware'][0]),'CCU path')
        blob=args.ccu.read_bytes()
        check(hashlib.sha256(blob).hexdigest()==CCU_SHA256,'wrong CCU firmware')
        parts.append(entry(0x6fffe,CCU_NAME,stat.S_IFREG|0o600,blob))
    check(bool(args.waves)==('chopin-aw8697.ko' in files), 'driver and wave file must match')
    if args.waves:
        check(WAVE_NAME not in existing and stat.S_ISDIR(existing['lib/firmware'][0]),'firmware path')
        blob=args.waves.read_bytes()
        check(hashlib.sha256(blob).hexdigest()==WAVE_SHA256,'unexpected motor firmware')
        parts.append(entry(0x6ffff,WAVE_NAME,stat.S_IFREG|0o644,blob))
    for i,(name,data) in enumerate(files.items(),1):
        parts.append(entry(0x70000+i,'lib/modules/'+name,stat.S_IFREG|0o644,data))
    parts.append(ram[pos:end])
    out=b''.join(parts)
    confirm(out,args.dist)
    packed=gzip.compress(out+bytes(-len(out)%512),compresslevel=6,mtime=0)
    check(len(packed)<48*1024**2,'outside verified ramdisk size')
    with args.output.open('xb') as f:
        f.write(packed)
    print(json.dumps(dict(release=release,ramdisk_bytes=len(packed),
          modules={k:hashlib.sha256(v).hexdigest() for k,v in files.items() if k.endswith('.ko')}),
          indent=2))


if __name__=='__main__':
    main()
