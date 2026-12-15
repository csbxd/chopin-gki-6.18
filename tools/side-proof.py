"""Export only fingerprint driver/service initialization facts. No user data."""
from pathlib import Path
import argparse
import json
import re


def parse(directory):
    rows=(directory/'summary').read_text().splitlines()
    if not (rows[0].startswith('6.18.') and rows[1]=='_a' and rows[2]=='running'
            and rows[3] in ('none','goodix') and rows[4]=='1'
            and 'fingerprint_device:s0' in rows[5] and rows[5].endswith('/dev/goodix_fp')
            and 'Enforcing' in rows and 'active=1 stopping=0' in rows[-1]):
        raise ValueError('missing active K10A or unexpected device state')
    values={k:int(v) for k,v in re.findall(r'([a-z_]+)=(\d+)',rows[6])}
    if not (values.get('vfp')==3300000 and values.get('open',0)>0 and
            all(k in values for k in ('init','reset','clock','listener','unsupported'))):
        raise ValueError('hardware controls not reached')
    irq=any('15 Edge' in s and 'chopin-goodix' in s for s in rows)
    service=any('biometrics.fingerprint.IFingerprint/default' in s for s in rows)
    opened=rows[3]=='goodix' and bool(values['init']) and bool(values['clock'])
    return dict(vendor=rows[3],kernel_device=True,device_label='fingerprint_device',
                stock_service_running=True,aidl_registered=service,irq15=irq,
                init_observed=opened,driver=dict((k,values[k]) for k in
                    ('vfp','open','init','reset','clock','listener','unsupported','fw_queries',
                     'unsupported_op') if k in values),
                enrollment_tested=False,unlock_tested=False)


if __name__=='__main__':
    parser=argparse.ArgumentParser(description=__doc__)
    parser.add_argument('directory',type=Path)
    print(json.dumps(parse(parser.parse_args().directory),indent=2))
