"""Summarize selected Android boot milestones without exporting raw pstore."""
import json
import re
import sys
from pathlib import Path

source = Path(sys.argv[1]).read_bytes()
if len(sys.argv)>2 and source==Path(sys.argv[2]).read_bytes():
    raise SystemExit("Previous pstore snapshot repeated")
text = source.decode(errors="replace")
results={}
for name in ("metadata","system","system_ext","vendor","product"):
    m = re.search(r"__mount\(source=[^,]+,target=/" + name + r",type=(ext4|erofs)\)=0: Success",text)
    results[name] = m[1] if m else None
# Match only the Keymaster process from this boot. Do not record PIDs,
# command lines, names of any trusted apps, or contents of requests.
km = re.search(r"started service 'vendor\.keymaster-4-0-mitee' has pid (\d+)\b",text)
data = {}
if km:
    pid = re.escape(km[1])
    for line in text[km.end():].splitlines():
        if not re.search(r"\[\s*T"+pid+r"\]",line):
            continue
        m = re.search(r"chopin-trial: tee session status=(0x[0-9a-f]{1,8}|0) origin=(\d{1,2})\b",line)
        if m:
            data["session_status"] = m[1]
            data["session_origin"] = int(m[2])
        m = re.search(r"chopin-trial: supp (?:error )?(?:cmd|request)=(\d{1,3}) (?:calls=\d+ )?status=(0x[0-9a-f]{1,8}|0)\b",line)
        if m:
            statuses = data.setdefault("rpc_results",{}).setdefault(m[1],[])
            if m[2] not in statuses:
                statuses.append(m[2])
    data["zombie_seen"] = bool(re.search(r"chopin-trial: android\.hardwar pid="+pid+r" state=Z\b",text))
print(json.dumps({
    "keymaster":data,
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
    "android_adbd_started": "starting service 'adbd'" in text,
    "hardware_watchdog": "Watchdog enabled (timeout=" in text,
    "unit_attention_seen": "chopin: UFS unit attention" in text,
    "initial_read_error": "chopin: MiTEE read transport status=-" in text,
    "invalid_key_blob": "Keystore createOperation returned service specific error: -33" in text,
    "user0_failed": "init_user0_failed" in text,
    "f2fs_dm_mounted": bool(re.search(r"F2FS-fs \(dm-\d+\): Mounted with checkpoint", text)),
    "user0_ok": bool(re.search(r"vdc --wait cryptfs init_user0\)'.*exited with status 0 ", text)),
    "ksud_post_fs_data_ok": bool(re.search(r"ksud post-fs-data\)'.*exited with status 0 ", text)),
    "native_bpf": bool(re.search(r"NetBpfLoad: .*kver:61200[0-9a-f]{2}", text)),
    "bpfloader_success": "NetBpfLoad: success." in text,
    "netd_aborted": bool(re.search(r"Service 'netd1shot'.*received SIGABRT", text)),
    "netd_init_ok": bool(re.search(r"Service 'netd1shot'.*exited with status 0 ", text)),
    "boot_type_queried": "chopin: boot type queried" in text,
    "geometry_queried": "chopin: UFS transfer limit queried" in text,
    "rpmb_client_rejected": "chopin: RPMB client rejected" in text,
    "rpmb_request_seen": "chopin: MiTEE request class=" in text,
    "rpmb_read_only": "chopin: MiTEE read transport ready" in text,
    "rpmb_request_rejected": "chopin: unsupported RPMB request" in text,
    "rpmb_read_ok": "chopin: MiTEE read transport status=0" in text,
    "static_tee": "MiTEE static transport registered" in text,
    "tee_session_success": bool(re.search(r"chopin-trial: tee session status=(?:0x)?0+ ", text)),
    "tee_call_success": bool(re.search(r"chopin-trial: tee invoke status=(?:0x)?0+ ", text)),
    "tee_rpc_seen": "chopin-trial: supp request=" in text or "chopin-trial: supp cmd=" in text,
    "timed_restart":"chopin: Android lab trial finished" in text
},indent=2))
if not all(results.values()) or 'chopin first-stage mount completed' not in text:
    raise SystemExit(1)
