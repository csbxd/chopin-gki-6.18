"""Summarize only named mounts in the first-stage console."""
import json
import re
import sys
from pathlib import Path

text = Path(sys.argv[1]).read_text(errors="replace")
results={}
for name in ("metadata","system","system_ext","vendor","product"):
    m = re.search(r"__mount\(source=[^,]+,target=/" + name + r",type=(ext4|erofs)\)=0: Success",text)
    results[name] = m[1] if m else None
print(json.dumps({
    "mounts":results,
    "stage1_complete":"chopin first-stage mount completed" in text,
    "kvm_initialized":"mode initialized successfully" in text and "kvm [1]:" in text,
    "kvm_device_stage1":"chopin stage /dev/kvm readable=1" in text,
    "avb_hashtree_disabled":"HashtreeDisabled" in text,
    "userspace_trial":"chopin Android trial preflight passed" in text,
    "second_stage": "init second stage started!" in text,
    "optee_registered": "initialized driver" in text and bool(re.search(r'optee.*initialized driver', text, re.I)),
    "tee_supplicant_failure": bool(re.search(r"Service 'tee-supplicant'.*(exited with status [1-9]|killed)",text)),
    "vold_started": "starting service 'vold'" in text,
    "keystore2_started": "starting service 'keystore2'" in text,
    "keystore_wait_seen": "Waited one second for android.system.keystore2" in text,
    "zygote_started": "starting service 'zygote'" in text,
    "timed_restart":"chopin: Android lab trial finished" in text
},indent=2))
if not all(results.values()) or 'chopin first-stage mount completed' not in text:
    raise SystemExit(1)
