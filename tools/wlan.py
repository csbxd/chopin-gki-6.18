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
        else:
            modules.write_bytes(saved[modules].replace(rfkill, b''))
        yield
    finally:
        for path, content in saved.items():
            if path.read_bytes() != content:
                path.write_bytes(content)
        shutil.rmtree(donor)
