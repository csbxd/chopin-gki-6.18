"""Synthetic checks for cooldown without any device or boot writes."""
import importlib.util
from pathlib import Path
from unittest.mock import patch

spec=importlib.util.spec_from_file_location("activate",Path(__file__).resolve().parents[1]/"tools/activate-host.py")
activate=importlib.util.module_from_spec(spec)
spec.loader.exec_module(activate)

def exercise(peaks,expected,uptime=40,flags="",activate_request=True,watchdogs=None):
    peaks=iter(peaks)
    n=0
    draws=[]
    def shell(cmd):
        nonlocal n
        if cmd=="cat /proc/uptime": return str(uptime+n)+" 0"
        assert cmd=="cat /sys/firmware/chopin_session"
        n+=1
        return (f"active=0 stopping=0 samples={n+10} last={uptime+n} zones=17 "
                f"peak={next(peaks)} cell=390 limit=450 level=93 "+flags)
    with (patch.object(activate,"shell",shell),
          patch.object(activate.time,"sleep",lambda n: None),
          patch.object(activate,"scan",lambda: draws.append(n)),
          patch.object(activate,"watchdog",side_effect=watchdogs or ["7"]*100)):
        try:
            activate.check_pair(False,activate_request)
        except SystemExit:
            assert expected is None
            return
    assert expected==draws,(expected,draws)

exercise([70000,74000],[1,2])
exercise([81000,82500,73000,79999],[3,4])
exercise([75000,80000,79000,72000],[1,3,4])
exercise([84000],None)
exercise([80000],None,uptime=127)
exercise([81000],None,activate_request=False)
exercise([81000],None,watchdogs=["7","8"])
for extra in ("cell=440","stopping=1","zones=16","last=21","level=10","active=1"):
    exercise([81200],None,flags=extra)
print("Two complete cool scans required. Invalid or unsafe readings rejected.")
