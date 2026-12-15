"""Check the K10A merged VFP wiring against a private live DTB and eight mismatches."""
from pathlib import Path
import argparse
import shutil
import subprocess
import sys
from tempfile import TemporaryDirectory

root=Path(__file__).resolve().parents[1]
sys.path.insert(0,str(root/'tools'))
from periph_board import verify_goodix


def get(tree,node,prop,kind='s'):
    return subprocess.check_output(['fdtget','-t',kind,tree,node,prop],text=True).strip()


def require(ok,reason):
    if not ok:
        raise ValueError(reason)


parser=argparse.ArgumentParser(description=__doc__)
parser.add_argument('live',type=Path)
args=parser.parse_args()
fp='/chopin-iic5@11f00000/vfp@64'
with TemporaryDirectory() as scratch:
    tmp=Path(scratch)
    overlays=[]
    for name in ('pmu','goodix'):
        out=tmp/(name+'.dtbo')
        subprocess.run(['dtc','-q','-@','-I','dts','-O','dtb','-o',out,
                        root/'chopin'/(name+'.dtso')],check=True)
        overlays.append(out)
    combined=tmp/'combined.dtb'
    subprocess.run(['fdtoverlay','-i',args.live,'-o',combined,*overlays],check=True)
    verify_goodix(combined,args.live,get,require)
    for node,key,value in [
        (fp,'reg','67'),(fp,'interrupts','20 1 20 0'),(fp,'reset-gpios','2 15 0'),
        (fp,'clocks','60 7'),('/spi1@11010000','status','okay'),
        ('/mt6360_ldo_dts/ldo1','regulator-name','VMC'),
        ('/pinctrl/chopin-fp-pins/interrupt-pin','bias-pull-up','1'),
        ('/spi1@11010000/fingerprint@0','vfp-supply','0')]:
        trial=shutil.copyfile(combined,tmp/'invalid.dtb')
        kind='u' if value[0].isdigit() else 's'
        subprocess.run(['fdtput','-t',kind,trial,node,key,*value.split()],check=True)
        try:
            verify_goodix(trial,args.live,get,require)
        except ValueError:
            continue
        raise ValueError('accepted bad wiring for '+key)
print('Live fingerprint wiring accepted, eight mismatches rejected')
