"""Stage the optional pinned MT6893 fullmac port for one Kleaf build."""
from contextlib import contextmanager
import hashlib
import io
import os
from pathlib import Path
import shutil
import subprocess
import tarfile

REV = 'db705ec9e0791ddf3792f6dcd66daa8e9ae55f40'
DIGEST = '45531ddc5822f08339f4357784cc6d2576e3c5de1e9e0d3efcb85cd982b74562'
BT_DIGEST = '690a66ab34b1798f29ba465b15bba19ee08f315f5e3af3d12818f00e6de4b337'
GPS_DIGEST = '8ba95a716ae7eabba092a8c40a4be0b966834e0bc22abd52c22429281ca57a5f'
FM_DIGEST = '2080fb43968c471b955854bb33629ba9007af6726e9b408b727d4336f7e57a44'
MODEM_DIGEST = 'd437760b5ff23ab9fa520b6302075d2746840bc6965f8cb081ddff5d238cc522'
APUSYS_DIGEST='5620a274a85b9dd76180894d0b795d8d411215d3b6a4752cf867c7023aeeb2cc'
MALI_DIGEST='4aba2962fd9a69ce422b43b1a4e324fed75ecaab83d5e72a1106251bf3db910f'
VCODEC_DIGEST = '3a3da40aeab03bc57589a3fa15bb8d8ad44be064e35bd88f4da8afc133efada2'
DRM_ARCHIVE = 'drm_v39.tar'
DRM_DIGEST = '23cce19af73b4f3b6fec6f6b0d3141dfb1e411596a436803a467da0ad9f5e257'
AUDIO_V2_DIGEST = '9fa717e09b6a00bf8adc3f5144c413ffa106c0e405c4c58520be4a3041d35e65'
SUB = 'drivers/misc/mediatek'
PARTS = [SUB + '/' + path for path in ('connectivity', 'clkbuf', 'include')]


@contextmanager
def stage_wlan(common):
    archive = os.getenv('CHOPIN_WLAN_TAR')
    if not archive:
        yield
        return
    if os.getenv('VARIANT') != 'chopin':
        raise ValueError('wireless staging requires VARIANT=chopin')
    data = Path(archive).read_bytes()
    if hashlib.sha256(data).hexdigest() != DIGEST:
        raise ValueError('expected pinned MT6891-Mainline archive ' + REV)
    donor = common / SUB
    kconfig = donor.parent / 'Kconfig'
    make = donor.parent / 'Makefile'
    modules = common / 'bazel/modules_private.bzl'
    regulator = common / 'drivers/regulator/mt6359-regulator.c'
    saved = {f: f.read_bytes() for f in (kconfig, make, modules, regulator)}
    rfkill = b'    "net/rfkill/rfkill.ko",\n'
    if saved[modules].count(rfkill) != 1:
        raise ValueError('unexpected Kleaf module list')
    donor.mkdir()
    try:
        with tarfile.open(fileobj=io.BytesIO(data), mode='r:') as tar:
            for member in tar:
                if member.isdir():
                    continue
                if not member.isfile() or not any(member.name.startswith(d + '/') for d in PARTS):
                    raise ValueError('unexpected archive path')
                tar.extract(member, common, filter='data')
        patch = Path(__file__).resolve().parents[1]/'patches/chopin-wlan.patch'
        subprocess.run(['git','apply',patch], cwd=common, check=True)
        kconfig.write_bytes(saved[kconfig] + b'\nsource "drivers/misc/mediatek/connectivity/Kconfig"\n')
        make.write_bytes(saved[make] + b'\nobj-$(CONFIG_MTK_COMBO) += mediatek/connectivity/\n')
        if os.getenv('CHOPIN_GUESTS')=='layout':
            subprocess.run(['git','apply',patch.with_name('chopin-radio-modules.patch')],
                           cwd=common, check=True)
            subprocess.run(["git","apply",patch.with_name("chopin-conn-init.patch")],
                           cwd=common, check=True)
            if bt:=os.getenv('CHOPIN_BT_TAR'):
                payload=Path(bt).read_bytes()
                if hashlib.sha256(payload).hexdigest()!=BT_DIGEST:
                    raise ValueError('expected pinned MT6893 BTIF archive')
                with tarfile.open(fileobj=io.BytesIO(payload),mode='r:') as src:
                    for item in src:
                        if item.isdir():
                            continue
                        if not item.isfile() or not item.name.startswith(SUB+'/btif/'):
                            raise ValueError('unexpected BTIF archive path')
                        src.extract(item,common,filter='data')
                with kconfig.open('a') as out:
                    print('source "drivers/misc/mediatek/btif/Kconfig"',file=out)
                with make.open('a') as out:
                    print('obj-$(CONFIG_MTK_BTIF) += mediatek/btif/',file=out)
                subprocess.run(['git','apply',patch.with_name('chopin-bt.patch')],
                               cwd=common,check=True)
            if gps:=os.getenv('CHOPIN_GPS_TAR'):
                gpayload=Path(gps).read_bytes()
                if hashlib.sha256(gpayload).hexdigest()!=GPS_DIGEST:
                    raise ValueError('expected pinned MT6893 GPS data_link archive')
                with tarfile.open(fileobj=io.BytesIO(gpayload),mode='r:') as gsrc:
                    for item in gsrc:
                        if item.isdir():
                            continue
                        if not item.isfile() or not item.name.startswith(SUB+'/connectivity/gps/'):
                            raise ValueError('unexpected GPS archive path')
                        gsrc.extract(item,common,filter='data')
                conn_mk=common/SUB/'connectivity/Makefile'
                with conn_mk.open('a') as out:
                    print('obj-y += gps/data_link/',file=out)
            if fm:=os.getenv('CHOPIN_FM_TAR'):
                fpayload=Path(fm).read_bytes()
                if hashlib.sha256(fpayload).hexdigest()!=FM_DIGEST:
                    raise ValueError('expected pinned MT6635 FM archive')
                with tarfile.open(fileobj=io.BytesIO(fpayload),mode='r:') as fsrc:
                    for item in fsrc:
                        if item.isdir():
                            continue
                        if not item.isfile() or not item.name.startswith(SUB+'/connectivity/fmradio/'):
                            raise ValueError('unexpected FM archive path')
                        fsrc.extract(item,common,filter='data')
                conn_mk=common/SUB/'connectivity/Makefile'
                with conn_mk.open('a') as out:
                    print('obj-y += fmradio/',file=out)
            if modem:=os.getenv('CHOPIN_MODEM_TAR'):
                mpayload=Path(modem).read_bytes()
                if hashlib.sha256(mpayload).hexdigest()!=MODEM_DIGEST:
                    raise ValueError('expected pinned MT6893 modem archive')
                with tarfile.open(fileobj=io.BytesIO(mpayload),mode='r:') as msrc:
                    for item in msrc:
                        if item.isdir():
                            continue
                        if not item.isfile() or not item.name.startswith(SUB+'/chopin_modem/'):
                            raise ValueError('unexpected modem archive path')
                        msrc.extract(item,common,filter='data')
                with make.open('a') as out:
                    print('obj-y += mediatek/chopin_modem/',file=out)
            if vcodec:=os.getenv('CHOPIN_VCODEC_TAR'):
                vpayload=Path(vcodec).read_bytes()
                if hashlib.sha256(vpayload).hexdigest()!=VCODEC_DIGEST:
                    raise ValueError('expected pinned MT6893 vcodec archive')
                with tarfile.open(fileobj=io.BytesIO(vpayload),mode='r:') as vsrc:
                    for item in vsrc:
                        if item.isdir():
                            continue
                        if not item.isfile() or not item.name.startswith(SUB+'/chopin_vcodec/'):
                            raise ValueError('unexpected vcodec archive path')
                        vsrc.extract(item,common,filter='data')
                # Preserve VB2 capture mappings until the VDEC reference is released.
                subprocess.run(['git', 'apply', patch.with_name('chopin-vcodec-dpb.patch')],
                               cwd=common, check=True)
                shutil.copyfile(Path(__file__).resolve().parents[1]/'chopin/chopin-vdec-dpb.h',
                                common/SUB/'chopin_vcodec/mtk-vcodec/chopin-vdec-dpb.h')
                # Build against the paired mailbox headers, not upstream CMDQ.
                if os.getenv('CHOPIN_CAM_MM') == '1':
                    provider = common / SUB / 'chopin_vcodec'
                    for name in ('chopin-mdp-gce.c', 'chopin-mdp-gce.h'):
                        shutil.copyfile(Path(__file__).resolve().parents[1]/'chopin'/name, provider/name)
                    with (provider/'Makefile').open('a') as out:
                        print('\nchopin_vcodec-y += chopin-mdp-gce.o',file=out)
                with make.open('a') as out:
                    print('obj-y += mediatek/chopin_vcodec/',file=out)
            if mali:=os.getenv('CHOPIN_MALI_TAR'):
                mpayload=Path(mali).read_bytes()
                if hashlib.sha256(mpayload).hexdigest()!=MALI_DIGEST:
                    raise ValueError('expected pinned MT6893 mali r32p1 archive')
                with tarfile.open(fileobj=io.BytesIO(mpayload),mode='r:') as msrc:
                    for item in msrc:
                        if item.isdir():
                            continue
                        if not item.isfile() or not item.name.startswith(SUB+'/chopin_mali/'):
                            raise ValueError('unexpected mali archive path')
                        msrc.extract(item,common,filter='data')
                with make.open('a') as out:
                    print('obj-y += mediatek/chopin_mali/',file=out)
            if apu:=os.getenv('CHOPIN_APUSYS_TAR'):
                apayload=Path(apu).read_bytes()
                if hashlib.sha256(apayload).hexdigest()!=APUSYS_DIGEST:
                    raise ValueError('expected pinned MT6893 apusys archive')
                with tarfile.open(fileobj=io.BytesIO(apayload),mode='r:') as asrc:
                    for item in asrc:
                        if item.isdir():
                            continue
                        if not item.isfile() or not item.name.startswith(SUB+'/chopin_apusys/'):
                            raise ValueError('unexpected apusys archive path')
                        asrc.extract(item,common,filter='data')
                with make.open('a') as out:
                    print('obj-y += mediatek/chopin_apusys/',file=out)
            if audio:=os.getenv('CHOPIN_AUDIO_V2_TAR'):
                if not os.getenv('CHOPIN_AUDIO_TAR') or any(
                        os.getenv('CHOPIN_'+key) != '1'
                        for key in ('ROM','MIC','HAPTIC','SCP','HF','PMU')):
                    raise ValueError('stock audio requires clocks, codec, Type-C and HF')
                payload=Path(audio).read_bytes()
                if hashlib.sha256(payload).hexdigest()!=AUDIO_V2_DIGEST:
                    raise ValueError('expected pinned audio_v2.tar')
                with tarfile.open(fileobj=io.BytesIO(payload),mode='r:') as src:
                    for item in src:
                        if not item.isfile() or not item.name.startswith(SUB+'/chopin_audio/'):
                            raise ValueError('unexpected audio archive path')
                        src.extract(item,common,filter='data')
                with make.open('a') as out:
                    print('obj-y += mediatek/chopin_audio/',file=out)
            if drm:=os.getenv('CHOPIN_DRM_TAR'):
                dpayload=Path(drm).read_bytes()
                if hashlib.sha256(dpayload).hexdigest()!=DRM_DIGEST:
                    raise ValueError(f'expected pinned MT6893 DRM archive {DRM_ARCHIVE}')
                with tarfile.open(fileobj=io.BytesIO(dpayload),mode='r:') as dsrc:
                    for item in dsrc:
                        if item.isdir():
                            continue
                        if not item.isfile() or not item.name.startswith(SUB+'/chopin_drm/'):
                            raise ValueError('unexpected drm archive path')
                        dsrc.extract(item,common,filter='data')
                with make.open('a') as out:
                    print('obj-y += mediatek/chopin_drm/',file=out)
        else:
            modules.write_bytes(saved[modules].replace(rfkill, b''))
        yield
    finally:
        for path, content in saved.items():
            if path.read_bytes() != content:
                path.write_bytes(content)
        shutil.rmtree(donor)
