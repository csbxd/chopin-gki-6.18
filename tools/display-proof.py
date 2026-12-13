"""Extract only aggregate metrics from a private supervised Android capture."""
import argparse
import gzip
import hashlib
import json
import re
import struct
from pathlib import Path
from chopin_thermal import DOMAINS

ap = argparse.ArgumentParser()
for name in ('capture', 'boot', 'image'):
    ap.add_argument(name, type=Path)
ap.add_argument('--allow-pending-return', action='store_true',
                help='record a partial trial with the unverified control boot marked false')
args = ap.parse_args()

def check(ok, reason):
    if not ok:
        raise SystemExit(reason)

def files(pattern):
    return [f.read_text(errors='replace') for f in sorted(args.capture.glob(pattern))]

boot, image = args.boot.read_bytes(), args.image.read_bytes()
check(boot[:8] == b'ANDROID!' and struct.unpack_from('<II', boot, 36) == (2048, 2), 'boot v2')
size, = struct.unpack_from('<I', boot, 8)
check(gzip.decompress(boot[2048:2048+size]) == image, 'kernel mismatch')
state = files('android-check.log')[0]
release = state.splitlines()[0]
check(re.fullmatch(r'6\.18\.\d+-android17-6[-a-z0-9.]*', release) and
      ('Linux version '+release+' ').encode() in image, 'unexpected release')
attempted = files('hals*.log')
snap = [s for s in attempted if s.strip()]
check(len(snap) >= 2 and all(s.startswith(release+'\nEnforcing\n') for s in snap), 'need samples')
ts = [float(s.splitlines()[2].split()[0]) for s in snap]
check(all(a < b for a,b in zip(ts,ts[1:])), 'sample order')
pids = [re.search(r'^sf_pid=(\d+) system_pid=(\d+)$', s, re.M) for s in snap]
hal = '\n'.join(files('haltemp*.log'))
watch = files('heat.log')[0]
points = re.findall(r'^(lvts-[a-z0-9]+) (-?\d+)$', watch, re.M)
check({n for n,_ in points} == {'lvts-'+n for _,_,ns in DOMAINS.values() for n in ns}, 'sensor set')
temp = [int(v) for _,v in points]
fb = files('frames.log')[0]
returned = 'boot complete _b 1 4.14.' in files('events.txt')[0]
check(returned or args.allow_pending_return, 'no return to control boot')
logs = '\n'.join(files('boot*.log') + files('state*.log') + files('manual.log'))
crash = '\n'.join(files('crash*.log'))
shutdown = '\n'.join(files('pstore/dmesg-ramoops-*'))
report = dict(
    checkpoint_reboot_observed="init: Received sys.powerctl='reboot,Checkpoint commit failed'" in shutdown,
    kernel=release, boot_sha256=hashlib.sha256(boot).hexdigest(),
    image_sha256=hashlib.sha256(image).hexdigest(), selinux='Enforcing',
    adb_and_su_root=len(re.findall(r'^uid=0\(root\)', state, re.M)) == 2,
    empty_snapshots=len(attempted)-len(snap), uptime_seconds=ts, same_sf_system_server=bool(all(pids) and len({m.groups() for m in pids}) == 1),
    thermal_service_registered='Service android.hardware.thermal.IThermal/default: found' in hal,
    framework_thermal_ready_observed='HAL Ready: true' in hal,
    thermal_samples=len(temp), temperature_mC=[min(temp),max(temp)],
    hot_stop='hot' in watch.splitlines(),
    charging_extension_wait_observed='Waited one second for vendor.lineage.health.IChargingControl' in hal,
    framebuffer_sampled_colors=[int(x) for x in re.findall(r'sampled_colors (\d+)',fb)],
    framebuffer_changed='different True' in fb, panel_verified=False,
    boot_completed_observed=any('sys.boot_completed=1' in s.splitlines() for s in snap),
    framework_zone_count=len(set(re.findall(r'Temperature\{[^}]*mName=(lvts-[a-z0-9]+),',hal))),
    enable_screen_requested='boot_progress_enable_screen(' in logs,
    standard_health_registered_observed='Service android.hardware.health.IHealth/default: found' in logs,
    hci_initialization_error='hci_hal_impl_android.cc' in crash,
    camera_allocator_error='mtkcam/utils/gralloc' in crash,
    control_boot_completed_observed=returned)
if files('native8.log'):
    run = files('native8.log')[0].splitlines()
    report['standalone_eight_vcpu_guest'] = all(marker in run for marker in (
        'Image: OK', 'linux: OK', 'ram.gz: OK', 'virt.dtb: OK', release, 'Enforcing',
        'GUEST_CPU_TIMER_MASK=ff', 'GUEST_AFFINITY_PASS cpus=8 parent=0 child=7',
        'GUEST_TIMER_FORK_42_PASS 6.18.67+', 'guest PSCI shutdown'))
    report['later_framebuffer_changed'] = any(
        'different True' in x for x in files('lateframes.log'))
    report['window_manager_boot_animation_done'] = any(
        'wm_boot_animation_done(' in x for x in files('late*.log'))
if files('fallback.log'):
    report['next_boot_b_verified'] = 'NEXT_B_VERIFIED' in files('fallback.log')[0].splitlines()
if files('finished.log'):
    final = files('finished.log')[0]
    status = final.splitlines()
    report['framework_boot_complete'] = (status[:2] == ['1','1'] and report['boot_completed_observed'])
    report['launcher_process'] = len(status)>4 and status[4].isdigit()
    report['systemui_process'] = len(status)>3 and status[3].isdigit()
    report['launcher_focused_app'] = bool(re.search(
        r'mFocusedApp=ActivityRecord.*com[.]google[.]android[.]apps[.]nexuslauncher/', final))
    report['slot_a_boot_b_next_both_marked_successful'] = (
        len(status)>5 and status[5]=='_a' and report.get('next_boot_b_verified',False) and
        len(re.findall(r'Parcel\(\s*00000000 00000001 ', final)) == 3)
if files("wdt.log"):
    initial = files("wdt.log")[0]
    report["watchdog_fd_confirmed"] = ("boot=1 wdt=running" in initial and
                                        "-> /dev/watchdog" in initial)
    report["ddp_pq_not_started"] = all('init.svc.pq-2-2=' in s.splitlines() for s in snap)
    if files("groups.log"):
        groups = files("groups.log")[0].splitlines()
        if len(groups) >= 4 and groups[1] == "1":
            report["later_boot_complete_uptime_s"] = float(groups[0].split()[0])
            report["cpu_cgroup_v1"] = any(' /dev/cpuctl cgroup ' in s for s in groups)
            report["memory_pids_cgroup_v2"] = {'memory','pids'} <= set(groups[2].split())
    report["watchdog_last_check_observed"] = any(
        "boot=1 wdt=running" in s and "-> /dev/watchdog" in s for s in files("wdt-end.log"))
print(json.dumps(report, indent=2))
