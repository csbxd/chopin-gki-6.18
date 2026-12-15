from pathlib import Path
import sys
sys.path.insert(0,str(Path(__file__).resolve().parents[1]/'tools'))
from thermal_window import Reading, decide

def check(seq,allowed,profile='scroll',limit=450):
    r=decide([Reading(3*i, c, limit, 60000) for i,c in enumerate(seq)],profile)
    assert r['allowed']==allowed,r
check([420,420,420],True)
check([430,429,428],True)
check([418,424,432],True)
check([432,432,432],True,'sustained')
check([445,445,445],True,limit=500)
check([445,445,445],True,limit=450)
check([440,440,440],True,'boot')
check([415],True)
assert decide([Reading(0,397,450,84664)],'scroll')['allowed']
assert not decide([Reading(0,397,450,117000)],'scroll')['allowed']
check([450],False,limit=450)
check([500],False,limit=500)
check([0],False)
print("Single-sample development profile checked")
