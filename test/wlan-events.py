"""Exercise the patched Gen4m record walker in isolation, without any device."""
from pathlib import Path
import os
import subprocess
import tempfile

root = Path(__file__).resolve().parents[1]
src = Path(os.environ['CHOPIN_WLAN_TAR']).resolve()
import hashlib
import sys
sys.path.insert(0, str(root/'tools'))
from wlan import DIGEST
import tarfile

if hashlib.sha256(src.read_bytes()).hexdigest() != DIGEST:
    raise RuntimeError('wrong source archive')
sub = Path('drivers/misc/mediatek/connectivity/wlan_drv_gen4m')
with tempfile.TemporaryDirectory() as td:
    work = Path(td)
    with tarfile.open(src,mode='r:') as archive:
        for name in ('nic/nic_cmd_event.c','include/nic_cmd_event.h','include/nic_init_cmd_event.h'):
            archive.extract(str(sub/name), work, filter='data')
    for name in ('nic/nic_cmd_event.c','include/nic_cmd_event.h','include/nic_init_cmd_event.h'):
        subprocess.run(['git','apply','--include='+str(sub/name),
                        str(root/'patches/chopin-wlan.patch')], cwd=work, check=True)
    driver = work/sub
    source = (driver/'nic/nic_cmd_event.c').read_text()
    a = source.index('bool nicCmdEventQueryNicCapabilityV2(')
    b = source.index('\n}',a)+2
    code = '''
#include <stdbool.h>
#include <stdint.h>
#include <stddef.h>
#include <assert.h>
#include <string.h>
#define ARRAY_SIZE(a) (sizeof(a)/sizeof((a)[0]))
struct ADAPTER { unsigned calls; };
static uint32_t receive(struct ADAPTER *ad, uint8_t *data)
{
    assert(data[0]==42);
    ad->calls++;
    return 0;
}
'''
    for header, names in [('nic_init_cmd_event.h', ['HAL_PHY_ACTION_TLV_HEADER','HAL_PHY_ACTION_TLV']),
                          ('nic_cmd_event.h', ['EVENT_NIC_CAPABILITY_V2','NIC_CAPABILITY_V2_ELEMENT'])]:
        text = (driver/'include'/header).read_text()
        for name in names:
            start = text.index('struct '+name+' {')
            code += text[start:text.index('\n};',start)+3]+'\n'
    code += '''
static const struct {
    uint32_t tag_type;
    uint32_t (*hdlr)(struct ADAPTER *,uint8_t *);
} gNicCapabilityV2InfoTable[] = {{17,receive}};
''' + source[a:b] + '''
int main(void)
{
    struct ADAPTER ad = {0};
    _Static_assert(sizeof(struct HAL_PHY_ACTION_TLV_HEADER)==8, "header");
    _Static_assert(sizeof(struct HAL_PHY_ACTION_TLV)==4, "tlv");
    uint32_t records[] = {2, 200, 4, 0, 17, 4, 42};
    uint8_t *buf = (uint8_t *)records;
    for (size_t n=0; n<sizeof(records); n++)
        assert(!nicCmdEventQueryNicCapabilityV2(&ad,buf,n));
    assert(ad.calls==0);
    assert(nicCmdEventQueryNicCapabilityV2(&ad,buf,sizeof(records)));
    assert(ad.calls==1);
    records[5] = UINT32_MAX;
    assert(!nicCmdEventQueryNicCapabilityV2(&ad,buf,sizeof(records)));
    records[5] = 0;
    assert(!nicCmdEventQueryNicCapabilityV2(&ad,buf,sizeof(records)));
    records[2] = UINT32_MAX;
    assert(!nicCmdEventQueryNicCapabilityV2(&ad,buf,sizeof(records)));
    assert(ad.calls==1);
}
'''
    (work/'check.c').write_text(code)
    subprocess.run([os.getenv('CC','cc'),'-Wall','-Wextra','-Werror','-O2',
                    '-fsanitize=undefined','-fno-sanitize-recover=undefined',
                    'check.c','-o','check'],cwd=work,check=True)
    subprocess.run([work/'check'],check=True)
print('Gen4m capability records and PHY header sizes OK')
