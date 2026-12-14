"""Match Kleaf's module inventory to the optional expanded guest profile."""
from contextlib import contextmanager
import os


def inventory(original):
    result=original
    for module,expected in (('drivers/block/zram/zram.ko',2),
                            ('mm/zsmalloc.ko',2), ('net/8021q/8021q.ko',1)):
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
    if os.getenv('CHOPIN_GUESTS')!='1':
        yield
        return
    if os.getenv('VARIANT')!='chopin':
        raise ValueError('guest profile requires VARIANT=chopin')
    listing=common/'bazel/modules_private.bzl'
    saved=listing.read_bytes()
    updated=inventory(saved)
    try:
        listing.write_bytes(updated)
        yield
    finally:
        listing.write_bytes(saved)
