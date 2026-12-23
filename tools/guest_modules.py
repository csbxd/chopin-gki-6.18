"""Match Kleaf's module inventory to the optional expanded guest profile."""
from contextlib import contextmanager
import os
from pathlib import Path
import subprocess
from audio_board import AUDIO_MODULES, stage_audio

# Keep drivers in first-stage order. They are signed in the same Kleaf invocation
# as the kernel and packaged into the board ramdisk, never the generic Image.
BOARD_MODULES = (
    'drivers/clk/mediatek/clk-chopin.ko',
    'drivers/cpuidle/chopin-idle.ko',
    'drivers/power/supply/chopin-battery.ko',
    'drivers/power/supply/chopin-usb-detect.ko',
    'drivers/input/touchscreen/chopin-touch.ko',
    'drivers/firmware/chopin-session.ko',
)
PREFIX='drivers/misc/mediatek/connectivity/'
CONNECTION_MODULES = (
    'net/wireless/cfg80211.ko',
    PREFIX+'connadp/connadp.ko',
    PREFIX+'connfem/connfem.ko',
    PREFIX+'wlan_adaptor/wmt_chrdev_wifi.ko',
    PREFIX+'conninfra/conninfra.ko',
    PREFIX+'wlan_drv_gen4m/wlan_drv_gen4m_6893.ko',
)


ST21_MODULES = ('drivers/i2c/busses/i2c-mt65xx.ko', 'drivers/misc/chopin-st21nfc.ko')
MOTOR_MODULES = (
    'drivers/i2c/busses/chopin-iic9.ko',
    'drivers/input/misc/chopin-aw8697.ko',
    'drivers/misc/chopin-et7480.ko',
    'drivers/misc/chopin-fastchg.ko',
    'drivers/misc/chopin-st54spi.ko',
)
SCP_MODULES = ('drivers/misc/chopin-scp.ko',)
PMU_MODULES = ('drivers/misc/chopin-pmu.ko', 'drivers/misc/chopin-irtx.ko')
PRESENT_MODULES = ('drivers/misc/chopin-present.ko',)
CPU_MODULES = ('drivers/misc/chopin-cpu.ko',)
GOODIX_MODULES = ('drivers/misc/chopin-goodix.ko',)
CAMERA_MODULES = ('drivers/misc/chopin-camera.ko',)
CAMERA_IOMMU_MODULES = ('drivers/memory/mtk-smi.ko','drivers/iommu/mtk_iommu.ko')
ROM_MODULES=(
    'drivers/input/keyboard/chopin-keypad.ko',
    'drivers/clk/mediatek/chopin-mfg.ko',
    'drivers/gpu/drm/scheduler/gpu-sched.ko',
    'drivers/gpu/drm/panfrost/panfrost.ko',
)
BT_MODULES=(
    'drivers/misc/mediatek/btif/common/btif_drv.ko',
    PREFIX+'bt/mt66xx/btif/bt_drv_6893.ko',
)
GPS_MODULES=(
    PREFIX+'gps/data_link/gps_drv_dl_v010.ko',
)
FM_MODULES=(
    PREFIX+'fmradio/fmradio_drv_connac2x.ko',
)
MODEM_MODULES=(
    'drivers/misc/mediatek/chopin_modem/chopin_modem.ko',
)
VCODEC_MODULES=(
    'drivers/misc/mediatek/chopin_vcodec/chopin_vcodec.ko',
)
MALI_MODULES=(
    'drivers/misc/mediatek/chopin_mali/chopin_mali.ko',
)
APUSYS_MODULES=(
    'drivers/misc/mediatek/chopin_apusys/chopin_apusys.ko',
)
DRM_MODULES=(
    'drivers/misc/mediatek/chopin_drm/chopin_drm.ko',
)


def inventory(original,layout=False,connectivity=False,rom=False):
    result=original
    for module,expected in (('drivers/block/zram/zram.ko',2),
                            ('mm/zsmalloc.ko',2), ('net/8021q/8021q.ko',1)):
        if layout:
            continue
        row=f'    "{module}",\n'.encode()
        if result.count(row)!=expected:
            raise ValueError('unexpected module inventory for '+module)
        result=result.replace(row,b'')
    after=b'    "drivers/usb/class/cdc-acm.ko",\n'
    new=b'    "drivers/usb/gadget/udc/dummy_hcd.ko",\n'
    if result.count(after)!=1 or new in result:
        raise ValueError('unexpected USB module inventory')
    result=result.replace(after,after+new)
    if layout:
        start=result.index(b'_COMMON_GKI_MODULES_LIST = [')
        end=result.index(b'\n]',start)
        unit=result[start:end].splitlines()
        drivers=BOARD_MODULES+(CONNECTION_MODULES if connectivity else ())
        if os.getenv('CHOPIN_CCF')=='1':
            drivers+=('drivers/clk/mediatek/chopin-ccf.ko',)
        if rom:
            drivers+=ROM_MODULES
            if os.getenv('CHOPIN_BT_TAR'):
                drivers+=BT_MODULES
            if os.getenv('CHOPIN_GPS_TAR'):
                drivers+=GPS_MODULES
            if os.getenv('CHOPIN_FM_TAR'):
                drivers+=FM_MODULES
            if os.getenv('CHOPIN_MODEM_TAR'):
                drivers+=MODEM_MODULES
            if os.getenv('CHOPIN_VCODEC_TAR'):
                drivers+=VCODEC_MODULES
            if os.getenv('CHOPIN_MALI_TAR'):
                drivers+=MALI_MODULES
            if os.getenv('CHOPIN_APUSYS_TAR'):
                drivers+=APUSYS_MODULES
            if os.getenv('CHOPIN_DRM_TAR'):
                drivers+=DRM_MODULES
            if os.getenv('CHOPIN_AUDIO_TAR'):
                drivers+=AUDIO_MODULES
                if os.getenv('CHOPIN_AUDIO_V2_TAR'):
                    drivers+=('drivers/misc/mediatek/chopin_audio/chopin_audio.ko',)
            if os.getenv('CHOPIN_MIC')=='1':
                from mic_board import CODEC
                drivers+=(CODEC,)
            if os.getenv('CHOPIN_ST21')=='1':
                drivers+=ST21_MODULES
            if os.getenv('CHOPIN_HAPTIC')=='1':
                drivers+=MOTOR_MODULES
            if os.getenv('CHOPIN_PMU')=='1':
                drivers+=PMU_MODULES
            if os.getenv('CHOPIN_PRESENT')=='1':
                drivers+=PRESENT_MODULES
            if os.getenv('CHOPIN_CPU_OBSERVE')=='1':
                drivers+=CPU_MODULES
            if os.getenv('CHOPIN_GOODIX')=='1':
                drivers+=GOODIX_MODULES
            if os.getenv('CHOPIN_CAMERA_ID')=='1':
                drivers+=CAMERA_MODULES
                if os.getenv('CHOPIN_CAM_MM')=='1':
                    drivers+=CAMERA_IOMMU_MODULES
            if os.getenv('CHOPIN_SCP')=='1':
                drivers+=SCP_MODULES
        additions=[f'    "{path}",'.encode() for path in drivers]
        if any(line in unit for line in additions):
            raise ValueError('duplicate board module')
        for line in additions:
            pos=next((i for i,row in enumerate(unit) if row.startswith(b'    "') and row>line),len(unit))
            unit.insert(pos,line)
        result=result[:start]+b'\n'.join(unit)+result[end:]
    return result


@contextmanager
def stage_guests(common):
    if os.getenv('CHOPIN_GUESTS') not in ('1','layout'):
        yield
        return
    if os.getenv('VARIANT')!='chopin':
        raise ValueError('guest profile requires VARIANT=chopin')
    listing=common/'bazel/modules_private.bzl'
    saved=listing.read_bytes()
    layout=os.getenv('CHOPIN_GUESTS')=='layout'
    rom=os.getenv('CHOPIN_ROM')=='1'
    updated=inventory(saved,layout,bool(os.getenv('CHOPIN_WLAN_TAR')),rom)
    patch=Path(__file__).resolve().parents[1]/'patches/chopin-gki-layout.patch'
    if layout:
        subprocess.run(['git','apply',patch],cwd=common,check=True)
    try:
        listing.write_bytes(updated)
        with stage_rom(common,rom), stage_audio(common):
            yield
    finally:
        listing.write_bytes(saved)
        if layout:
            subprocess.run(['git','apply','-R',patch],cwd=common,check=True)


@contextmanager
def stage_rom(common,enabled):
    if not enabled:
        yield
        return
    root=Path(__file__).resolve().parents[1]
    patch=root/'patches/chopin-g77.patch'
    created=[]
    saved={}
    subprocess.run(['git','apply',patch],cwd=common,check=True)
    try:
        local=ROM_MODULES[:2]
        if os.getenv('CHOPIN_CPU_OBSERVE')=='1':
            local+=CPU_MODULES
            header=common/'drivers/misc/chopin-cpu-rails.h'
            with header.open('xb') as dest:
                created.append(header)
                dest.write((root/'chopin'/header.name).read_bytes())
        if os.getenv('CHOPIN_ST21')=='1':
            local+=ST21_MODULES[1:]
        if os.getenv('CHOPIN_HAPTIC')=='1':
            local+=MOTOR_MODULES
            for item in ('chopin-sensor-standby.h','chopin-sensor-modes.h','chopin-ov-modes.h'):
                header = (common / MOTOR_MODULES[0]).with_name(item)
                with header.open('xb') as dest:
                    created.append(header)
                    dest.write((root/'chopin'/header.name).read_bytes())
        if os.getenv('CHOPIN_PMU')=='1':
            local+=PMU_MODULES
        if os.getenv('CHOPIN_GOODIX')=='1':
            local+=GOODIX_MODULES
        if os.getenv('CHOPIN_CAMERA_ID')=='1':
            local+=CAMERA_MODULES
            for filename in ('chopin-receiver.h','chopin-sensor-info.h','chopin-sensor-standby.h',
                             'chopin-cam-heap.h','chopin-cam-mdp.h','chopin-cam-dma.h',
                             'chopin-cam-iova.h','chopin-cam-raw.h','chopin-cam-irq.h',
                             'chopin-cam-isp.h','chopin-cam-image.h','chopin-cam-event.h',
                             'chopin-cam-dip.h','chopin-dip-settings.h','chopin-cam-queue.h',
                             'chopin-cam-cmdq.h','chopin-cmdq-data.h','chopin-cam-meta.h',
                             'chopin-cam-rsc.h','chopin-cam-af.h','chopin-cam-link.h','chopin-mdp-gce.h','chopin-cam-async.h',
                             'chopin-cam-mfb.h','chopin-cam-apu.h',
                             'chopin-cam-order.h','chopin-cam-valid.h','chopin-cam-run.h',
                             'chopin-cam-ccu.h','chopin-ccu-loader.h','chopin-ccu-boot.h',
                             'chopin-ccu-hal.h','chopin-cam-preview.h','chopin-sensor-modes.h',
                             'chopin-ov-modes.h'):
                header=common/'drivers/misc'/filename
                with header.open('xb') as dest:
                    created.append(header)
                    dest.write((root/'chopin'/header.name).read_bytes())
        if os.getenv('CHOPIN_PRESENT')=='1':
            local+=PRESENT_MODULES
            header=common/'drivers/misc/chopin-present.h'
            with header.open('xb') as dest:
                created.append(header)
                dest.write((root/'chopin'/header.name).read_bytes())
        if os.getenv('CHOPIN_SCP')=='1':
            local+=SCP_MODULES
            names=['chopin-scp-wire.h']
            if os.getenv('CHOPIN_HF')=='1':
                names.append('chopin-hf.inc')
            for name in names:
                header=common/'drivers/misc'/name
                with header.open('xb') as dest:
                    created.append(header)
                    dest.write((root/'chopin'/header.name).read_bytes())
        for ko in local:
            output=(common/ko).with_suffix('.c')
            with output.open('xb') as dest:
                created.append(output)
                dest.write((root/'chopin'/output.name).read_bytes())
            make=output.parent/'Makefile'
            saved.setdefault(make,make.read_bytes())
            with make.open('a') as f:
                print(f'\nobj-m += {output.stem}.o',file=f)
                if output.stem=='chopin-scp' and os.getenv('CHOPIN_HF')=='1':
                    print('CFLAGS_chopin-scp.o += -DCHOPIN_HF=1',file=f)
                if output.stem=='chopin-camera' and os.getenv('CHOPIN_VCODEC_TAR') and os.getenv('CHOPIN_CAM_MM')=='1':
                    print('CFLAGS_chopin-camera.o += -DCHOPIN_MDP_GCE=1',file=f)
                if output.stem=='chopin-camera' and os.getenv('CHOPIN_MALI_TAR'):
                    print('CFLAGS_chopin-camera.o += -DCHOPIN_MALI_GED=1',file=f)
                if (output.stem in ('chopin-cpu','chopin-pmu') and
                        os.getenv('CHOPIN_UNSAFE_NO_THERMAL_LIMIT')=='1'):
                    print(f'CFLAGS_{output.stem}.o += -DCHOPIN_UNSAFE_NO_THERMAL_LIMIT=1',file=f)
        yield
    finally:
        for path,data in saved.items():
            path.write_bytes(data)
        for path in created:
            path.unlink()
        subprocess.run(['git','apply','-R',patch],cwd=common,check=True)
