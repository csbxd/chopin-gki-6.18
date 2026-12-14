"""Match Kleaf's module inventory to the optional expanded guest profile."""
from contextlib import contextmanager
import os
from pathlib import Path
import subprocess


def inventory(original,layout=False):
    result=original
    for module,expected in (('drivers/block/zram/zram.ko',2),
                            ('mm/zsmalloc.ko',2), ('net/8021q/8021q.ko',1)):
        if layout and module.startswith('net/8021q/'):
            continue
        row=f'    "{module}",\n'.encode()
        if result.count(row)!=expected:
            raise ValueError('unexpected module inventory for '+module)
        result=result.replace(row,b'')
    after=b'    "drivers/usb/class/cdc-acm.ko",\n'
    new=b'    "drivers/usb/gadget/udc/dummy_hcd.ko",\n'
    if result.count(after)!=1 or new in result:
        raise ValueError('unexpected USB module inventory')
    return result.replace(after,after+new)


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
    updated=inventory(saved,layout)
    patch=Path(__file__).resolve().parents[1]/'patches/chopin-gki-layout.patch'
    if layout:
        subprocess.run(['git','apply',patch],cwd=common,check=True)
    try:
        listing.write_bytes(updated)
        yield
    finally:
        listing.write_bytes(saved)
        if layout:
            subprocess.run(['git','apply','-R',patch],cwd=common,check=True)
